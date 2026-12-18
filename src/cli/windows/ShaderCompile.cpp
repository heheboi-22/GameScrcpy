#include "ShaderCompile.h"

#include <windows.h>

#include <d3dcompiler.h>
#include <wrl/client.h>

namespace gs::cli {

ShaderCompileResult compileFilterShader(const std::string& shader,
                                        const std::string& file,
                                        const std::string& entry)
{
    Microsoft::WRL::ComPtr<ID3DBlob> code;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    if (SUCCEEDED(D3DCompile(shader.data(), shader.size(), file.c_str(), nullptr, nullptr, entry.c_str(), "ps_5_0",
                             D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code.GetAddressOf(), errors.GetAddressOf()))) {
        return {true, {}};
    }
    return {false,
            errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize())
                   : std::string("the shader did not compile")};
}

}
