#pragma once

#include <span>
#include <string>

namespace gs::scripthost {

[[nodiscard]] int serve(std::span<const std::string> args);

}
