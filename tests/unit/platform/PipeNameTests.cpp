#include <gs/platform/PipeName.h>

#include <doctest/doctest.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <cstdlib>
#include <filesystem>
#endif

#include <cwctype>
#include <string>
#include <string_view>

namespace {

class SavedVariable
{
public:
    explicit SavedVariable(const wchar_t* name)
        : m_name(name)
    {
#ifdef _WIN32
        const DWORD size = GetEnvironmentVariableW(m_name.c_str(), nullptr, 0);
        if (size > 0) {
            std::wstring buffer(size, L'\0');
            const DWORD length = GetEnvironmentVariableW(m_name.c_str(), buffer.data(), size);
            m_had = length > 0 && length < size;
            if (m_had) {
                buffer.resize(length);
                m_value = std::move(buffer);
            }
        }
#else
        m_utf8Name = toUtf8(m_name);
        if (const char* current = std::getenv(m_utf8Name.c_str()); current != nullptr) {
            m_had = true;
            m_utf8Value = current;
        }
#endif
    }
    ~SavedVariable()
    {
#ifdef _WIN32
        if (m_had) {
            SetEnvironmentVariableW(m_name.c_str(), m_value.c_str());
        } else {
            SetEnvironmentVariableW(m_name.c_str(), nullptr);
        }
#else
        if (m_had) {
            ::setenv(m_utf8Name.c_str(), m_utf8Value.c_str(), 1);
        } else {
            ::unsetenv(m_utf8Name.c_str());
        }
#endif
    }
    SavedVariable(const SavedVariable&) = delete;
    SavedVariable& operator=(const SavedVariable&) = delete;

    void set(std::wstring_view value)
    {
#ifdef _WIN32
        SetEnvironmentVariableW(m_name.c_str(), std::wstring(value).c_str());
#else
        const std::string utf8 = toUtf8(value);
        ::setenv(m_utf8Name.c_str(), utf8.c_str(), 1);
#endif
    }
    void clear()
    {
#ifdef _WIN32
        SetEnvironmentVariableW(m_name.c_str(), nullptr);
#else
        ::unsetenv(m_utf8Name.c_str());
#endif
    }

private:
#ifndef _WIN32
    static std::string toUtf8(std::wstring_view text)
    {
        const std::u8string u8 = std::filesystem::path(text).u8string();
        return {reinterpret_cast<const char*>(u8.data()), u8.size()};
    }
    std::string m_utf8Name;
    std::string m_utf8Value;
#endif
    std::wstring m_name;
    std::wstring m_value;
    bool m_had = false;
};

}

TEST_CASE("R10: the MCP pipe is named after the data folder, so two data folders listen on separate pipes")
{
    SavedVariable data(L"GS_DATA_DIR");
    SavedVariable pipe(L"GS_MCP_PIPE");
    data.clear();
    pipe.clear();
    CHECK(gs::platform::mcpPipeName() == L"GameScrcpy-MCP");

    data.set(L"D:\\one\\GameScrcpy");
    const std::wstring first = gs::platform::mcpPipeName();
    CHECK(first.starts_with(L"GameScrcpy-MCP-"));
    CHECK(first.size() == std::wstring_view(L"GameScrcpy-MCP-").size() + 12);
    for (const wchar_t c : first.substr(std::wstring_view(L"GameScrcpy-MCP-").size())) {
        CHECK(iswxdigit(c) != 0);
    }

    data.set(L"d:/one/./GameScrcpy/");
    CHECK(gs::platform::mcpPipeName() == first);

    data.set(L"D:\\one\\GameScrcpy2");
    CHECK(gs::platform::mcpPipeName() != first);

    pipe.set(L"chosen");
    CHECK(gs::platform::mcpPipeName() == L"chosen");
}
