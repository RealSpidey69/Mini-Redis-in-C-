# Mini Redis

A C++17 Redis-compatible server for Linux. It uses a single-threaded epoll loop, nonblocking TCP sockets, and an append-only file (AOF).

## Build and run

Install a C++17 compiler and Make. For tests, also install Python 3 and GoogleTest. On Debian or Ubuntu the GoogleTest package is `libgtest-dev`. If using a GoogleTest source checkout, pass its `googletest/` subdirectory as `GTEST_DIR`.

```sh
make
./build/mini-redis --port 6388 --aof mini-redis.aof --fsync always
```

In another terminal, run the following with `redis-cli` installed.

```sh
redis-cli -p 6388 SET visits 1
redis-cli -p 6388 INCR visits
redis-cli -p 6388 EXPIRE visits 60
redis-cli -p 6388 GET visits
make test
```

The server defaults to loopback port 6388, `mini-redis.aof` in the working directory, and synchronous AOF. Use `--no-aof` for in-memory operation or `--fsync no` to let the operating system schedule persistence. In the latter mode, OS or power failures can lose acknowledged writes.

## Compatibility

| Commands | Supported forms |
| --- | --- |
| GET and SET | `GET key` and `SET key value`. SET replaces any type and clears its TTL. |
| DEL and EXPIRE | Multiple keys for DEL. EXPIRE accepts integer seconds. Zero or negative seconds delete immediately. |
| INCR | Signed 64-bit strings. A missing key starts at zero. Existing TTLs survive the increment. |
| LPUSH and RPOP | Push one or more items. Pop one item from the right. The last pop removes the key. |
| HSET and HGET | Set one or more field/value pairs or retrieve one field. HSET counts newly created fields. |
| Client helpers | PING, CLIENT SETINFO, and CONFIG GET for the benchmark's persistence checks. |

The server accepts RESP2 arrays of bulk strings with binary-safe arguments and supports pipelining. It returns Redis-style integers, bulk strings, nulls, and errors. Requests are limited to 1 MiB and 1,024 arguments. The listener binds to loopback. This implementation has one database and supports the command forms above. RESP3, inline commands, authentication, replication, and Redis command options are outside scope.

## How recovery works

```mermaid
flowchart LR
  Client -->|RESP2 over TCP| Epoll[epoll loop]
  Epoll --> Store[Typed in-memory keyspace]
  Store -->|Successful mutations and expiry deletes| AOF[(Append-only RESP records)]
  AOF -->|Startup replay| Store
```

Each change is appended before the response is sent. With synchronous AOF, the loop calls `fdatasync` after appending that command's records. An append or sync failure stops the process before it acknowledges the failing command. The file is locked while open.

EXPIRE is stored as an absolute millisecond deadline. Replay temporarily ignores TTL checks so that earlier mutations still see their historical inputs. When the running server observes an expired key, it records a DEL before any later mutation can reuse that key. After replay, the same lookup rule hides expired data and prevents a restart from extending its lifetime.

A partial final record is truncated on startup before accepting new writes. Malformed complete records cause startup to fail. Expiry is lazy, so untouched expired keys can occupy memory. The AOF grows until the operator replaces it with a separately managed backup or compaction workflow. The implementation has no automatic rewrite.

## Benchmark

Run on an otherwise idle Linux host with `redis-server` and `redis-benchmark` installed.

```sh
make
python3 scripts/benchmark.py
```

The script starts each server separately on loopback and uses a fresh store for each run. It compares 100,000 requests per command with 50 clients, 32-byte values, a 10,000-key random range, and pipeline depths of 1 and 16. Each table entry is the median of three runs, in requests per second. Redis has RDB snapshots disabled in both modes. The memory runs disable AOF on both and the durable runs use synchronous AOF on both.

Measurements used Redis 7.2.8 with libc allocation, g++ 14.2 at `-O2`, and a Linux 6.18.64 cloud VM with AMD EPYC 9V45 CPUs and a two-CPU quota. Both clients and servers ran natively on the same VM.

| Mode | Pipeline | Command | Mini Redis req/s | Redis req/s | Mini / Redis |
| --- | ---: | --- | ---: | ---: | ---: |
| Memory | 1 | SET | 274,725 | 300,300 | 91.5% |
| Memory | 1 | GET | 251,256 | 330,033 | 76.1% |
| Memory | 16 | SET | 2,500,000 | 2,439,024 | 102.5% |
| Memory | 16 | GET | 2,777,778 | 3,030,303 | 91.7% |
| AOF always | 1 | SET | 5,084 | 90,662 | 5.6% |
| AOF always | 1 | GET | 254,453 | 305,810 | 83.2% |
| AOF always | 16 | SET | 4,692 | 719,424 | 0.7% |
| AOF always | 16 | GET | 2,500,000 | 2,777,778 | 90.0% |

Mini Redis issues one `fdatasync` per write command by default. Redis can group pending writes before syncing, which helps explain the gap in durable SET throughput. Loopback and filesystem timings vary across runs. These figures describe this workload on this VM.

## Layout

- `src/resp.hpp` contains RESP framing.
- `src/store.hpp` implements commands and TTL behavior.
- `src/aof.hpp` appends, validates, and replays the persistence file.
- `src/main.cpp` manages connections and the epoll loop.
- `tests/` contains GoogleTest cases and a TCP test that kills and restarts the server.
- `scripts/benchmark.py` starts both servers and runs the Redis benchmark client.
