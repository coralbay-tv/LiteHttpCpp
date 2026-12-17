#ifndef LITEHTTPCPP_UTILITY_HPP
#define LITEHTTPCPP_UTILITY_HPP

#include "config.hpp"
#include "status_code.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#ifndef LITEHTTPCPP_DEPRECATED
#if defined(__GNUC__) || defined(__clang__)
#define LITEHTTPCPP_DEPRECATED __attribute__((deprecated))
#elif defined(_MSC_VER)
#define LITEHTTPCPP_DEPRECATED __declspec(deprecated)
#else
#define LITEHTTPCPP_DEPRECATED
#endif
#endif

namespace litehttp {
  using string_view = std::string_view;

  namespace detail {
    inline bool is_http_token_char(char c) noexcept {
      return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
             std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
    }

    inline std::string_view trim_http_whitespace(std::string_view value) noexcept {
      const auto first = value.find_first_not_of(" \t");
      if(first == std::string_view::npos)
        return {};
      return value.substr(first, value.find_last_not_of(" \t") - first + 1);
    }

    // Compare views directly so internal literal comparisons need no temporary strings.
    inline bool case_insensitive_equal(std::string_view str1, std::string_view str2) noexcept {
      return str1.size() == str2.size() &&
             std::equal(str1.begin(), str1.end(), str2.begin(), [](char a, char b) {
               return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
             });
    }
  } // namespace detail

  inline bool case_insensitive_equal(const std::string &str1, const std::string &str2) noexcept {
    return detail::case_insensitive_equal(str1, str2);
  }
  class CaseInsensitiveEqual {
  public:
    using is_transparent = void;

    bool operator()(std::string_view str1, std::string_view str2) const noexcept {
      return detail::case_insensitive_equal(str1, str2);
    }
  };
  // Uses the hash_combine formula documented in Boost 1.36:
  // https://www.boost.org/doc/libs/1_36_0/doc/html/hash/reference.html
  // Simple-Web-Server cites Karl von Moor's explanation at https://stackoverflow.com/a/2595226.
  class CaseInsensitiveHash {
  public:
    using is_transparent = void;

    std::size_t operator()(std::string_view str) const noexcept {
      std::size_t h = 0;
      std::hash<int> hash;
      for(auto c : str)
        h ^= hash(std::tolower(static_cast<unsigned char>(c))) + 0x9e3779b9 + (h << 6) + (h >> 2);
      return h;
    }
  };

  using CaseInsensitiveMultimap = std::unordered_multimap<std::string, std::string, CaseInsensitiveHash, CaseInsensitiveEqual>;

  namespace detail {
    inline bool has_connection_option(const CaseInsensitiveMultimap &header, std::string_view option) {
      const auto [first, last] = header.equal_range("Connection");
      for(auto field = first; field != last; ++field) {
        std::string_view remaining(field->second);
        while(!remaining.empty()) {
          const auto comma = remaining.find(',');
          if(case_insensitive_equal(trim_http_whitespace(remaining.substr(0, comma)), option))
            return true;
          if(comma == std::string_view::npos)
            break;
          remaining.remove_prefix(comma + 1);
        }
      }
      return false;
    }
  }

  /// Percent encoding and decoding
  class Percent {
  public:
    /// Returns percent-encoded string
    static LITEHTTPCPP_API std::string encode(std::string_view value) noexcept;

    /// Decodes valid percent escapes and converts '+' to space. An invalid escape leaves its '%' literal.
    static LITEHTTPCPP_API std::string decode(std::string_view value) noexcept;
  };

  /// Query string creation and parsing
  class QueryString {
  public:
    /// Returns query string created from given field names and values
    static LITEHTTPCPP_API std::string create(const CaseInsensitiveMultimap &fields) noexcept;

    /// Returns query keys with percent-decoded values.
    static LITEHTTPCPP_API CaseInsensitiveMultimap parse(std::string_view query_string) noexcept;
  };

  class HttpHeader {
  public:
    enum class TransferEncoding { None, Chunked, Unsupported, Invalid };

    static LITEHTTPCPP_API TransferEncoding parse_transfer_encoding(const CaseInsensitiveMultimap &header);

    // Parse a chunk-size line after the caller removes its final LF.
    static LITEHTTPCPP_API std::optional<std::size_t> parse_chunk_size(std::string_view line) noexcept;

    // Repeated fields and comma-separated lists are accepted only when every
    // value is a complete decimal number and all values describe the same size.
    static LITEHTTPCPP_API bool parse_content_length(const CaseInsensitiveMultimap &header, std::size_t &length);

    // Validate a trailer field without merging it into the message headers.
    static LITEHTTPCPP_API bool valid_trailer_field(std::string_view line) noexcept;

    /// Parse header fields from stream
    static LITEHTTPCPP_API CaseInsensitiveMultimap parse(std::istream &stream) noexcept;

    class FieldValue {
    public:
      class SemicolonSeparatedAttributes {
      public:
        /// Parse Set-Cookie or Content-Disposition from given header field value.
        /// Attribute values are percent-decoded.
        static LITEHTTPCPP_API CaseInsensitiveMultimap parse(std::string_view value);
      };
    };
  };

  class RequestMessage {
  public:
    enum class ParseResult { success, malformed, too_many_headers };

    static LITEHTTPCPP_API ParseResult parse_with_header_limit(std::istream &stream, std::string &method, std::string &path, std::string &query_string,
                                                              std::string &version, CaseInsensitiveMultimap &header, std::size_t max_header_count) noexcept;

    /** Parse request line and header fields from a request stream.
     *
     * @param[in]  stream       Stream to parse.
     * @param[out] method       HTTP method.
     * @param[out] path         Path from request URI.
     * @param[out] query_string Query string from request URI.
     * @param[out] version      HTTP version.
     * @param[out] header       Header fields.
     *
     * @return True if stream is parsed successfully, false if not.
     */
    static LITEHTTPCPP_API bool parse(std::istream &stream, std::string &method, std::string &path, std::string &query_string, std::string &version, CaseInsensitiveMultimap &header) noexcept;
  };

  class ResponseMessage {
  public:
    /** Parse status line and header fields from a response stream.
     *
     * @param[in]  stream      Stream to parse.
     * @param[out] version     HTTP version.
     * @param[out] status_code HTTP status code.
     * @param[out] header      Header fields.
     *
     * @return True if stream is parsed successfully, false if not.
     */
    static LITEHTTPCPP_API bool parse(std::istream &stream, std::string &version, std::string &status_code, CaseInsensitiveMultimap &header) noexcept;
  };

  /// Date class working with formats specified in RFC 7231 Date/Time Formats
  class Date {
  public:
    /// Returns the given std::chrono::system_clock::time_point as a string with the following format: Wed, 31 Jul 2019 11:34:23 GMT.
    static LITEHTTPCPP_API std::string to_string(const std::chrono::system_clock::time_point time_point) noexcept;
  };
} // namespace litehttp

#ifdef __SSE2__
#include <emmintrin.h>
namespace litehttp {
  inline void spin_loop_pause() noexcept { _mm_pause(); }
} // namespace litehttp
// TODO: need verification that the following checks are correct:
#elif defined(_MSC_VER) && _MSC_VER >= 1800 && (defined(_M_X64) || defined(_M_IX86))
#include <intrin.h>
namespace litehttp {
  inline void spin_loop_pause() noexcept { _mm_pause(); }
} // namespace litehttp
#else
namespace litehttp {
  inline void spin_loop_pause() noexcept {}
} // namespace litehttp
#endif

namespace litehttp {
  /// Makes it possible to for instance cancel Asio handlers without stopping asio::io_service.
  class ScopeRunner {
    /// Scope count that is set to -1 if scopes are to be canceled.
    std::atomic<long> count;

  public:
    class SharedLock {
      friend class ScopeRunner;
      std::atomic<long> *count = nullptr;
      SharedLock() noexcept = default;
      explicit SharedLock(std::atomic<long> &count) noexcept : count(&count) {}

    public:
      // Scope-bound guards cannot be copied or transferred. Direct prvalue
      // returns use guaranteed copy elision, so acquisition needs no allocation.
      SharedLock(const SharedLock &) = delete;
      SharedLock &operator=(const SharedLock &) = delete;
      SharedLock(SharedLock &&) = delete;
      SharedLock &operator=(SharedLock &&) = delete;

      explicit operator bool() const noexcept {
        return count != nullptr;
      }

      ~SharedLock() noexcept {
        if(count)
          count->fetch_sub(1);
      }
    };

    ScopeRunner() noexcept : count(0) {}

    /// Returns an empty guard if scope should be exited, or an acquired guard otherwise.
    /// The shared lock ensures that a potential destructor call is delayed until all locks are released.
    SharedLock continue_lock() noexcept {
      long expected = count.load(std::memory_order_relaxed);
      while(expected >= 0 && !count.compare_exchange_weak(expected, expected + 1,
                                                          std::memory_order_acquire,
                                                          std::memory_order_relaxed))
        spin_loop_pause();

      if(expected < 0)
        return SharedLock{};
      return SharedLock(count);
    }

    /// Blocks until all shared locks are released, then prevents future shared locks.
    void stop() noexcept {
      long expected = 0;
      while(!count.compare_exchange_weak(expected, -1,
                                         std::memory_order_acquire,
                                         std::memory_order_relaxed)) {
        if(expected < 0)
          return;
        while((expected = count.load(std::memory_order_relaxed)) > 0)
          spin_loop_pause();
        if(expected < 0)
          return;
        expected = 0;
                                         }
    }
  };
} // namespace litehttp

#ifndef LITEHTTPCPP_COMPILED
#include "detail/utility.ipp"
#endif

#endif // LITEHTTPCPP_UTILITY_HPP
