#include "allocation_counter.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/status_code.hpp>
#include <array>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

using namespace litehttp;
static_assert(std::is_same_v<decltype(status_code(StatusCode::success_ok)), std::string_view>);

// Freeze the existing mappings independently of the production lookup.
constexpr auto mappings = std::to_array<std::pair<StatusCode, std::string_view>>({
    {StatusCode::unknown, ""},
    {StatusCode::information_continue, "100 Continue"},
    {StatusCode::information_switching_protocols, "101 Switching Protocols"},
    {StatusCode::information_processing, "102 Processing"},
    {StatusCode::success_ok, "200 OK"},
    {StatusCode::success_created, "201 Created"},
    {StatusCode::success_accepted, "202 Accepted"},
    {StatusCode::success_non_authoritative_information, "203 Non-Authoritative Information"},
    {StatusCode::success_no_content, "204 No Content"},
    {StatusCode::success_reset_content, "205 Reset Content"},
    {StatusCode::success_partial_content, "206 Partial Content"},
    {StatusCode::success_multi_status, "207 Multi-Status"},
    {StatusCode::success_already_reported, "208 Already Reported"},
    {StatusCode::success_im_used, "226 IM Used"},
    {StatusCode::redirection_multiple_choices, "300 Multiple Choices"},
    {StatusCode::redirection_moved_permanently, "301 Moved Permanently"},
    {StatusCode::redirection_found, "302 Found"},
    {StatusCode::redirection_see_other, "303 See Other"},
    {StatusCode::redirection_not_modified, "304 Not Modified"},
    {StatusCode::redirection_use_proxy, "305 Use Proxy"},
    {StatusCode::redirection_switch_proxy, "306 Switch Proxy"},
    {StatusCode::redirection_temporary_redirect, "307 Temporary Redirect"},
    {StatusCode::redirection_permanent_redirect, "308 Permanent Redirect"},
    {StatusCode::client_error_bad_request, "400 Bad Request"},
    {StatusCode::client_error_unauthorized, "401 Unauthorized"},
    {StatusCode::client_error_payment_required, "402 Payment Required"},
    {StatusCode::client_error_forbidden, "403 Forbidden"},
    {StatusCode::client_error_not_found, "404 Not Found"},
    {StatusCode::client_error_method_not_allowed, "405 Method Not Allowed"},
    {StatusCode::client_error_not_acceptable, "406 Not Acceptable"},
    {StatusCode::client_error_proxy_authentication_required, "407 Proxy Authentication Required"},
    {StatusCode::client_error_request_timeout, "408 Request Timeout"},
    {StatusCode::client_error_conflict, "409 Conflict"},
    {StatusCode::client_error_gone, "410 Gone"},
    {StatusCode::client_error_length_required, "411 Length Required"},
    {StatusCode::client_error_precondition_failed, "412 Precondition Failed"},
    {StatusCode::client_error_payload_too_large, "413 Payload Too Large"},
    {StatusCode::client_error_uri_too_long, "414 URI Too Long"},
    {StatusCode::client_error_unsupported_media_type, "415 Unsupported Media Type"},
    {StatusCode::client_error_range_not_satisfiable, "416 Range Not Satisfiable"},
    {StatusCode::client_error_expectation_failed, "417 Expectation Failed"},
    {StatusCode::client_error_im_a_teapot, "418 I'm a teapot"},
    {StatusCode::client_error_misdirection_required, "421 Misdirected Request"},
    {StatusCode::client_error_unprocessable_entity, "422 Unprocessable Entity"},
    {StatusCode::client_error_locked, "423 Locked"},
    {StatusCode::client_error_failed_dependency, "424 Failed Dependency"},
    {StatusCode::client_error_upgrade_required, "426 Upgrade Required"},
    {StatusCode::client_error_precondition_required, "428 Precondition Required"},
    {StatusCode::client_error_too_many_requests, "429 Too Many Requests"},
    {StatusCode::client_error_request_header_fields_too_large, "431 Request Header Fields Too Large"},
    {StatusCode::client_error_unavailable_for_legal_reasons, "451 Unavailable For Legal Reasons"},
    {StatusCode::server_error_internal_server_error, "500 Internal Server Error"},
    {StatusCode::server_error_not_implemented, "501 Not Implemented"},
    {StatusCode::server_error_bad_gateway, "502 Bad Gateway"},
    {StatusCode::server_error_service_unavailable, "503 Service Unavailable"},
    {StatusCode::server_error_gateway_timeout, "504 Gateway Timeout"},
    {StatusCode::server_error_http_version_not_supported, "505 HTTP Version Not Supported"},
    {StatusCode::server_error_variant_also_negotiates, "506 Variant Also Negotiates"},
    {StatusCode::server_error_insufficient_storage, "507 Insufficient Storage"},
    {StatusCode::server_error_loop_detected, "508 Loop Detected"},
    {StatusCode::server_error_not_extended, "510 Not Extended"},
    {StatusCode::server_error_network_authentication_required, "511 Network Authentication Required"},
});

TEST(StatusCodeTest, ZeroAllocFirstUse) {
  // CTest runs this case in its own process, before either lookup has run.
  const std::string input = "200 OK";
  StatusCode parsed;
  std::string_view formatted;
  std::size_t first_use_allocations;
  {
    test::AllocationScope scope;
    parsed = status_code(input);
    formatted = status_code(StatusCode::success_ok);
    first_use_allocations = scope.count();
  }
  EXPECT_EQ(parsed, StatusCode::success_ok);
  EXPECT_EQ(formatted, "200 OK");
  if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
    EXPECT_EQ(first_use_allocations, 0u);
  }

  std::array<std::string_view, mappings.size()> results;
  std::size_t lookup_allocations;
  {
    test::AllocationScope scope;
    for(std::size_t i = 0; i < mappings.size(); ++i)
      results[i] = status_code(mappings[i].first);
    lookup_allocations = scope.count();
  }
  for(std::size_t i = 0; i < mappings.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(results[i], mappings[i].second);
  }
  if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
    EXPECT_EQ(lookup_allocations, 0u);
  }
}

TEST(StatusCodeTest, KnownMappings) {
  for(const auto &[code, text] : mappings) {
    SCOPED_TRACE(text);
    EXPECT_EQ(status_code(code), text);
    EXPECT_EQ(status_code(std::string(text)), code);
  }
}

TEST(StatusCodeTest, ThreeDigitParsing) {
  for(int number = 0; number <= 999; ++number) {
    std::string input(3, '0');
    input[0] = static_cast<char>('0' + number / 100);
    input[1] = static_cast<char>('0' + number / 10 % 10);
    input[2] = static_cast<char>('0' + number % 10);
    EXPECT_EQ(static_cast<int>(status_code(input)), number);
  }
  // Preserve parsing of just the three-digit prefix, regardless of reason text.
  EXPECT_EQ(status_code("100"), StatusCode::information_continue);
  EXPECT_EQ(status_code("100 C"), StatusCode::information_continue);
  EXPECT_EQ(status_code("1000"), StatusCode::information_continue);
  EXPECT_EQ(status_code("200anything"), StatusCode::success_ok);
  EXPECT_EQ(static_cast<int>(status_code("050 Custom")), 50);
  EXPECT_EQ(static_cast<int>(status_code("950 Custom")), 950);
}

TEST(StatusCodeTest, InvalidInputs) {
  for(const auto &input : {std::string(), std::string("1"), std::string("20"), std::string("Error"),
                           std::string("a00"), std::string("2a0"), std::string("20a"),
                           std::string("+20"), std::string("-20"), std::string("2\0" "0", 3), std::string("\xff" "00", 3)}) {
    SCOPED_TRACE(::testing::PrintToString(input));
    EXPECT_EQ(status_code(input), StatusCode::unknown);
  }
}

TEST(StatusCodeTest, UnknownEnumValues) {
  for(int value : {-1, 103, 950, 999, (std::numeric_limits<int>::max)()}) {
    SCOPED_TRACE(value);
    EXPECT_TRUE(status_code(static_cast<StatusCode>(value)).empty());
  }
}
