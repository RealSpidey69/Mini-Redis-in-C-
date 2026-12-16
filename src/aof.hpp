#pragma once
#include "store.hpp"
#include <cerrno>
#include <fcntl.h>
#include <stdexcept>
#include <string>
#include <system_error>
#include <sys/file.h>
#include <unistd.h>

inline std::system_error syscallError(const char* operation) {
    return std::system_error(errno, std::generic_category(), operation);
}

class Aof {
    int fd_ = -1;
    bool sync_;
public:
    Aof(const std::string& path, bool sync) : sync_(sync) {
        if (path.empty()) return;
        fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        if (fd_ < 0) throw syscallError("open AOF");
        if (::flock(fd_, LOCK_EX | LOCK_NB) < 0) {
            auto error = syscallError("lock AOF");
            ::close(fd_);
            throw error;
        }
    }
    ~Aof() { if (fd_ >= 0) ::close(fd_); }
    Aof(const Aof&) = delete;
    Aof& operator=(const Aof&) = delete;
    bool enabled() const { return fd_ >= 0; }

    void load(Store& store) {
        if (!enabled()) return;
        // An absolute expiry can have a longer encoding than its EXPIRE request.
        constexpr auto recordLimit = resp::maxFrame + 64;
        char chunk[16384];
        std::string buffer;
        off_t good = 0;
        while (true) {
            const auto count = ::read(fd_, chunk, sizeof chunk);
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) throw syscallError("read AOF");
            if (count == 0) break;
            buffer.append(chunk, static_cast<std::size_t>(count));
            std::size_t cursor = 0;
            while (cursor < buffer.size()) {
                resp::Args args;
                std::size_t used;
                const auto status = resp::parse(std::string_view(buffer).substr(cursor), args, used, recordLimit);
                if (status == resp::Status::incomplete) break;
                if (status == resp::Status::invalid || store.execute(args, 0, true).response[0] == '-') {
                    throw std::runtime_error("Invalid AOF record at byte " + std::to_string(good));
                }
                cursor += used;
                good += static_cast<off_t>(used);
            }
            buffer.erase(0, cursor);
            if (buffer.size() >= recordLimit) throw std::runtime_error("AOF frame too large");
        }
        // A process can die mid-write. Drop only the incomplete final frame.
        if (!buffer.empty()) {
            if (::ftruncate(fd_, good) < 0) throw syscallError("truncate AOF tail");
            if (::fdatasync(fd_) < 0) throw syscallError("sync repaired AOF");
        }
    }

    void append(const std::vector<resp::Args>& changes) {
        if (!enabled() || changes.empty()) return;
        std::string bytes;
        for (const auto& change : changes) bytes += resp::encode(change);
        std::size_t written = 0;
        while (written < bytes.size()) {
            const auto count = ::write(fd_, bytes.data() + written, bytes.size() - written);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) throw syscallError("append AOF");
            written += static_cast<std::size_t>(count);
        }
        if (sync_ && ::fdatasync(fd_) < 0) throw syscallError("sync AOF");
    }
};
