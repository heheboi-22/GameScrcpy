// Linux user-scoped encrypted credential store (XDG data dir with 0600 permissions).

#include "gs/platform/Credentials.h"
#include "gs/platform/AtomicFile.h"
#include "gs/platform/Crypto.h"

#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>

namespace gs::platform {

namespace {

bool isValidUtf8Target(std::string_view text) noexcept
{
    if (text.empty()) {
        return false;
    }
    std::size_t i = 0;
    while (i < text.size()) {
        const auto b0 = static_cast<unsigned char>(text[i]);
        if (b0 == 0) {
            return false;
        }
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        std::size_t need = 0;
        std::uint32_t cp = 0;
        if ((b0 & 0xE0) == 0xC0) {
            need = 1;
            cp = b0 & 0x1Fu;
        } else if ((b0 & 0xF0) == 0xE0) {
            need = 2;
            cp = b0 & 0x0Fu;
        } else if ((b0 & 0xF8) == 0xF0) {
            need = 3;
            cp = b0 & 0x07u;
        } else {
            return false;
        }
        if (i + need >= text.size()) {
            return false;
        }
        for (std::size_t k = 1; k <= need; ++k) {
            const auto bk = static_cast<unsigned char>(text[i + k]);
            if ((bk & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (bk & 0x3Fu);
        }
        if ((need == 1 && cp < 0x80) || (need == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) ||
            (need == 3 && (cp < 0x10000 || cp > 0x10FFFF))) {
            return false;
        }
        i += need + 1;
    }
    return true;
}

std::filesystem::path credentialPath(std::string_view target)
{
    std::filesystem::path base;
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
        base = xdg;
    } else if (const char* home = std::getenv("HOME"); home && *home) {
        base = std::filesystem::path(home) / ".local" / "share";
    } else {
        base = "/tmp";
    }
    const auto hash = toHex(sha256(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(target.data()), target.size())));
    return base / "GameScrcpy" / "credentials" / (hash + ".bin");
}

}

std::error_code writeCredential(std::string_view target, std::string_view secret) noexcept
{
    if (!isValidUtf8Target(target)) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    if (secret.size() > kMostSecretBytes) {
        return std::make_error_code(std::errc::value_too_large);
    }
    try {
        const auto path = credentialPath(target);
        std::error_code dirEc;
        std::filesystem::create_directories(path.parent_path(), dirEc);
        if (dirEc) {
            return dirEc;
        }
        const auto entropy = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(target.data()), target.size());
        const auto blob = protectForUser(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(secret.data()), secret.size()),
            entropy);
        if (!blob) {
            return std::make_error_code(std::errc::io_error);
        }
        const auto ec = writeFileAtomically(
            path, std::string_view(reinterpret_cast<const char*>(blob->data()), blob->size()));
        if (!ec) {
            ::chmod(path.c_str(), 0600);
        }
        return ec;
    } catch (...) {
        return std::make_error_code(std::errc::not_enough_memory);
    }
}

Expected<std::string, std::error_code> readCredential(std::string_view target) noexcept
{
    if (!isValidUtf8Target(target)) {
        return gs::Unexpected(std::make_error_code(std::errc::invalid_argument));
    }
    try {
        std::string raw;
        if (const auto ec = readFile(credentialPath(target), kMostSecretBytes + 128, raw)) {
            return gs::Unexpected(ec);
        }
        const auto entropy = std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(target.data()), target.size());
        const auto plain = unprotectForUser(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size()),
            entropy);
        if (!plain) {
            return gs::Unexpected(std::make_error_code(std::errc::io_error));
        }
        return std::string(reinterpret_cast<const char*>(plain->data()), plain->size());
    } catch (...) {
        return gs::Unexpected(std::make_error_code(std::errc::not_enough_memory));
    }
}

std::error_code deleteCredential(std::string_view target) noexcept
{
    if (!isValidUtf8Target(target)) {
        return std::make_error_code(std::errc::invalid_argument);
    }
    try {
        const auto ec = removeFile(credentialPath(target));
        return fileMissing(ec) ? std::error_code{} : ec;
    } catch (...) {
        return std::make_error_code(std::errc::not_enough_memory);
    }
}

bool credentialMissing(const std::error_code& error) noexcept
{
    return fileMissing(error);
}

}
