// Linux OpenSSL cryptography implementation.

#include "gs/platform/Crypto.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <unistd.h>

namespace gs::platform {

namespace {

Sha256Digest deriveUserKey(std::span<const std::uint8_t> entropy)
{
    std::string seed = "GameScrcpy-Linux-UserKey-v1:";
    seed += std::to_string(::getuid());
    if (const char* home = std::getenv("HOME")) {
        seed += ":";
        seed += home;
    }
    return hmacSha256(
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(seed.data()), seed.size()),
        {entropy});
}

}

Sha256Digest sha256(std::span<const std::uint8_t> data)
{
    Sha256Digest digest{};
    unsigned int len = 0;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx)
        throw std::runtime_error("EVP_MD_CTX_new failed");
    const bool ok = EVP_DigestInit_ex(ctx, EVP_sha256(), nullptr) == 1
        && (data.empty() || EVP_DigestUpdate(ctx, data.data(), data.size()) == 1)
        && EVP_DigestFinal_ex(ctx, digest.data(), &len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok)
        throw std::runtime_error("SHA-256 failed");
    return digest;
}

Sha256Digest hmacSha256(std::span<const std::uint8_t> key,
                        std::initializer_list<std::span<const std::uint8_t>> parts)
{
    Sha256Digest digest{};
    std::vector<std::uint8_t> combined;
    std::size_t total = 0;
    for (const auto part : parts)
        total += part.size();
    combined.reserve(total);
    for (const auto part : parts)
        combined.insert(combined.end(), part.begin(), part.end());

    unsigned int len = 0;
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              combined.empty() ? nullptr : combined.data(), combined.size(),
              digest.data(), &len)) {
        throw std::runtime_error("HMAC-SHA256 failed");
    }
    return digest;
}

void randomBytes(std::span<std::uint8_t> out)
{
    if (out.empty())
        return;
    if (RAND_bytes(out.data(), static_cast<int>(out.size())) != 1)
        throw std::runtime_error("RAND_bytes failed");
}

std::string toHex(std::span<const std::uint8_t> bytes)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (const std::uint8_t b : bytes) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

std::vector<std::uint8_t> aesGcmSeal(std::span<const std::uint8_t, kAesGcmKeySize> key,
                                     std::span<const std::uint8_t, kAesGcmNonceSize> nonce,
                                     std::span<const std::uint8_t> plaintext,
                                     std::span<const std::uint8_t> aad)
{
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx)
        throw std::runtime_error("EVP_CIPHER_CTX_new failed");

    std::vector<std::uint8_t> out(plaintext.size() + kAesGcmTagSize);
    int len = 0;
    int total = 0;
    bool ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) == 1
        && EVP_EncryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1;
    if (ok && !aad.empty())
        ok = EVP_EncryptUpdate(ctx, nullptr, &len, aad.data(), static_cast<int>(aad.size())) == 1;
    if (ok && !plaintext.empty()) {
        ok = EVP_EncryptUpdate(ctx, out.data(), &len, plaintext.data(), static_cast<int>(plaintext.size())) == 1;
        total += len;
    }
    if (ok) {
        ok = EVP_EncryptFinal_ex(ctx, out.data() + total, &len) == 1;
        total += len;
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, static_cast<int>(kAesGcmTagSize), out.data() + total) == 1;
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok)
        throw std::runtime_error("AES-GCM seal failed");
    out.resize(static_cast<std::size_t>(total) + kAesGcmTagSize);
    return out;
}

std::optional<std::vector<std::uint8_t>> aesGcmOpen(std::span<const std::uint8_t, kAesGcmKeySize> key,
                                                    std::span<const std::uint8_t, kAesGcmNonceSize> nonce,
                                                    std::span<const std::uint8_t> sealed,
                                                    std::span<const std::uint8_t> aad)
{
    if (sealed.size() < kAesGcmTagSize)
        return std::nullopt;
    const std::size_t ctSize = sealed.size() - kAesGcmTagSize;
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    if (!ctx)
        return std::nullopt;

    std::vector<std::uint8_t> out(ctSize);
    int len = 0;
    int total = 0;
    bool ok = EVP_DecryptInit_ex(ctx, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1
        && EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(nonce.size()), nullptr) == 1
        && EVP_DecryptInit_ex(ctx, nullptr, nullptr, key.data(), nonce.data()) == 1;
    if (ok && !aad.empty())
        ok = EVP_DecryptUpdate(ctx, nullptr, &len, aad.data(), static_cast<int>(aad.size())) == 1;
    if (ok && ctSize > 0) {
        ok = EVP_DecryptUpdate(ctx, out.data(), &len, sealed.data(), static_cast<int>(ctSize)) == 1;
        total += len;
    }
    if (ok) {
        ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(kAesGcmTagSize),
                                 const_cast<std::uint8_t*>(sealed.data() + ctSize)) == 1;
    }
    if (ok) {
        ok = EVP_DecryptFinal_ex(ctx, out.data() + total, &len) == 1;
        total += len;
    }
    EVP_CIPHER_CTX_free(ctx);
    if (!ok)
        return std::nullopt;
    out.resize(static_cast<std::size_t>(total));
    return out;
}

std::optional<std::vector<std::uint8_t>> protectForUser(std::span<const std::uint8_t> secret,
                                                        std::span<const std::uint8_t> entropy)
{
    try {
        const auto key = deriveUserKey(entropy);
        std::array<std::uint8_t, kAesGcmNonceSize> nonce{};
        randomBytes(nonce);
        auto sealed = aesGcmSeal(key, nonce, secret, entropy);
        std::vector<std::uint8_t> blob;
        blob.reserve(nonce.size() + sealed.size());
        blob.insert(blob.end(), nonce.begin(), nonce.end());
        blob.insert(blob.end(), sealed.begin(), sealed.end());
        return blob;
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<std::vector<std::uint8_t>> unprotectForUser(std::span<const std::uint8_t> blob,
                                                          std::span<const std::uint8_t> entropy)
{
    if (blob.size() < kAesGcmNonceSize + kAesGcmTagSize)
        return std::nullopt;
    try {
        const auto key = deriveUserKey(entropy);
        std::array<std::uint8_t, kAesGcmNonceSize> nonce{};
        std::memcpy(nonce.data(), blob.data(), nonce.size());
        return aesGcmOpen(key, nonce, blob.subspan(kAesGcmNonceSize), entropy);
    } catch (...) {
        return std::nullopt;
    }
}

}
