#pragma once
#include "resp.hpp"
#include <algorithm>
#include <chrono>
#include <deque>
#include <limits>
#include <optional>
#include <unordered_map>
#include <variant>

class Store {
    using List = std::deque<std::string>;
    using Hash = std::unordered_map<std::string, std::string>;
    struct Entry {
        std::variant<std::string, List, Hash> value;
        std::optional<long long> deadline;
    };
    using Keys = std::unordered_map<std::string, Entry>;
    Keys keys_;
    static constexpr auto wrongType = "-WRONGTYPE Operation against a key holding the wrong kind of value\r\n";
    static constexpr auto arity = "-ERR wrong number of arguments\r\n";
    static constexpr auto badNumber = "-ERR value is not an integer or out of range\r\n";

public:
    struct Result {
        std::string response;
        std::vector<resp::Args> log;
    };
    static long long milliseconds() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

    Result execute(const resp::Args& args, long long now, bool replay = false, bool persistent = false) {
        if (args.empty()) return {arity, {}};
        auto command = args[0];
        for (auto& c : command) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        const auto n = args.size();
        if (command == "PING") {
            if (n == 1) return {"+PONG\r\n", {}};
            return {n == 2 ? resp::bulk(args[1]) : arity, {}};
        }
        if (command == "CLIENT" && n >= 2) {
            auto sub = args[1];
            for (auto& c : sub) if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
            if (sub == "SETINFO" && n == 4) return {resp::ok, {}};
        }
        if (command == "CONFIG" && n == 3 && (args[1] == "GET" || args[1] == "get")) {
            if (args[2] == "save") return {"*2\r\n" + resp::bulk("save") + resp::bulk(""), {}};
            if (args[2] == "appendonly") return {"*2\r\n" + resp::bulk("appendonly") + resp::bulk(persistent ? "yes" : "no"), {}};
            return {"*0\r\n", {}};
        }
        if (n < 2) return {arity, {}};

        Result result;
        // During replay, historical commands must see their historical inputs.
        // Expiration at runtime always emits DEL before a later mutation.
        const auto lookup = [&](const std::string& key) {
            auto it = keys_.find(key);
            if (!replay && it != keys_.end() && it->second.deadline && *it->second.deadline <= now) {
                keys_.erase(it);
                result.log.push_back({"DEL", key});
                return keys_.end();
            }
            return it;
        };
        const auto finish = [&](std::string response) {
            result.response = std::move(response);
            return std::move(result);
        };
        const auto& key = args[1];
        if (command == "SET") {
            if (n != 3) return {arity, {}};
            keys_[key] = Entry{args[2], std::nullopt};
            result.log.push_back(args);
            return finish(resp::ok);
        }
        if (command == "DEL") {
            long long removed = 0;
            for (std::size_t i = 1; i < n; ++i) {
                if (lookup(args[i]) != keys_.end()) {
                    keys_.erase(args[i]);
                    ++removed;
                }
            }
            if (removed) result.log.push_back(args);
            return finish(resp::integer(removed));
        }
        if (command == "EXPIRE" || (replay && command == "PEXPIREAT")) {
            if (n != 3) return {arity, {}};
            long long time = 0;
            if (!resp::number(args[2], time)) return {badNumber, {}};
            if (command == "EXPIRE" && time > (std::numeric_limits<long long>::max() - now) / 1000) return {badNumber, {}};
            auto it = lookup(key);
            if (it == keys_.end()) return finish(resp::integer(0));
            if (command == "PEXPIREAT") {
                it->second.deadline = time;
            } else if (time <= 0) {
                keys_.erase(it);
                result.log.push_back({"DEL", key});
            } else {
                it->second.deadline = now + time * 1000;
                result.log.push_back({"PEXPIREAT", key, std::to_string(*it->second.deadline)});
            }
            return finish(resp::integer(1));
        }
        if (command == "GET" || command == "INCR") {
            if (n != 2) return {arity, {}};
            auto it = lookup(key);
            const auto* value = it == keys_.end() ? nullptr : std::get_if<std::string>(&it->second.value);
            if (it != keys_.end() && !value) return finish(wrongType);
            if (command == "GET") return finish(value ? resp::bulk(*value) : resp::nil);
            long long count = 0;
            // Redis rejects noncanonical integers such as 01 and -0.
            if (value && (!resp::number(*value, count) || *value != std::to_string(count) ||
                          count == std::numeric_limits<long long>::max())) return finish(badNumber);
            const auto text = std::to_string(++count);
            if (value) it->second.value = text;
            else keys_.emplace(key, Entry{text, std::nullopt});
            result.log.push_back(args);
            return finish(resp::integer(count));
        }
        if (command == "LPUSH" || command == "RPOP") {
            if ((command == "LPUSH" && n < 3) || (command == "RPOP" && n != 2)) return {arity, {}};
            auto it = lookup(key);
            if (it == keys_.end()) {
                if (command == "RPOP") return finish(resp::nil);
                it = keys_.emplace(key, Entry{List{}, std::nullopt}).first;
            }
            auto* list = std::get_if<List>(&it->second.value);
            if (!list) return finish(wrongType);
            result.log.push_back(args);
            if (command == "LPUSH") {
                for (std::size_t i = 2; i < n; ++i) list->push_front(args[i]);
                return finish(resp::integer(static_cast<long long>(list->size())));
            }
            auto value = resp::bulk(list->back());
            list->pop_back();
            if (list->empty()) keys_.erase(it);
            return finish(std::move(value));
        }
        if (command == "HSET" || command == "HGET") {
            if ((command == "HSET" && (n < 4 || n % 2)) || (command == "HGET" && n != 3)) return {arity, {}};
            auto it = lookup(key);
            if (it == keys_.end()) {
                if (command == "HGET") return finish(resp::nil);
                it = keys_.emplace(key, Entry{Hash{}, std::nullopt}).first;
            }
            auto* hash = std::get_if<Hash>(&it->second.value);
            if (!hash) return finish(wrongType);
            if (command == "HGET") {
                const auto field = hash->find(args[2]);
                return finish(field == hash->end() ? resp::nil : resp::bulk(field->second));
            }
            long long added = 0;
            for (std::size_t i = 2; i < n; i += 2) added += hash->insert_or_assign(args[i], args[i + 1]).second;
            result.log.push_back(args);
            return finish(resp::integer(added));
        }
        return {"-ERR unknown command\r\n", {}};
    }
};
