#pragma once

#include <openssl/evp.h>
#include <openssl/x509.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace archboot {
// Sign the exact bytes, including the domain's terminating NUL. Keep the
// existing image-catalog domain unchanged when adding a different document.
template <size_t N>
bool verifySignedDocument(const char (&domain)[N], const std::string& document,
                          const std::vector<uint8_t>& signature,
                          const std::vector<uint8_t>& publicKeyDer) {
    static_assert(N > 1 && N <= 64);
    if (domain[N - 1] != '\0' || publicKeyDer.empty() || publicKeyDer.size() > 16384)
        return false;
    const unsigned char* cursor = publicKeyDer.data();
    std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        d2i_PUBKEY(nullptr, &cursor, static_cast<long>(publicKeyDer.size())), EVP_PKEY_free);
    if (!key || cursor != publicKeyDer.data() + publicKeyDer.size() ||
        EVP_PKEY_id(key.get()) != EVP_PKEY_RSA || EVP_PKEY_bits(key.get()) < 2048 ||
        signature.size() != static_cast<size_t>(EVP_PKEY_size(key.get()))) return false;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context(
        EVP_MD_CTX_new(), EVP_MD_CTX_free);
    return context &&
           EVP_DigestVerifyInit(context.get(), nullptr, EVP_sha256(), nullptr, key.get()) == 1 &&
           EVP_DigestVerifyUpdate(context.get(), domain, N) == 1 &&
           EVP_DigestVerifyUpdate(context.get(), document.data(), document.size()) == 1 &&
           EVP_DigestVerifyFinal(context.get(), signature.data(), signature.size()) == 1;
}
}  // namespace archboot
