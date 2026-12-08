#include <litehttpcpp/router.hpp>
#include <litehttpcpp/utility.hpp>
using Decoder = std::string (*)(const std::string &) noexcept;
Decoder peer_decoder() { return &litehttp::Percent::decode; }
using StatusLookup = std::string_view (*)(litehttp::StatusCode) noexcept;
StatusLookup peer_status_lookup() { return &litehttp::status_code; }
using AllowFormatter = std::string (*)(std::uint8_t);
AllowFormatter peer_allow_formatter() { return &litehttp::allow_header_value; }
bool peer_route_pattern_valid(std::string_view pattern) {
  litehttp::Router<std::string> router;
  try {
    router.get(pattern, "peer");
    return router.has_route(litehttp::Method::Get, pattern);
  }
  catch(const std::invalid_argument &) {
    return false;
  }
}
