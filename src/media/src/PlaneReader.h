#pragma once

#include "gs/media/GpuHandle.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

struct AVFrame;

namespace gs::media {

struct Planes {
    const std::uint8_t* luma = nullptr;
    std::ptrdiff_t lumaPitch = 0;
    const std::uint8_t* cb = nullptr;
    const std::uint8_t* cr = nullptr;
    std::ptrdiff_t chromaPitch = 0;
    std::ptrdiff_t chromaStep = 1;
};

class PlaneReader
{
public:
    explicit PlaneReader(NativeGpuDevice device);
    ~PlaneReader();
    PlaneReader(const PlaneReader&) = delete;
    PlaneReader& operator=(const PlaneReader&) = delete;

    bool read(const AVFrame& frame, const std::function<void(const Planes&)>& use);

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}
