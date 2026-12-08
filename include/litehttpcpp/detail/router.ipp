#ifndef LITEHTTPCPP_DETAIL_ROUTER_IPP
#define LITEHTTPCPP_DETAIL_ROUTER_IPP

#include <litehttpcpp/router.hpp>

namespace litehttp {
  LITEHTTPCPP_IMPL std::string allow_header_value(std::uint8_t mask) {
    std::string result;
    for(std::size_t i = 0; i < method_count; ++i) {
      if(mask & (1u << i)) {
        if(!result.empty())
          result += ", ";
        result += method_name(static_cast<Method>(i));
      }
    }
    return result;
  }

  namespace detail {
    LITEHTTPCPP_IMPL const char *validate_route_pattern(std::string_view &pattern, std::size_t max_depth, std::size_t max_params) noexcept {
      if(pattern.empty() || pattern.front() != '/')
        return "Router: pattern must start with '/'";
      if(pattern.find("//") != std::string_view::npos)
        return "Router: empty segment in pattern";
      if(pattern.size() > 1 && pattern.back() == '/')
        pattern.remove_suffix(1);

      std::size_t depth = 0, params = 0;
      for(std::size_t i = 1; i < pattern.size();) {
        auto end = pattern.find('/', i);
        if(end == std::string_view::npos)
          end = pattern.size();
        if(++depth > max_depth)
          return "Router: pattern has too many segments";
        if(pattern[i] == ':' || pattern[i] == '*') {
          if(end == i + 1)
            return "Router: parameter without a name";
          if(++params > max_params)
            return "Router: too many parameters in pattern";
          if(pattern[i] == '*' && end != pattern.size())
            return "Router: wildcard must be the last segment";
        }
        i = end + 1;
      }
      return nullptr;
    }
  } // namespace detail
} // namespace litehttp

#endif // LITEHTTPCPP_DETAIL_ROUTER_IPP
