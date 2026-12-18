// Linux POSIX atomic file operations.

#include "gs/platform/AtomicFile.h"

#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <sys/stat.h>
#include <unistd.h>

namespace gs::platform {

namespace {

std::error_code errnoCode(int err = errno) noexcept
{
    return std::error_code(err, std::generic_category());
}

void fsyncDir(const std::filesystem::path& dir) noexcept
{
    const std::filesystem::path target = dir.empty() ? std::filesystem::path(".") : dir;
    const int fd = ::open(target.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd >= 0) {
        ::fsync(fd);
        ::close(fd);
    }
}

}

bool fileBusy(const std::error_code& error) noexcept
{
    const int v = error.value();
    return error.category() == std::generic_category() && (v == EBUSY || v == EAGAIN || v == ETXTBSY);
}

bool fileMissing(const std::error_code& error) noexcept
{
    return error.category() == std::generic_category() && error.value() == ENOENT;
}

std::error_code writeFileAtomically(const std::filesystem::path& target, std::string_view contents,
                                    WhenBusy /*busy*/) noexcept
{
    try {
        const auto parent = target.parent_path();
        const auto tmp = parent / (target.filename().string() + ".tmp");

        const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0)
            return errnoCode();

        std::size_t written = 0;
        while (written < contents.size()) {
            const ssize_t n = ::write(fd, contents.data() + written, contents.size() - written);
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                const auto ec = errnoCode();
                ::close(fd);
                ::unlink(tmp.c_str());
                return ec;
            }
            written += static_cast<std::size_t>(n);
        }
        if (::fsync(fd) != 0) {
            const auto ec = errnoCode();
            ::close(fd);
            ::unlink(tmp.c_str());
            return ec;
        }
        if (::close(fd) != 0) {
            const auto ec = errnoCode();
            ::unlink(tmp.c_str());
            return ec;
        }
        if (::rename(tmp.c_str(), target.c_str()) != 0) {
            const auto ec = errnoCode();
            ::unlink(tmp.c_str());
            return ec;
        }
        fsyncDir(parent);
        return {};
    } catch (...) {
        return std::make_error_code(std::errc::not_enough_memory);
    }
}

std::error_code readFile(const std::filesystem::path& file, std::size_t mostBytes, std::string& contents,
                         WhenBusy /*busy*/) noexcept
{
    try {
        contents.clear();
        const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return errnoCode();

        struct stat st{};
        if (::fstat(fd, &st) == 0 && st.st_size > 0) {
            const auto size = static_cast<std::size_t>(st.st_size);
            if (size > mostBytes) {
                ::close(fd);
                return std::make_error_code(std::errc::file_too_large);
            }
            contents.reserve(size);
        }

        char buf[8192];
        for (;;) {
            const ssize_t n = ::read(fd, buf, sizeof(buf));
            if (n == 0)
                break;
            if (n < 0) {
                if (errno == EINTR)
                    continue;
                const auto ec = errnoCode();
                ::close(fd);
                contents.clear();
                return ec;
            }
            if (contents.size() + static_cast<std::size_t>(n) > mostBytes) {
                ::close(fd);
                contents.clear();
                return std::make_error_code(std::errc::file_too_large);
            }
            contents.append(buf, static_cast<std::size_t>(n));
        }
        ::close(fd);
        return {};
    } catch (...) {
        contents.clear();
        return std::make_error_code(std::errc::not_enough_memory);
    }
}

std::error_code flushFile(const std::filesystem::path& file) noexcept
{
    const int fd = ::open(file.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return errnoCode();
    const int rc = ::fsync(fd);
    const int err = errno;
    ::close(fd);
    return rc == 0 ? std::error_code{} : errnoCode(err);
}

std::error_code flushTree(const std::filesystem::path& directory) noexcept
{
    try {
        std::error_code ec;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, ec)) {
            if (ec)
                return ec;
            if (entry.is_regular_file(ec)) {
                if (const auto fec = flushFile(entry.path()))
                    return fec;
            } else if (entry.is_directory(ec)) {
                fsyncDir(entry.path());
            }
        }
        fsyncDir(directory);
        return ec;
    } catch (...) {
        return std::make_error_code(std::errc::io_error);
    }
}

std::error_code replaceFile(const std::filesystem::path& from, const std::filesystem::path& to,
                            WhenBusy /*busy*/) noexcept
{
    if (::rename(from.c_str(), to.c_str()) != 0)
        return errnoCode();
    fsyncDir(to.parent_path());
    return {};
}

std::error_code removeFile(const std::filesystem::path& file, WhenBusy /*busy*/) noexcept
{
    if (::unlink(file.c_str()) != 0) {
        if (errno == ENOENT || errno == ENOTDIR) {
            return {};
        }
        return errnoCode();
    }
    return {};
}

}
