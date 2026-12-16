#pragma once
#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace resp {
using Args = std::vector<std::string>;
constexpr std::size_t maxFrame = 1024 * 1024;
enum class Status { incomplete, invalid, complete };

inline bool number(std::string_view value, long long& result) {
    if (value.empty()) return false;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

inline Status parse(std::string_view input, Args& command, std::size_t& consumed,
                    std::size_t frameLimit = maxFrame) {
    command.clear();
    consumed = 0;
    std::size_t pos = 0;
    const auto header = [&](char type, long long& length) {
        if (pos == input.size()) return Status::incomplete;
        if (input[pos++] != type) return Status::invalid;
        const auto end = input.find("\r\n", pos);
        if (end == input.npos) return input.size() - pos > 24 ? Status::invalid : Status::incomplete;
        if (end - pos > 24 || !number(input.substr(pos, end - pos), length)) return Status::invalid;
        pos = end + 2;
        return Status::complete;
    };
    long long count = 0;
    auto status = header('*', count);
    if (status != Status::complete) return status;
    if (count < 1 || count > 1024) return Status::invalid;
    for (long long i = 0; i < count; ++i) {
        long long length = 0;
        status = header('$', length);
        if (status != Status::complete) return status;
        if (length < 0 || static_cast<unsigned long long>(length) > maxFrame) return Status::invalid;
        const auto size = static_cast<std::size_t>(length);
        if (pos + size + 2 > frameLimit) return Status::invalid;
        if (size + 2 > input.size() - pos) return Status::incomplete;
        if (input.substr(pos + size, 2) != "\r\n") return Status::invalid;
        command.emplace_back(input.substr(pos, size));
        pos += size + 2;
    }
    consumed = pos;
    return Status::complete;
}

inline std::string integer(long long value) { return ":" + std::to_string(value) + "\r\n"; }
inline std::string bulk(const std::string& value) {
    return "$" + std::to_string(value.size()) + "\r\n" + value + "\r\n";
}
inline std::string encode(const Args& args) {
    auto frame = "*" + std::to_string(args.size()) + "\r\n";
    for (const auto& arg : args) frame += bulk(arg);
    return frame;
}
inline constexpr auto nil = "$-1\r\n";
inline constexpr auto ok = "+OK\r\n";
}
