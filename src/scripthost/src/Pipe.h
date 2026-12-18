#pragma once

#include "Wire.h"

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gs::scripthost::detail {

using PipeHandle = std::intptr_t;
inline constexpr PipeHandle kInvalidPipe = -1;

class PipeWriter
{
public:
    explicit PipeWriter(PipeHandle handle) noexcept;
    ~PipeWriter();
    PipeWriter(const PipeWriter&) = delete;
    PipeWriter& operator=(const PipeWriter&) = delete;

    [[nodiscard]] bool send(const std::string& frame);

private:
    std::mutex m_mutex;
    PipeHandle m_handle = kInvalidPipe;
    bool m_broken = false;
};

class PipeReader
{
public:
    explicit PipeReader(PipeHandle handle) noexcept;
    ~PipeReader();
    PipeReader(const PipeReader&) = delete;
    PipeReader& operator=(const PipeReader&) = delete;

    [[nodiscard]] std::optional<Frame> next();

private:
    PipeHandle m_handle = kInvalidPipe;
    std::string m_buffer;
    std::size_t m_at = 0;
    std::vector<char> m_chunk;
};

[[nodiscard]] std::string handleText(PipeHandle first, PipeHandle second);
[[nodiscard]] bool handlesOf(std::string_view text, PipeHandle& first, PipeHandle& second);

}
