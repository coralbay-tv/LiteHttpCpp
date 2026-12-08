#include <gtest/gtest.h>
#include <litehttpcpp/router.hpp>
#include <litehttpcpp/utility.hpp>
#ifdef HAVE_OPENSSL
#include <litehttpcpp/crypto.hpp>
#endif

using Decoder = std::string (*)(const std::string &) noexcept;
Decoder peer_decoder();
using StatusLookup = std::string_view (*)(litehttp::StatusCode) noexcept;
StatusLookup peer_status_lookup();
using AllowFormatter = std::string (*)(std::uint8_t);
AllowFormatter peer_allow_formatter();
bool peer_route_pattern_valid(std::string_view pattern);

TEST(LibraryModeTest, CrossTranslationUnitSymbols) {
  ASSERT_EQ(peer_decoder(), &litehttp::Percent::decode);
  EXPECT_EQ(peer_decoder()("hello%20world"), "hello world");
  ASSERT_EQ(peer_status_lookup(), static_cast<StatusLookup>(&litehttp::status_code));
  EXPECT_EQ(peer_status_lookup()(litehttp::StatusCode::success_ok), "200 OK");
  ASSERT_EQ(peer_allow_formatter(), &litehttp::allow_header_value);
  EXPECT_EQ(peer_allow_formatter()(3), "GET, POST");
  EXPECT_TRUE(peer_route_pattern_valid("/peer/:id/"));
  EXPECT_FALSE(peer_route_pattern_valid("/peer//:id"));
  EXPECT_EQ(litehttp::Date::to_string(std::chrono::system_clock::time_point{}), "Thu, 01 Jan 1970 00:00:00 GMT");
#ifdef HAVE_OPENSSL
  EXPECT_EQ(litehttp::Crypto::Base64::encode("hello"), "aGVsbG8=");
#endif
}
