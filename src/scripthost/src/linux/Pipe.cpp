#include "Pipe.h"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <system_error>

namespace gs::scripthost::detail {

namespace {

constexpr std::size_t kChunkBytes = std::size_t{64} << 10;
constexpr std::size_t kMostWriteBytes = std::size_t{1} << 20;
constexpr std::size_t kSizeBytes = sizeof(std::uint32_t);
constexpr std::size_t kKindBytes = sizeof(std::uint16_t);

bool handleValue(std::string_view text, PipeHandle& handle)
{
    if (text.empty() || text.size() > 10) {
        return false;
    }
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    int value = -1;
    if (std::from_chars(text.data(), text.data() + text.size(), value).ec != std::errc{} || value < 0) {
        return false;
    }
    handle = static_cast<PipeHandle>(value);
    return true;
}

}

PipeWriter::PipeWriter(PipeHandle handle) noexcept
    : m_handle(handle)
{
}

PipeWriter::~PipeWriter()
{
    if (m_handle != kInvalidPipe) {
        ::close(static_cast<int>(m_handle));
    }
}

bool PipeWriter::send(const std::string& frame)
{
    const std::scoped_lock lock(m_mutex);
    if (m_broken || m_handle == kInvalidPipe) {
        return false;
    }
    std::size_t at = 0;
    while (at < frame.size()) {
        const std::size_t chunk = std::min(frame.size() - at, kMostWriteBytes);
        const ssize_t written = ::write(static_cast<int>(m_handle), frame.data() + at, chunk);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            m_broken = true;
            return false;
        }
        if (written == 0) {
            m_broken = true;
            return false;
        }
        at += static_cast<std::size_t>(written);
    }
    return true;
}

PipeReader::PipeReader(PipeHandle handle) noexcept
    : m_handle(handle)
{
}

PipeReader::~PipeReader()
{
    if (m_handle != kInvalidPipe) {
        ::close(static_cast<int>(m_handle));
    }
}

std::optional<Frame> PipeReader::next()
{
    for (;;) {
        const std::size_t available = m_buffer.size() - m_at;
        if (available >= kSizeBytes) {
            std::uint32_t size = 0;
            std::memcpy(&size, m_buffer.data() + m_at, kSizeBytes);
            if (size < kKindBytes || size > kMostFrameBytes) {
                return std::nullopt;
            }
            if (available >= kSizeBytes + size) {
                std::uint16_t kind = 0;
                std::memcpy(&kind, m_buffer.data() + m_at + kSizeBytes, kKindBytes);
                Frame frame{static_cast<Kind>(kind), m_buffer.substr(m_at + kSizeBytes + kKindBytes, size - kKindBytes)};
                m_at += kSizeBytes + size;
                if (m_at == m_buffer.size()) {
                    m_buffer.clear();
                    m_at = 0;
                }
                return frame;
            }
        }
        if (m_at > 0) {
            m_buffer.erase(0, m_at);
            m_at = 0;
        }
        if (m_chunk.empty()) {
            m_chunk.resize(kChunkBytes);
        }
        if (m_handle == kInvalidPipe) {
            return std::nullopt;
        }
        ssize_t got = 0;
        do {
            got = ::read(static_cast<int>(m_handle), m_chunk.data(), m_chunk.size());
        } while (got < 0 && errno == EINTR);
        if (got <= 0) {
            return std::nullopt;
        }
        m_buffer.append(m_chunk.data(), static_cast<std::size_t>(got));
    }
}

std::string handleText(PipeHandle first, PipeHandle second)
{
    return std::to_string(first) + "," + std::to_string(second);
}

bool handlesOf(std::string_view text, PipeHandle& first, PipeHandle& second)
{
    const std::size_t comma = text.find(',');
    return comma != std::string_view::npos && handleValue(text.substr(0, comma), first) &&
           handleValue(text.substr(comma + 1), second);
}

}
