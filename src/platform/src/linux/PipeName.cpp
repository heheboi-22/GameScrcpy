// Linux IPC socket name for the local MCP server (matches Windows PipeName contract).

#include "gs/platform/PipeName.h"

#include "gs/platform/Console.h"
#include "gs/platform/Crypto.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwctype>
#include <filesystem>
#include <span>
#include <string>

namespace gs::platform {

namespace {

std::wstring environmentText(const char* name)
{
    const char* value = std::getenv(name);
    if (value == nullptr || *value == '\0') {
        return {};
    }
    return utf8ToWide(value);
}

}

std::wstring mcpPipeName()
{
    const std::wstring overridden = environmentText("GS_MCP_PIPE");
    if (!overridden.empty()) {
        return overridden;
    }
    std::wstring name = L"GameScrcpy-MCP";
    const std::wstring data = environmentText("GS_DATA_DIR");
    if (data.empty()) {
        return name;
    }
    std::wstring normalized(data);
    std::ranges::replace(normalized, L'\\', L'/');
    std::wstring cleaned = std::filesystem::path(normalized).lexically_normal().generic_wstring();
    while (!cleaned.empty() && cleaned.back() == L'/') {
        cleaned.pop_back();
    }
    std::ranges::transform(cleaned, cleaned.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    const std::string bytes = wideToUtf8(cleaned);
    const Sha256Digest digest = sha256(std::span(reinterpret_cast<const std::uint8_t*>(bytes.data()), bytes.size()));
    const std::string hex = toHex(digest);
    name += L'-';
    name.append(hex.begin(), hex.begin() + 12);
    return name;
}

}
