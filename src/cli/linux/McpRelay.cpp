#include "McpRelay.h"

#include <gs/base/JsonNesting.h>
#include <gs/platform/Console.h>
#include <gs/platform/PipeName.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace gs::cli {

namespace {

using Json = nlohmann::json;

constexpr int kSuccess = 0;
constexpr int kProblems = 1;
constexpr int kUsage = 2;
constexpr std::size_t kChunkBytes = 64 * 1024;
constexpr std::chrono::milliseconds kBusyBudget{1500};
constexpr std::size_t kMostLineBytes = std::size_t{32} << 20;
constexpr int kRefused = -32001;

struct Shared {
    std::mutex mutex;
    long long outstanding = 0;
    bool inputEnded = false;
};

int connectTo(const std::string& path, int& outError)
{
    const auto deadline = std::chrono::steady_clock::now() + kBusyBudget;
    for (;;) {
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            outError = errno;
            return -1;
        }
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (path.size() >= sizeof(addr.sun_path)) {
            ::close(fd);
            outError = ENAMETOOLONG;
            return -1;
        }
        std::memcpy(addr.sun_path, path.data(), path.size() + 1);
        if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0) {
            outError = 0;
            return fd;
        }
        const int err = errno;
        ::close(fd);
        if (err != EAGAIN && err != EWOULDBLOCK) {
            outError = err;
            return -1;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            outError = EBUSY;
            return -1;
        }
        ::poll(nullptr, 0, 15);
    }
}

bool writeAll(int fd, const char* data, std::size_t size)
{
    while (size > 0) {
        const ssize_t written = ::write(fd, data, std::min(size, kChunkBytes));
        if (written > 0) {
            data += written;
            size -= static_cast<std::size_t>(written);
        } else if (written < 0 && errno == EINTR) {
            continue;
        } else {
            return false;
        }
    }
    return true;
}

long long expectedReplies(std::string_view line)
{
    const Json message = Json::parse(line, nullptr, false);
    if (!message.is_object() || !message.contains("method")) {
        return 0;
    }
    if (message.contains("id")) {
        return 1;
    }
    const Json& method = message["method"];
    return method.is_string() && method.get_ref<const std::string&>() == "notifications/cancelled" ? -1 : 0;
}

class Replies {
public:
    long long count(const char* data, std::size_t size)
    {
        long long answered = 0;
        for (std::size_t index = 0; index < size; ++index) {
            const char c = data[index];
            if (c != '\n') {
                if (m_head.size() < kSniffBytes) {
                    m_head += c;
                } else {
                    m_long = true;
                }
                continue;
            }
            answered += (m_long || answers(m_head)) ? 1 : 0;
            m_head.clear();
            m_long = false;
        }
        return answered;
    }

private:
    static constexpr std::size_t kSniffBytes = 4096;

    static bool answers(std::string_view line)
    {
        const Json message = Json::parse(line, nullptr, false);
        return !message.is_object() || !message.contains("method");
    }

    std::string m_head;
    bool m_long = false;
};

std::string refuseText(int error, const std::string& name)
{
    const std::string said = std::strerror(error);
    if (error == ENOENT || error == ECONNREFUSED) {
        return std::format("no GameScrcpy AI connection at {} ({}). Either GameScrcpy is not running, or it does not let "
                           "AI clients connect; turn on Settings > MCP connection > Allow AI to connect through "
                           "MCP, then start this server again from the same data directory.",
                           name, said);
    }
    if (error == EACCES || error == EPERM) {
        return std::format("GameScrcpy does not let this program use its AI connection at {} ({}). Start gs mcp as "
                           "the user who runs GameScrcpy.",
                           name, said);
    }
    if (error == EBUSY || error == EAGAIN) {
        return std::format("GameScrcpy's AI connection at {} was busy for {} ms and did not answer ({}); try again.",
                           name, kBusyBudget.count(), said);
    }
    return std::format("GameScrcpy's AI connection at {} cannot be opened ({}).", name, said);
}

void report(const std::string& text)
{
    std::cerr << "gs mcp: " << text << '\n';
}

int refuse(const std::string& reason)
{
    std::string buffer;
    std::vector<char> chunk(kChunkBytes);
    for (;;) {
        for (std::size_t newline = buffer.find('\n'); newline != std::string::npos; newline = buffer.find('\n')) {
            const std::string line = buffer.substr(0, newline);
            buffer.erase(0, newline + 1);
            if (!jsonNestingWithin(line, kMostJsonNesting)) {
                continue;
            }
            const Json message = Json::parse(line, nullptr, false);
            if (message.is_object() && message.contains("method") && message.contains("id")) {
                const Json reply = {{"jsonrpc", "2.0"},
                                    {"id", message.at("id")},
                                    {"error", {{"code", kRefused}, {"message", reason}}}};
                const std::string text = reply.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
                static_cast<void>(writeAll(STDOUT_FILENO, text.data(), text.size()));
                report(reason);
                return kProblems;
            }
        }
        const ssize_t read = ::read(STDIN_FILENO, chunk.data(), kChunkBytes);
        if (buffer.size() > kMostLineBytes || read <= 0) {
            if (read < 0 && errno == EINTR) {
                continue;
            }
            report(reason);
            return kProblems;
        }
        buffer.append(chunk.data(), static_cast<std::size_t>(read));
    }
}

int relay(int sock)
{
    auto shared = std::make_shared<Shared>();
    std::vector<char> chunk(kChunkBytes);
    std::string line;
    Replies replies;

    struct pollfd fds[2]{};
    fds[0].fd = STDIN_FILENO;
    fds[0].events = POLLIN;
    fds[1].fd = sock;
    fds[1].events = POLLIN;

    bool stdinOpen = true;
    for (;;) {
        fds[0].fd = stdinOpen ? STDIN_FILENO : -1;
        const int ready = ::poll(fds, 2, -1);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (stdinOpen && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
            const ssize_t n = ::read(STDIN_FILENO, chunk.data(), kChunkBytes);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                stdinOpen = false;
                const std::scoped_lock lock(shared->mutex);
                shared->inputEnded = true;
                if (shared->outstanding <= 0) {
                    ::close(sock);
                    return kSuccess;
                }
            } else {
                long long expected = 0;
                for (ssize_t index = 0; index < n; ++index) {
                    const char c = chunk[static_cast<std::size_t>(index)];
                    if (c != '\n') {
                        if (line.size() <= kMostLineBytes) {
                            line += c;
                        }
                        continue;
                    }
                    expected += expectedReplies(line);
                    line.clear();
                }
                {
                    const std::scoped_lock lock(shared->mutex);
                    shared->outstanding += expected;
                }
                if (!writeAll(sock, chunk.data(), static_cast<std::size_t>(n))) {
                    break;
                }
            }
        }
        if (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) {
            const ssize_t n = ::read(sock, chunk.data(), kChunkBytes);
            if (n <= 0) {
                if (n < 0 && errno == EINTR) {
                    continue;
                }
                break;
            }
            if (!writeAll(STDOUT_FILENO, chunk.data(), static_cast<std::size_t>(n))) {
                break;
            }
            const long long answered = replies.count(chunk.data(), static_cast<std::size_t>(n));
            const std::scoped_lock lock(shared->mutex);
            shared->outstanding -= answered;
            if (shared->inputEnded && shared->outstanding <= 0) {
                ::close(sock);
                return kSuccess;
            }
        }
    }
    ::close(sock);
    const std::scoped_lock lock(shared->mutex);
    if (shared->inputEnded) {
        return kSuccess;
    }
    std::cerr << "gs mcp: GameScrcpy closed the connection\n";
    return kProblems;
}

}

int runMcpRelay(const std::vector<std::wstring_view>& args)
{
    if (!args.empty()) {
        std::cerr << "usage: gs mcp\n";
        return kUsage;
    }
    std::string path = platform::wideToUtf8(platform::mcpPipeName());
    if (!path.empty() && path.front() != '/') {
        path = "/tmp/" + path;
    }
    int error = 0;
    const int sock = connectTo(path, error);
    if (sock < 0) {
        return refuse(refuseText(error, path));
    }
    return relay(sock);
}

}
