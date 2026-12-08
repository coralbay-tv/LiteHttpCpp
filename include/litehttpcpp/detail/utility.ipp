#ifndef LITEHTTPCPP_DETAIL_UTILITY_IPP
#define LITEHTTPCPP_DETAIL_UTILITY_IPP

#include <litehttpcpp/utility.hpp>

namespace litehttp {
  namespace detail {
    inline bool is_http_token_char(char c) noexcept {
      return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
             std::string_view("!#$%&'*+-.^_`|~").find(c) != std::string_view::npos;
    }

    inline std::size_t header_field_colon(std::string_view line) noexcept {
      const auto colon = line.find(':');
      if(colon == 0 || colon == std::string_view::npos)
        return std::string_view::npos;
      const auto name = line.substr(0, colon);
      if(!std::all_of(name.begin(), name.end(), is_http_token_char))
        return std::string_view::npos;
      for(const char raw : line.substr(colon + 1)) {
        const auto c = static_cast<unsigned char>(raw);
        if((c < 32 && c != '\t') || c == 127)
          return std::string_view::npos;
      }
      return colon;
    }

    inline bool parse_header_fields(std::istream &stream, CaseInsensitiveMultimap &header) {
      header.clear();
      std::string line;
      while(std::getline(stream, line)) {
        if(line.ends_with('\r'))
          line.pop_back();
        if(line.empty())
          return true;
        const auto colon = header_field_colon(line);
        if(colon == std::string_view::npos)
          return false;
        const auto value_start = line.find_first_not_of(' ', colon + 1);
        header.emplace(line.substr(0, colon), value_start == std::string::npos ? std::string{} : line.substr(value_start));
      }
      return !stream.bad();
    }

    inline void skip_http_whitespace(std::string_view &value) noexcept {
      value.remove_prefix(std::min(value.find_first_not_of(" \t"), value.size()));
    }

    inline std::string_view take_http_token(std::string_view &value) noexcept {
      const auto end = std::find_if_not(value.begin(), value.end(), is_http_token_char);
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

  LITEHTTPCPP_IMPL std::string Percent::decode(const std::string &value) noexcept {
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

    bool first = true;
    for(auto &field : fields) {
      result += (!first ? "&" : "") + field.first + '=' + Percent::encode(field.second);
      first = false;
    }

    return result;
  }

  LITEHTTPCPP_IMPL CaseInsensitiveMultimap QueryString::parse(const std::string &query_string) noexcept {
    CaseInsensitiveMultimap result;

    if(query_string.empty())
      return result;

    std::size_t name_pos = 0;
    auto name_end_pos = std::string::npos;
    auto value_pos = std::string::npos;
    for(std::size_t c = 0; c < query_string.size(); ++c) {
      if(query_string[c] == '&') {
        if (auto name = query_string.substr(name_pos, (name_end_pos == std::string::npos ? c : name_end_pos) - name_pos); !name.empty()) {
          auto value = value_pos == std::string::npos ? std::string() : query_string.substr(value_pos, c - value_pos);
          result.emplace(std::move(name), Percent::decode(value));
        }
        name_pos = c + 1;
        name_end_pos = std::string::npos;
        value_pos = std::string::npos;
      }
      else if(query_string[c] == '=' && name_end_pos == std::string::npos) {
        name_end_pos = c;
        value_pos = c + 1;
      }
    }
    if(name_pos < query_string.size()) {
      if(auto name = query_string.substr(name_pos, (name_end_pos == std::string::npos ? std::string::npos : name_end_pos - name_pos)); !name.empty()) {
        auto value = value_pos >= query_string.size() ? std::string() : query_string.substr(value_pos);
        result.emplace(std::move(name), Percent::decode(value));
      }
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
    const auto [first, last] = header.equal_range("Transfer-Encoding");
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

  LITEHTTPCPP_IMPL CaseInsensitiveMultimap HttpHeader::FieldValue::SemicolonSeparatedAttributes::parse(const std::string &value) {
    CaseInsensitiveMultimap result;

    std::size_t name_start_pos = std::string::npos;
    std::size_t name_end_pos = std::string::npos;
    std::size_t value_start_pos = std::string::npos;
    for(std::size_t c = 0; c < value.size(); ++c) {
      if(name_start_pos == std::string::npos) {
        if(value[c] != ' ' && value[c] != ';')
          name_start_pos = c;
      }
      else {
        if(name_end_pos == std::string::npos) {
          if(value[c] == ';') {
            result.emplace(value.substr(name_start_pos, c - name_start_pos), std::string());
            name_start_pos = std::string::npos;
          }
          else if(value[c] == '=')
            name_end_pos = c;
        }
        else {
          if(value_start_pos == std::string::npos) {
            if(value[c] == '"' && c + 1 < value.size())
              value_start_pos = c + 1;
            else
              value_start_pos = c;
          }
          else if(value[c] == '"' || value[c] == ';') {
            result.emplace(value.substr(name_start_pos, name_end_pos - name_start_pos), Percent::decode(value.substr(value_start_pos, c - value_start_pos)));
            name_start_pos = std::string::npos;
            name_end_pos = std::string::npos;
            value_start_pos = std::string::npos;
          }
        }
      }
    }
    if(name_start_pos != std::string::npos) {
      if(name_end_pos == std::string::npos)
        result.emplace(value.substr(name_start_pos), std::string());
      else if(value_start_pos != std::string::npos) {
        if(value.back() == '"')
          result.emplace(value.substr(name_start_pos, name_end_pos - name_start_pos), Percent::decode(value.substr(value_start_pos, value.size() - 1)));
        else
          result.emplace(value.substr(name_start_pos, name_end_pos - name_start_pos), Percent::decode(value.substr(value_start_pos)));
      }
    }

    return result;
  }

  LITEHTTPCPP_IMPL bool RequestMessage::parse(std::istream &stream, std::string &method, std::string &path, std::string &query_string, std::string &version, CaseInsensitiveMultimap &header) noexcept {
    std::string line;
    std::size_t method_end;
    if(getline(stream, line) && (method_end = line.find(' ')) != std::string::npos) {
      if(line.ends_with('\r'))
        line.pop_back();
      method = line.substr(0, method_end);

      std::size_t query_start = std::string::npos;
      std::size_t path_and_query_string_end = std::string::npos;
      for(std::size_t i = method_end + 1; i < line.size(); ++i) {
        if(line[i] == '?' && (i + 1) < line.size() && query_start == std::string::npos)
          query_start = i + 1;
        else if(line[i] == ' ') {
          path_and_query_string_end = i;
          break;
        }
      }
      if(path_and_query_string_end != std::string::npos) {
        if(query_start != std::string::npos) {
          path = line.substr(method_end + 1, query_start - method_end - 2);
          query_string = line.substr(query_start, path_and_query_string_end - query_start);
        }
        else
          path = line.substr(method_end + 1, path_and_query_string_end - method_end - 1);

        constexpr std::string_view protocol_prefix = "HTTP/";
        const auto protocol = std::string_view(line).substr(path_and_query_string_end + 1);
        if(!protocol.starts_with(protocol_prefix))
          return false;
        const auto http_version = protocol.substr(protocol_prefix.size());
        if(http_version.size() != 3 || http_version[1] != '.' ||
           http_version[0] < '0' || http_version[0] > '9' ||
           http_version[2] < '0' || http_version[2] > '9')
          return false;
        version = http_version;

        return detail::parse_header_fields(stream, header);
      }
    }
    return false;
  }

  LITEHTTPCPP_IMPL bool ResponseMessage::parse(std::istream &stream, std::string &version, std::string &status_code, CaseInsensitiveMultimap &header) noexcept {
    std::string line;
    std::size_t version_end;
    if(getline(stream, line) && (version_end = line.find(' ')) != std::string::npos) {
      if(5 < line.size())
        version = line.substr(5, version_end - 5);
      else
        return false;
      if((version_end + 1) < line.size())
        status_code = line.substr(version_end + 1, line.size() - (version_end + 1) - (line.back() == '\r' ? 1 : 0));
      else
        return false;

      return detail::parse_header_fields(stream, header);
    }
    return false;
  }

  LITEHTTPCPP_IMPL std::string Date::to_string(const std::chrono::system_clock::time_point time_point) noexcept {
    static std::string result_cache;
    static std::chrono::system_clock::time_point last_time_point;

    static std::mutex mutex;
    std::lock_guard lock(mutex);

    if(std::chrono::duration_cast<std::chrono::seconds>(time_point - last_time_point).count() == 0 && !result_cache.empty())
      return result_cache;

    last_time_point = time_point;

    std::string result;
    result.reserve(29);

    auto time = std::chrono::system_clock::to_time_t(time_point);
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
    return result;
  }

} // namespace litehttp

#endif
