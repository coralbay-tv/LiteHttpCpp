#ifndef LITEHTTPCPP_DETAIL_CRYPTO_IPP
#define LITEHTTPCPP_DETAIL_CRYPTO_IPP

#include <litehttpcpp/crypto.hpp>
#include <iomanip>
#include <istream>
#include <memory>
#include <sstream>
#include <utility>

#include <openssl/buffer.h>
#include <openssl/md5.h>
#include <openssl/sha.h>

namespace litehttp {
  LITEHTTPCPP_IMPL std::string Crypto::Base64::encode(std::string_view input) noexcept {
    if(input.empty() || !std::in_range<int>(input.size()))
      return {};
    std::string base64;

    BIO *bio, *b64;
    auto bptr = BUF_MEM_new();

    b64 = BIO_new(BIO_f_base64());
    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    bio = BIO_new(BIO_s_mem());
    BIO_push(b64, bio);
    BIO_set_mem_buf(b64, bptr, BIO_CLOSE);

    // Write directly to base64-buffer to avoid copy
    auto base64_length = static_cast<std::size_t>(round(4 * ceil(static_cast<double>(input.size()) / 3.0)));
    base64.resize(base64_length);
    bptr->length = 0;
    bptr->max = base64_length + 1;
    bptr->data = base64.data();

    if(BIO_write(b64, input.data(), static_cast<int>(input.size())) <= 0 || BIO_flush(b64) <= 0)
      base64.clear();

    // The string owns the output buffer.
    bptr->length = 0;
    bptr->max = 0;
    bptr->data = nullptr;

    BIO_free_all(b64);

    return base64;
  }

  LITEHTTPCPP_IMPL std::string Crypto::Base64::decode(std::string_view base64) noexcept {
    if(base64.empty() || !std::in_range<int>(base64.size()))
      return {};
    const auto size = base64.size();
    std::string ascii((size / 4) * 3 + ((size % 4) * 3) / 4, '\0');

    BIO *b64, *bio;

    b64 = BIO_new(BIO_f_base64());
    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
// TODO: Remove in 2022 or later
#if (defined(OPENSSL_VERSION_NUMBER) && OPENSSL_VERSION_NUMBER < 0x1000214fL) || (defined(LIBRESSL_VERSION_NUMBER) && LIBRESSL_VERSION_NUMBER < 0x2080000fL)
    bio = BIO_new_mem_buf(const_cast<char *>(base64.data()), static_cast<int>(size));
#else
    bio = BIO_new_mem_buf(base64.data(), static_cast<int>(size));
#endif
    bio = BIO_push(b64, bio);

    auto decoded_length = BIO_read(bio, ascii.data(), static_cast<int>(ascii.size()));
    if(decoded_length > 0)
      ascii.resize(static_cast<std::size_t>(decoded_length));
    else
      ascii.clear();

    BIO_free_all(b64);

    return ascii;
  }

  LITEHTTPCPP_IMPL std::string Crypto::to_hex_string(std::string_view input) noexcept {
    std::stringstream hex_stream;
    hex_stream << std::hex << std::internal << std::setfill('0');
    for(auto &byte : input)
      hex_stream << std::setw(2) << static_cast<int>(static_cast<unsigned char>(byte));
    return hex_stream.str();
  }

  LITEHTTPCPP_IMPL std::string Crypto::message_digest(std::string_view str, const EVP_MD *evp_md, std::size_t digest_length) noexcept {
    std::string md(digest_length, '\0');

    auto ctx = EVP_MD_CTX_create();
    EVP_MD_CTX_init(ctx);
    EVP_DigestInit_ex(ctx, evp_md, nullptr);
    if(!str.empty())
      EVP_DigestUpdate(ctx, str.data(), str.size());
    EVP_DigestFinal_ex(ctx, reinterpret_cast<unsigned char *>(&md[0]), nullptr);
    EVP_MD_CTX_destroy(ctx);

    return md;
  }

  LITEHTTPCPP_IMPL std::string Crypto::stream_digest(std::istream &stream, const EVP_MD *evp_md, std::size_t digest_length) noexcept {
    std::string md(digest_length, '\0');
    std::unique_ptr<char[]> buffer(new char[buffer_size]);
    std::streamsize read_length;

    auto ctx = EVP_MD_CTX_create();
    EVP_MD_CTX_init(ctx);
    EVP_DigestInit_ex(ctx, evp_md, nullptr);
    while((read_length = stream.read(buffer.get(), buffer_size).gcount()) > 0)
      EVP_DigestUpdate(ctx, buffer.get(), static_cast<std::size_t>(read_length));
    EVP_DigestFinal_ex(ctx, reinterpret_cast<unsigned char *>(&md[0]), nullptr);
    EVP_MD_CTX_destroy(ctx);

    return md;
  }

  LITEHTTPCPP_IMPL std::string Crypto::md5(std::string_view input, std::size_t iterations) noexcept {
    auto evp_md = EVP_md5();
    auto hash = message_digest(input, evp_md, MD5_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, MD5_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::md5(std::istream &stream, std::size_t iterations) noexcept {
    auto evp_md = EVP_md5();
    auto hash = stream_digest(stream, evp_md, MD5_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, MD5_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::sha1(std::string_view input, std::size_t iterations) noexcept {
    auto evp_md = EVP_sha1();
    auto hash = message_digest(input, evp_md, SHA_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, SHA_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::sha1(std::istream &stream, std::size_t iterations) noexcept {
    auto evp_md = EVP_sha1();
    auto hash = stream_digest(stream, evp_md, SHA_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, SHA_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::sha256(std::string_view input, std::size_t iterations) noexcept {
    auto evp_md = EVP_sha256();
    auto hash = message_digest(input, evp_md, SHA256_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, SHA256_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::sha256(std::istream &stream, std::size_t iterations) noexcept {
    auto evp_md = EVP_sha256();
    auto hash = stream_digest(stream, evp_md, SHA256_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, SHA256_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::sha512(std::string_view input, std::size_t iterations) noexcept {
    auto evp_md = EVP_sha512();
    auto hash = message_digest(input, evp_md, SHA512_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, SHA512_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::sha512(std::istream &stream, std::size_t iterations) noexcept {
    auto evp_md = EVP_sha512();
    auto hash = stream_digest(stream, evp_md, SHA512_DIGEST_LENGTH);
    for(std::size_t i = 1; i < iterations; ++i)
      hash = message_digest(hash, evp_md, SHA512_DIGEST_LENGTH);
    return hash;
  }

  LITEHTTPCPP_IMPL std::string Crypto::pbkdf2(std::string_view password, std::string_view salt, int iterations, int key_size) noexcept {
    if(!std::in_range<int>(password.size()) || !std::in_range<int>(salt.size()))
      return {};
    std::string key(static_cast<std::size_t>(key_size), '\0');
    PKCS5_PBKDF2_HMAC_SHA1(password.data(), static_cast<int>(password.size()),
                           reinterpret_cast<const unsigned char *>(salt.data()), static_cast<int>(salt.size()), iterations,
                           key_size, reinterpret_cast<unsigned char *>(key.data()));
    return key;
  }

} // namespace litehttp

#endif
