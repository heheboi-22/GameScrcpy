#include "ImageSection.h"

namespace gs::exthost::detail {

ImageSection::~ImageSection()
{
    closeSharedMemory(m_mapping, m_view, static_cast<std::size_t>(m_bytes));
}

std::shared_ptr<ImageSection> ImageSection::create(std::uint64_t bytes)
{
    if (bytes == 0 || bytes > kMostImageSectionBytes) {
        return nullptr;
    }
    const std::uint64_t total = (bytes + kImageSectionStep - 1) / kImageSectionStep * kImageSectionStep;
    auto made = std::make_shared<ImageSection>();
    if (!createSharedMemory(static_cast<std::size_t>(total), made->m_mapping, made->m_view)) {
        return nullptr;
    }
    made->m_bytes = total;
    return made;
}

std::shared_ptr<ImageSection> ImageSection::open(IpcHandle mapping, std::uint64_t bytes)
{
    auto made = std::make_shared<ImageSection>();
    made->m_mapping = mapping;
    if (!validHandle(mapping) || bytes == 0 || bytes > kMostImageSectionBytes) {
        return nullptr;
    }
    if (!openSharedMemory(mapping, static_cast<std::size_t>(bytes), true, made->m_view)) {
        return nullptr;
    }
    made->m_bytes = bytes;
    return made;
}

}
