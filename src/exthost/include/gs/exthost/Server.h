#pragma once

#include <span>
#include <string>

namespace gs::exthost {

[[nodiscard]] int serve(std::span<const std::string> args);

}
