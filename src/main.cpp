#include "aof.hpp"
#include <array>
#include <iostream>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/socket.h>

namespace {
constexpr std::size_t maxOutput = 4 * resp::maxFrame;
constexpr std::size_t maxClients = 4096;
struct Connection {
    std::string input;
    std::string output;
    std::size_t sent = 0;
    bool closing = false;
};

void monitor(int epoll, int fd, int operation, std::uint32_t flags) {
    epoll_event event{};
    event.events = flags;
    event.data.fd = fd;
    if (::epoll_ctl(epoll, operation, fd, &event) < 0) throw syscallError("epoll_ctl");
}

bool pump(int fd, std::uint32_t events, Connection& client, Store& store, Aof& aof) {
    if (events & EPOLLERR) return false;
    if (!client.closing && (events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP))) {
        char bytes[16384];
        const auto count = ::recv(fd, bytes, sizeof bytes, 0);
        if (count == 0) client.closing = true;
        if (count < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) return false;
        if (count > 0) client.input.append(bytes, static_cast<std::size_t>(count));
        std::size_t cursor = 0;
        while (cursor < client.input.size()) {
            const auto pending = std::string_view(client.input).substr(cursor);
            resp::Args args;
            std::size_t used;
            const auto status = resp::parse(pending, args, used);
            if (status == resp::Status::incomplete && pending.size() < resp::maxFrame) break;
            if (status != resp::Status::complete) {
                client.output += "-ERR invalid RESP request\r\n";
                client.closing = true;
                break;
            }
            auto result = store.execute(args, Store::milliseconds(), false, aof.enabled());
            // Fail the server on an AOF error before acknowledging the mutation.
            aof.append(result.log);
            client.output += result.response;
            if (client.output.size() - client.sent > maxOutput) return false;
            cursor += used;
        }
        client.input.erase(0, cursor);
    }
    if (client.sent < client.output.size()) {
        const auto count = ::send(fd, client.output.data() + client.sent,
                                  client.output.size() - client.sent, MSG_NOSIGNAL);
        if (count < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) return false;
        if (count > 0) client.sent += static_cast<std::size_t>(count);
        if (client.sent == client.output.size()) {
            client.output.clear();
            client.sent = 0;
        } else if (client.sent >= resp::maxFrame) {
            client.output.erase(0, client.sent);
            client.sent = 0;
        }
    }
    return !client.closing || !client.output.empty();
}

void serve(unsigned short port, Store& store, Aof& aof) {
    const int listener = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0) throw syscallError("socket");
    const int enabled = 1;
    if (::setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof enabled) < 0) throw syscallError("setsockopt");
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof address) < 0) throw syscallError("bind");
    if (::listen(listener, 512) < 0) throw syscallError("listen");
    const int epoll = ::epoll_create1(EPOLL_CLOEXEC);
    if (epoll < 0) throw syscallError("epoll_create1");
    monitor(epoll, listener, EPOLL_CTL_ADD, EPOLLIN);
    std::unordered_map<int, Connection> clients;
    std::array<epoll_event, 128> events{};
    std::cout << "Listening on 127.0.0.1:" << port << std::endl;
    while (true) {
        const int count = ::epoll_wait(epoll, events.data(), events.size(), -1);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) throw syscallError("epoll_wait");
        for (int i = 0; i < count; ++i) {
            const int fd = events[i].data.fd;
            if (fd == listener) {
                // Level-triggered polling lets us cap accepts per turn.
                for (int j = 0; j < 64; ++j) {
                    const int client = ::accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
                    if (client < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
                    if (client < 0 && (errno == EINTR || errno == ECONNABORTED)) continue;
                    if (client < 0) throw syscallError("accept");
                    if (clients.size() >= maxClients) { ::close(client); continue; }
                    if (::setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof enabled) < 0) {
                        ::close(client);
                        continue;
                    }
                    clients.try_emplace(client);
                    monitor(epoll, client, EPOLL_CTL_ADD, EPOLLIN | EPOLLRDHUP);
                }
            } else {
                auto it = clients.find(fd);
                if (it == clients.end()) continue;
                auto& client = it->second;
                if (!pump(fd, events[i].events, client, store, aof)) {
                    ::close(fd);
                    clients.erase(it);
                    continue;
                }
                // Only request write notifications while a socket is blocked.
                std::uint32_t interest = client.closing ? 0U : EPOLLIN | EPOLLRDHUP;
                if (!client.output.empty()) interest |= EPOLLOUT;
                if (!client.closing && client.output.empty() && !(events[i].events & EPOLLOUT)) continue;
                monitor(epoll, fd, EPOLL_CTL_MOD, interest);
            }
        }
    }
}
}

int main(int argc, char** argv) {
    try {
        long long port = 6388;
        std::string path = "mini-redis.aof";
        bool sync = true;
        for (int i = 1; i < argc; ++i) {
            const std::string option = argv[i];
            if (option == "--no-aof") path.clear();
            else if (option == "--aof" && i + 1 < argc) path = argv[++i];
            else if (option == "--port" && i + 1 < argc) {
                if (!resp::number(argv[++i], port) || port < 1 || port > 65535) throw std::runtime_error("Invalid port");
            } else if (option == "--fsync" && i + 1 < argc) {
                const std::string policy = argv[++i];
                if (policy != "always" && policy != "no") throw std::runtime_error("Use --fsync always or no");
                sync = policy == "always";
            } else {
                throw std::runtime_error("Usage: mini-redis [--port PORT] [--aof PATH | --no-aof] [--fsync always|no]");
            }
        }
        Store store;
        Aof aof(path, sync);
        aof.load(store);
        serve(static_cast<unsigned short>(port), store, aof);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
