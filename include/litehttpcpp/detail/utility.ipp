#ifndef LITEHTTPCPP_DETAIL_UTILITY_IPP
#define LITEHTTPCPP_DETAIL_UTILITY_IPP

#include <litehttpcpp/utility.hpp>
#include <charconv>
#include <ctime>
#include <istream>
#include <mutex>
#include <utility>

namespace litehttp {
  namespace detail {
    inline std::size_t header_field_colon(std::string_view line) noexcept {
      const auto colon = line.find(':');
      if(colon == 0 || colon == std::string_view::npos)
        return std::string_view::npos;
      const auto name = line.substr(0, colon);
      if(!std::ranges::all_of(name, is_http_token_char))
        return std::string_view::npos;
      for(const char raw : line.substr(colon + 1)) {
        const auto c = static_cast<unsigned char>(raw);
        if((c < 32 && c != '\t') || c == 127)
          return std::string_view::npos;
      }
      return colon;
    }

    inline RequestMessage::ParseResult parse_header_fields(std::istream &stream, CaseInsensitiveMultimap &header,
                                                          std::size_t max_count, bool require_crlf) {
      using Result = RequestMessage::ParseResult;
      header.clear();
      std::string line;
      while(std::getline(stream, line)) {
        if(line.ends_with('\r'))
          line.pop_back();
        else if(require_crlf)
          return Result::malformed;
        if(require_crlf && stream.eof())
          return Result::malformed;
        if(line.empty())
          return Result::success;
        if(header.size() == max_count)
          return Result::too_many_headers;
        const auto colon = header_field_colon(line);
        if(colon == std::string_view::npos)
          return Result::malformed;
        const std::string_view field(line);
        header.emplace(field.substr(0, colon), trim_http_whitespace(field.substr(colon + 1)));
      }
      return !require_crlf && !stream.bad() ? Result::success : Result::malformed;
    }

    inline bool parse_header_fields(std::istream &stream, CaseInsensitiveMultimap &header) {
      return parse_header_fields(stream, header, header.max_size(), false) == RequestMessage::ParseResult::success;
    }

    inline void skip_http_whitespace(std::string_view &value) noexcept {
      value.remove_prefix(std::min(value.find_first_not_of(" \t"), value.size()));
    }

    inline std::string_view take_http_token(std::string_view &value) noexcept {
      const auto end = std::ranges::find_if_not(value, is_http_token_char);
      const auto token = value.substr(0, static_cast<std::size_t>(end - value.begin()));
      value.remove_prefix(token.size());
      return token;
    }

    inline bool take_http_parameter_value(std::string_view &value) noexcept {
      skip_http_whitespace(value);
      if(!value.starts_with('"'))
        return !take_http_token(value).empty();

      value.remove_prefix(1);
      bool escaped = false;
      while(!value.empty()) {
        const auto c = static_cast<unsigned char>(value.front());
        value.remove_prefix(1);
        if((c < 32 && c != '\t') || c == 127)
          return false;
        if(!escaped && c == '"')
          return true;
        escaped = !escaped && c == '\\';
      }
      return false;
    }
  }

  LITEHTTPCPP_IMPL std::string Percent::encode(const std::string_view value) noexcept {
    constexpr std::string_view hex_chars = "0123456789ABCDEF";

    std::string result;
    result.reserve(value.size()); // Minimum size of result

    for(const char chr : value) {
      if(!((chr >= '0' && chr <= '9') || (chr >= 'A' && chr <= 'Z') || (chr >= 'a' && chr <= 'z') || chr == '-' || chr == '.' || chr == '_' || chr == '~')) {
        const auto byte = static_cast<unsigned char>(chr);
        result.push_back('%');
        result.push_back(hex_chars[byte >> 4]);
        result.push_back(hex_chars[byte & 15]);
      }
      else
        result.push_back(chr);
    }

    return result;
  }

  LITEHTTPCPP_IMPL std::string Percent::decode(std::string_view value) noexcept {
    std::string result;
    result.reserve(value.size() / 3 + (value.size() % 3)); // Minimum size of result

    for(std::size_t i = 0; i < value.size(); ++i) {
      const char chr = value[i];
      if(chr == '%' && value.size() - i >= 3) {
        const char *const digits = value.data() + i + 1;
        unsigned char decoded = 0;
        const auto parsed = std::from_chars(digits, digits + 2, decoded, 16);
        if(parsed.ec == std::errc{} && parsed.ptr == digits + 2) {
          result.push_back(static_cast<char>(decoded));
          i += 2;
          continue;
        }
      }
      result.push_back(chr == '+' ? ' ' : chr);
    }

    return result;
  }

  LITEHTTPCPP_IMPL std::string QueryString::create(const CaseInsensitiveMultimap &fields) noexcept {
    std::string result;

    for(const auto &field : fields) {
      if(!result.empty())
        result += '&';
      result += field.first;
      result += '=';
      result += Percent::encode(field.second);
    }

    return result;
  }

  LITEHTTPCPP_IMPL CaseInsensitiveMultimap QueryString::parse(std::string_view query_string) noexcept {
    CaseInsensitiveMultimap result;

    while(!query_string.empty()) {
      const auto separator = query_string.find('&');
      const auto field = query_string.substr(0, separator);
      const auto equals = field.find('=');
      const auto name = field.substr(0, equals);
      if(!name.empty()) {
        const auto value = equals == std::string_view::npos ? std::string_view{} : field.substr(equals + 1);
        result.emplace(name, Percent::decode(value));
      }
      if(separator == std::string_view::npos)
        break;
      query_string.remove_prefix(separator + 1);
    }

    return result;
  }

  LITEHTTPCPP_IMPL bool HttpHeader::parse_content_length(const CaseInsensitiveMultimap &header, std::size_t &length) {
    bool first = true;
    const auto range = header.equal_range("Content-Length");
    for(auto it = range.first; it != range.second; ++it) {
      std::string_view remaining(it->second);
      while(true) {
        const auto comma = remaining.find(',');
        const auto value = detail::trim_http_whitespace(remaining.substr(0, comma));
        if(value.empty())
          return false;

        std::size_t parsed = 0;
        const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
        if(result.ec != std::errc{} || result.ptr != value.data() + value.size() || (!first && parsed != length))
          return false;
        length = parsed;
        first = false;
        if(comma == std::string_view::npos)
          break;
        remaining.remove_prefix(comma + 1);
      }
    }
    return !first;
  }

  LITEHTTPCPP_IMPL HttpHeader::TransferEncoding HttpHeader::parse_transfer_encoding(const CaseInsensitiveMultimap &header) {
    bool chunked = false, unsupported = false;
    const auto [first, last] = header.equal_range(std::string_view("Transfer-Encoding"));
    for(auto field = first; field != last; ++field) {
      std::string_view value(field->second);
      do {
        detail::skip_http_whitespace(value);
        const auto coding = detail::take_http_token(value);
        if(coding.empty())
          return TransferEncoding::Invalid;
        const bool is_chunked = detail::case_insensitive_equal(coding, "chunked");
        detail::skip_http_whitespace(value);
        if(is_chunked) {
          if(chunked || value.starts_with(';'))
            return TransferEncoding::Invalid;
          chunked = true;
        }
        else {
          unsupported = true;
          while(value.starts_with(';')) {
            value.remove_prefix(1);
            detail::skip_http_whitespace(value);
            if(detail::take_http_token(value).empty())
              return TransferEncoding::Invalid;
            detail::skip_http_whitespace(value);
            if(!value.starts_with('='))
              return TransferEncoding::Invalid;
            value.remove_prefix(1);
            if(!detail::take_http_parameter_value(value))
              return TransferEncoding::Invalid;
            detail::skip_http_whitespace(value);
          }
        }
        if(value.empty())
          break;
        if(!value.starts_with(','))
          return TransferEncoding::Invalid;
        value.remove_prefix(1);
      } while(true);
    }
    if(unsupported)
      return TransferEncoding::Unsupported;
    return chunked ? TransferEncoding::Chunked : TransferEncoding::None;
  }

  LITEHTTPCPP_IMPL std::optional<std::size_t> HttpHeader::parse_chunk_size(std::string_view line) noexcept {
    if(!line.ends_with('\r'))
      return std::nullopt;
    line.remove_suffix(1);
    if(line.empty())
      return std::nullopt;
    std::size_t parsed = 0;
    const auto end = line.data() + line.size();
    const auto result = std::from_chars(line.data(), end, parsed, 16);
    if(result.ec != std::errc{})
      return std::nullopt;

    auto extensions = line.substr(static_cast<std::size_t>(result.ptr - line.data()));
    while(!extensions.empty()) {
      detail::skip_http_whitespace(extensions);
      if(!extensions.starts_with(';'))
        return std::nullopt;
      extensions.remove_prefix(1);
      detail::skip_http_whitespace(extensions);
      if(detail::take_http_token(extensions).empty())
        return std::nullopt;

      auto parameter = extensions;
      detail::skip_http_whitespace(parameter);
      if(parameter.starts_with('=')) {
        parameter.remove_prefix(1);
        if(!detail::take_http_parameter_value(parameter))
          return std::nullopt;
        extensions = parameter;
      }
    }
    return parsed;
  }

  LITEHTTPCPP_IMPL bool HttpHeader::valid_trailer_field(std::string_view line) noexcept {
    return detail::header_field_colon(line) != std::string_view::npos;
  }

  LITEHTTPCPP_IMPL CaseInsensitiveMultimap HttpHeader::parse(std::istream &stream) noexcept {
    CaseInsensitiveMultimap result;
    detail::parse_header_fields(stream, result);
    return result;
  }

  LITEHTTPCPP_IMPL CaseInsensitiveMultimap HttpHeader::FieldValue::SemicolonSeparatedAttributes::parse(std::string_view value) {
    CaseInsensitiveMultimap result;

    std::size_t name_start_pos = std::string_view::npos;
    std::size_t name_end_pos = std::string_view::npos;
    std::size_t value_start_pos = std::string_view::npos;
    for(std::size_t c = 0; c < value.size(); ++c) {
      if(name_start_pos == std::string_view::npos) {
        if(value[c] != ' ' && value[c] != ';')
          name_start_pos = c;
      }
      else {
        if(name_end_pos == std::string_view::npos) {
          if(value[c] == ';') {
            result.emplace(value.substr(name_start_pos, c - name_start_pos), std::string());
            name_start_pos = std::string_view::npos;
          }
          else if(value[c] == '=')
            name_end_pos = c;
        }
        else {
          if(value_start_pos == std::string_view::npos) {
            if(value[c] == '"' && c + 1 < value.size())
              value_start_pos = c + 1;
            else
              value_start_pos = c;
          }
          else if(value[c] == '"' || value[c] == ';') {
            result.emplace(value.substr(name_start_pos, name_end_pos - name_start_pos), Percent::decode(value.substr(value_start_pos, c - value_start_pos)));
            name_start_pos = std::string_view::npos;
            name_end_pos = std::string_view::npos;
            value_start_pos = std::string_view::npos;
          }
        }
      }
    }
    if(name_start_pos != std::string_view::npos) {
      if(name_end_pos == std::string_view::npos)
        result.emplace(value.substr(name_start_pos), std::string());
      else if(value_start_pos != std::string_view::npos) {
        if(value.back() == '"')
          result.emplace(value.substr(name_start_pos, name_end_pos - name_start_pos), Percent::decode(value.substr(value_start_pos, value.size() - 1)));
        else
          result.emplace(value.substr(name_start_pos, name_end_pos - name_start_pos), Percent::decode(value.substr(value_start_pos)));
      }
    }

    return result;
  }

  LITEHTTPCPP_IMPL bool RequestMessage::parse(std::istream &stream, std::string &method, std::string &path, std::string &query_string, std::string &version, CaseInsensitiveMultimap &header) noexcept {
    return parse_with_header_limit(stream, method, path, query_string, version, header, header.max_size()) == ParseResult::success;
  }

  LITEHTTPCPP_IMPL RequestMessage::ParseResult RequestMessage::parse_with_header_limit(std::istream &stream, std::string &method, std::string &path, std::string &query_string,
                                                                                    std::string &version, CaseInsensitiveMultimap &header, std::size_t max_header_count) noexcept {
    std::string line;
    if(!std::getline(stream, line) || stream.eof() || !line.ends_with('\r'))
      return ParseResult::malformed;
    line.pop_back();
    const std::string_view request_line(line);
    const auto method_end = request_line.find(' ');
    if(method_end == 0 || method_end == std::string_view::npos)
      return ParseResult::malformed;
    const auto method_token = request_line.substr(0, method_end);
    if(!std::ranges::all_of(method_token, detail::is_http_token_char))
      return ParseResult::malformed;
    const auto target_end = request_line.find(' ', method_end + 1);
    if(target_end == method_end + 1 || target_end == std::string_view::npos)
      return ParseResult::malformed;
    const auto target = request_line.substr(method_end + 1, target_end - method_end - 1);
    if(std::ranges::any_of(target, [](unsigned char c) { return c <= 32 || c == 127; }))
      return ParseResult::malformed;

    const auto protocol = request_line.substr(target_end + 1);
    if(protocol.size() != 8 || !protocol.starts_with("HTTP/") || protocol[6] != '.' ||
       protocol[5] < '0' || protocol[5] > '9' || protocol[7] < '0' || protocol[7] > '9')
      return ParseResult::malformed;

    const auto query_start = target.find('?');
    method = method_token;
    path = target.substr(0, query_start);
    query_string = query_start == std::string_view::npos ? std::string_view{} : target.substr(query_start + 1);
    version = protocol.substr(5);
    return detail::parse_header_fields(stream, header, max_header_count, true);
  }

  LITEHTTPCPP_IMPL bool ResponseMessage::parse(std::istream &stream, std::string &version, std::string &status_code, CaseInsensitiveMultimap &header) noexcept {
    std::string line;
    if(!std::getline(stream, line))
      return false;

    std::string_view status_line(line);
    const auto version_end = status_line.find(' ');
    if(version_end == std::string_view::npos || status_line.size() <= 5)
      return false;
    version = status_line.substr(5, version_end - 5);
    if(version_end + 1 == status_line.size())
      return false;
    if(status_line.ends_with('\r'))
      status_line.remove_suffix(1);
    status_code = status_line.substr(version_end + 1);
    return detail::parse_header_fields(stream, header);
  }

  LITEHTTPCPP_IMPL std::string Date::to_string(const std::chrono::system_clock::time_point time_point) noexcept {
    static std::string result_cache;
    static std::time_t last_time;
    const auto time = std::chrono::system_clock::to_time_t(time_point);

    static std::mutex mutex;
    std::lock_guard lock(mutex);

    if(time == last_time && !result_cache.empty())
      return result_cache;

    std::string result;
    result.reserve(29);

    tm tm;
#if defined(_MSC_VER) || defined(__MINGW32__)
    if(gmtime_s(&tm, &time) != 0)
      return {};
    auto gmtime = &tm;
#else
    auto gmtime = gmtime_r(&time, &tm);
    if(!gmtime)
      return {};
#endif

    switch(gmtime->tm_wday) {
    case 0: result += "Sun, "; break;
    case 1: result += "Mon, "; break;
    case 2: result += "Tue, "; break;
    case 3: result += "Wed, "; break;
    case 4: result += "Thu, "; break;
    case 5: result += "Fri, "; break;
    case 6: result += "Sat, "; break;
    }

    result += gmtime->tm_mday < 10 ? '0' : static_cast<char>(gmtime->tm_mday / 10 + 48);
    result += static_cast<char>(gmtime->tm_mday % 10 + 48);

    switch(gmtime->tm_mon) {
    case 0: result += " Jan "; break;
    case 1: result += " Feb "; break;
    case 2: result += " Mar "; break;
    case 3: result += " Apr "; break;
    case 4: result += " May "; break;
    case 5: result += " Jun "; break;
    case 6: result += " Jul "; break;
    case 7: result += " Aug "; break;
    case 8: result += " Sep "; break;
    case 9: result += " Oct "; break;
    case 10: result += " Nov "; break;
    case 11: result += " Dec "; break;
    }

    auto year = gmtime->tm_year + 1900;
    result += static_cast<char>(year / 1000 + 48);
    result += static_cast<char>((year / 100) % 10 + 48);
    result += static_cast<char>((year / 10) % 10 + 48);
    result += static_cast<char>(year % 10 + 48);
    result += ' ';

    result += gmtime->tm_hour < 10 ? '0' : static_cast<char>(gmtime->tm_hour / 10 + 48);
    result += static_cast<char>(gmtime->tm_hour % 10 + 48);
    result += ':';

    result += gmtime->tm_min < 10 ? '0' : static_cast<char>(gmtime->tm_min / 10 + 48);
    result += static_cast<char>(gmtime->tm_min % 10 + 48);
    result += ':';

    result += gmtime->tm_sec < 10 ? '0' : static_cast<char>(gmtime->tm_sec / 10 + 48);
    result += static_cast<char>(gmtime->tm_sec % 10 + 48);

    result += " GMT";

    result_cache = result;
    last_time = time;
    return result;
  }

} // namespace litehttp

#endif
