#pragma once

#include <string>

namespace gs::cli {

struct ShaderCompileResult {
    bool ok = false;
    std::string errors;
};

[[nodiscard]] ShaderCompileResult compileFilterShader(const std::string& shader,
                                                      const std::string& file,
                                                      const std::string& entry);

}
