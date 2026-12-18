#include "ShaderCompile.h"

#include <gs/platform/Process.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>
#include <vector>

namespace gs::cli {

namespace {

namespace fs = std::filesystem;

std::filesystem::path findShaderCompiler(std::string& toolKind)
{
    const std::pair<const char*, const char*> candidates[] = {
        {"/usr/bin/glslangValidator", "glslang"},
        {"/usr/bin/glslang", "glslang"},
        {"/usr/bin/dxc", "dxc"},
    };
    std::error_code ec;
    for (const auto& [path, kind] : candidates) {
        if (fs::is_regular_file(path, ec)) {
            toolKind = kind;
            return path;
        }
    }
    return {};
}

}

ShaderCompileResult compileFilterShader(const std::string& shader,
                                        const std::string& file,
                                        const std::string& entry)
{
    std::string kind;
    const fs::path compiler = findShaderCompiler(kind);
    if (compiler.empty()) {
        return {false, "HLSL shader compiler (glslangValidator/dxc) is not available on this Linux host"};
    }

    std::error_code ec;
    std::mt19937_64 rng{std::random_device{}()};
    const fs::path tempDir = fs::temp_directory_path(ec) / ("gs-shader-" + std::to_string(rng()));
    fs::create_directories(tempDir, ec);
    const fs::path srcPath = tempDir / "filter.hlsl";
    {
        std::ofstream out(srcPath, std::ios::binary | std::ios::trunc);
        out.write(shader.data(), static_cast<std::streamsize>(shader.size()));
    }

    std::vector<std::string> args;
    if (kind == "glslang") {
        args = {"-D", "-V", "-S", "frag", "-e", entry, "-o", (tempDir / "out.spv").string(), srcPath.string()};
    } else {
        args = {"-T", "ps_5_0", "-E", entry, srcPath.string()};
    }
    const platform::ProcessCaptureResult result =
        platform::runProcessCapture(compiler, args, tempDir, std::chrono::seconds(15));
    fs::remove_all(tempDir, ec);

    if (result.started && !result.timedOut && result.exitCode == 0) {
        return {true, {}};
    }
    if (!result.output.empty()) {
        return {false, result.output};
    }
    return {false, file + ": the shader did not compile"};
}

}
