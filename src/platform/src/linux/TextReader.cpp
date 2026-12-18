// Linux OCR backend stub (WinRT OCR replacement point).

#include "gs/platform/TextReader.h"

namespace gs::platform {

namespace {

bool isCjk(char32_t c) noexcept
{
    return (c >= 0x3000 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF00 && c <= 0xFFEF);
}

}

Expected<TextResult, TextProblem> readText(const std::uint8_t* /*grey*/, int /*width*/, int /*height*/,
                                           std::ptrdiff_t /*stride*/, std::string_view /*language*/)
{
    return gs::Unexpected(TextProblem::NoLanguage);
}

std::vector<std::string> textLanguages()
{
    return {};
}

bool joinsWithSpace(char32_t before, char32_t after) noexcept
{
    if (before == 0 || after == 0)
        return false;
    return !isCjk(before) && !isCjk(after);
}

TextLanguages::TextLanguages(Done done)
{
    if (done)
        done(textLanguages());
}

TextLanguages::~TextLanguages() = default;

}
