#pragma once

#include <filesystem>
#include <string_view>

namespace gs::exthost::detail {

[[nodiscard]] std::filesystem::path containerShareDir(std::string_view extension);

}
