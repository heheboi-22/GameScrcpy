#include "gs/exthost/Hosted.h"
#include "linux/Container.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

namespace gs::exthost {

namespace detail {

namespace {

std::string sanitizeContainerId(std::string_view extension)
{
    std::ostringstream out;
    out << std::hex << std::setfill('0');
    for (const unsigned char ch : extension) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' ||
            ch == '-' || ch == '_') {
            out << static_cast<char>(ch);
        } else {
            out << '_' << std::setw(2) << static_cast<unsigned>(ch);
        }
    }
    std::string result = out.str();
    if (result.empty() || result == "." || result == "..") {
        result = "ext";
    }
    return result;
}

std::filesystem::path containerShareRoot()
{
    std::error_code ec;
    if (const char* runtimeDir = std::getenv("XDG_RUNTIME_DIR"); runtimeDir != nullptr && *runtimeDir != '\0') {
        const std::filesystem::path base(runtimeDir);
        if (std::filesystem::is_directory(base, ec) && !ec) {
            return base / "gamescrcpy-containers";
        }
    }
    std::filesystem::path tmp = std::filesystem::temp_directory_path(ec);
    if (ec || tmp.empty()) {
        tmp = "/tmp";
    }
    return tmp / ("gamescrcpy-containers-" + std::to_string(static_cast<unsigned long>(::getuid())));
}

}

std::filesystem::path containerShareDir(std::string_view extension)
{
    return containerShareRoot() / sanitizeContainerId(extension);
}

}

bool forgetContainer(std::string_view extension)
{
    std::error_code ec;
    std::filesystem::remove_all(detail::containerShareDir(extension), ec);
    return !ec;
}

bool shareWithContainer(std::string_view extension, std::filesystem::path& file, std::string& problem)
{
    std::error_code error;
    if (file.empty() || !std::filesystem::exists(file, error) || error) {
        problem = "the file to share with the extension does not exist";
        return false;
    }
    const std::filesystem::path dir = detail::containerShareDir(extension);
    std::filesystem::create_directories(dir, error);
    if (error) {
        problem = "the container share folder could not be created: " + error.message();
        return false;
    }
    ::chmod(dir.c_str(), 0700);
    const std::filesystem::path target = dir / file.filename();
    std::filesystem::remove(target, error);
    error.clear();
    std::filesystem::create_hard_link(file, target, error);
    if (error) {
        error.clear();
        std::filesystem::copy_file(file, target, std::filesystem::copy_options::overwrite_existing, error);
        if (error) {
            problem = "the file could not be shared with the extension: " + error.message();
            return false;
        }
    }
    file = target;
    return true;
}

}
