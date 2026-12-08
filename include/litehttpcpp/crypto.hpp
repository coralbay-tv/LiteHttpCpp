#ifndef LITEHTTPCPP_CRYPTO_HPP
#define LITEHTTPCPP_CRYPTO_HPP

#include "config.hpp"
#include <cmath>
#include <iomanip>
#include <istream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <openssl/buffer.h>
#include <openssl/evp.h>
#include <openssl/md5.h>
#include <openssl/sha.h>

namespace litehttp {
// TODO 2017: remove workaround for MSVS 2012
#if _MSC_VER == 1700                       // MSVS 2012 has no definition for round()
  inline double round(double x) noexcept { // Custom definition of round() for positive numbers
    return floor(x + 0.5);
  }
#endif

  class Crypto {
    static constexpr std::size_t buffer_size = 131072;

  public:
    class Base64 {
    public:
      /// Returns Base64 encoded string from input string.
      static LITEHTTPCPP_API std::string encode(const std::string &input) noexcept;

      /// Returns Base64 decoded string from base64 input.
      static LITEHTTPCPP_API std::string decode(const std::string &base64) noexcept;
    };

    /// Returns hex string from bytes in input string.
    static LITEHTTPCPP_API std::string to_hex_string(const std::string &input) noexcept;

    /// Return hash value using specific EVP_MD from input string.
    static LITEHTTPCPP_API std::string message_digest(const std::string &str, const EVP_MD *evp_md, std::size_t digest_length) noexcept;

    /// Return hash value using specific EVP_MD from input stream.
    static LITEHTTPCPP_API std::string stream_digest(std::istream &stream, const EVP_MD *evp_md, std::size_t digest_length) noexcept;

    /// Returns md5 hash value from input string.
    static LITEHTTPCPP_API std::string md5(const std::string &input, std::size_t iterations = 1) noexcept;

    /// Returns md5 hash value from input stream.
    static LITEHTTPCPP_API std::string md5(std::istream &stream, std::size_t iterations = 1) noexcept;

    /// Returns sha1 hash value from input string.
    static LITEHTTPCPP_API std::string sha1(const std::string &input, std::size_t iterations = 1) noexcept;

    /// Returns sha1 hash value from input stream.
    static LITEHTTPCPP_API std::string sha1(std::istream &stream, std::size_t iterations = 1) noexcept;

    /// Returns sha256 hash value from input string.
    static LITEHTTPCPP_API std::string sha256(const std::string &input, std::size_t iterations = 1) noexcept;

    /// Returns sha256 hash value from input stream.
    static LITEHTTPCPP_API std::string sha256(std::istream &stream, std::size_t iterations = 1) noexcept;

    /// Returns sha512 hash value from input string.
    static LITEHTTPCPP_API std::string sha512(const std::string &input, std::size_t iterations = 1) noexcept;

    /// Returns sha512 hash value from input stream.
    static LITEHTTPCPP_API std::string sha512(std::istream &stream, std::size_t iterations = 1) noexcept;

    /**
     * Returns PBKDF2 derived key from the given password.
     *
     * @param password   The password to derive key from.
     * @param salt       The salt to be used in the algorithm.
     * @param iterations Number of iterations to be used in the algorithm.
     * @param key_size   Number of bytes of the returned key.
     *
     * @return The PBKDF2 derived key.
     */
    static LITEHTTPCPP_API std::string pbkdf2(const std::string &password, const std::string &salt, int iterations, int key_size) noexcept;
  };
} // namespace litehttp
#ifndef LITEHTTPCPP_COMPILED
#include "detail/crypto.ipp"
#endif

#endif /* LITEHTTPCPP_CRYPTO_HPP */
