#!/usr/bin/env python3
"""Run identical loopback workloads against Mini Redis and standalone Redis."""
import argparse
import csv
import socket
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--mini", default="./build/mini-redis")
parser.add_argument("--redis", default="redis-server")
parser.add_argument("--benchmark", default="redis-benchmark")
parser.add_argument("--requests", type=int, default=100_000)
parser.add_argument("--runs", type=int, default=3)
parser.add_argument("--clients", type=int, default=50)
options = parser.parse_args()
if min(options.requests, options.runs, options.clients) < 1:
    parser.error("All counts must be positive")


def ready(process, port):
    for _ in range(150):
        if process.poll() is not None:
            raise RuntimeError("Server exited before accepting connections")
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return
        except OSError:
            time.sleep(0.02)
    raise TimeoutError("Server did not become ready")


print("Mode,Pipeline,Server,Command,Median requests/sec,Samples", flush=True)
for durable in (False, True):
    for pipeline in (1, 16):
        for name in ("Mini Redis", "Redis"):
            results = {"SET": [], "GET": []}
            for _ in range(options.runs):
                with tempfile.TemporaryDirectory() as temporary:
                    with socket.socket() as probe:
                        probe.bind(("127.0.0.1", 0))
                        port = probe.getsockname()[1]
                    if name == "Mini Redis":
                        launch = [options.mini, "--port", str(port)]
                        launch += ["--aof", str(Path(temporary) / "mini.aof"), "--fsync", "always"] if durable else ["--no-aof"]
                    else:
                        launch = [
                            options.redis, "--port", str(port), "--bind", "127.0.0.1",
                            "--save", "", "--dir", temporary, "--appendonly",
                            "yes" if durable else "no", "--appendfsync", "always",
                        ]
                    with open(Path(temporary) / "server.log", "w+") as log:
                        process = subprocess.Popen(launch, stdout=log, stderr=log)
                        try:
                            ready(process, port)
                            output = subprocess.check_output([
                                options.benchmark, "-h", "127.0.0.1", "-p", str(port),
                                "-c", str(options.clients), "-n", str(options.requests),
                                "-P", str(pipeline), "-d", "32", "-r", "10000",
                                "-t", "set,get", "--csv",
                            ], text=True)
                            for row in csv.DictReader(output.splitlines()):
                                results[row["test"]].append(float(row["rps"]))
                        except Exception:
                            log.seek(0)
                            print(log.read())
                            raise
                        finally:
                            if process.poll() is None:
                                process.terminate()
                                try:
                                    process.wait(timeout=5)
                                except subprocess.TimeoutExpired:
                                    process.kill()
                                    process.wait()
            for command, rates in results.items():
                if len(rates) != options.runs:
                    raise RuntimeError("Unexpected result count")
                writer = csv.writer(sys.stdout)
                writer.writerow(["AOF always" if durable else "Memory", pipeline, name,
                                 command, round(statistics.median(rates)), "/".join(f"{rate:.0f}" for rate in rates)])
