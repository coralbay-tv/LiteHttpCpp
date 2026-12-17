#include "allocation_counter.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/client_http.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace {
  class CacheClient : public litehttp::Client<litehttp::HTTP> {
  public:
    using Client::Client;
    using Client::get_connection;
    using Client::host_port;
  };

  using HostPort = std::pair<std::string, std::string>;
  static_assert(std::is_same_v<decltype(std::declval<CacheClient &>().host_port), std::optional<HostPort>>);

  void check_cache(const std::string &target, const std::string &proxy,
                   const std::string &expected_host, const std::string &expected_port) {
    SCOPED_TRACE(target);
    SCOPED_TRACE(proxy);
    CacheClient client(target);
    client.config.proxy_server = proxy;
    EXPECT_FALSE(client.host_port.has_value());

    // Warm the I/O context, unopened socket, and pool before measuring cache creation.
    auto warm_connection = client.get_connection();
    ASSERT_NE(warm_connection, nullptr);
    warm_connection->in_use = false;
    client.host_port.reset();

    // Compare with constructing the strings directly to isolate the wrapper cost.
    std::optional<HostPort> expected;
    std::size_t string_allocations;
    {
      litehttp::test::AllocationScope scope;
      expected.emplace(expected_host, expected_port);
      string_allocations = scope.count();
    }

    decltype(warm_connection) connection;
    std::size_t cache_allocations;
    {
      litehttp::test::AllocationScope scope;
      connection = client.get_connection();
      cache_allocations = scope.count();
    }
    ASSERT_EQ(connection, warm_connection);
    ASSERT_TRUE(client.host_port.has_value());
    EXPECT_EQ(*client.host_port, *expected);
    if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
      EXPECT_EQ(cache_allocations, string_allocations);
    }

    const auto *cached_pair = std::addressof(*client.host_port);
    connection->in_use = false;
    decltype(connection) reused_connection;
    std::size_t reuse_allocations;
    {
      litehttp::test::AllocationScope scope;
      reused_connection = client.get_connection();
      reuse_allocations = scope.count();
    }
    if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
      EXPECT_EQ(reuse_allocations, 0u);
    }
    EXPECT_EQ(reused_connection, connection);
    ASSERT_TRUE(client.host_port.has_value());
    EXPECT_EQ(std::addressof(*client.host_port), cached_pair);
    EXPECT_EQ(*client.host_port, *expected);
  }
}

TEST(HostPortCacheTest, HostWithExplicitPort) {
  check_cache("example.test:8088", "", "example.test", "8088");
}

TEST(HostPortCacheTest, ClientOwnsHostFromSubstring) {
  char target[] = {'[', ':', ':', '1', ']', ':', '8', '0', '8', '8', '9'};
  CacheClient client(std::string_view(target, sizeof(target) - 1));
  target[3] = '2';
  ASSERT_NE(client.get_connection(), nullptr);
  ASSERT_TRUE(client.host_port);
  EXPECT_EQ(*client.host_port, (HostPort{"::1", "8088"}));
}

TEST(HostPortCacheTest, HostWithDefaultPort) {
  check_cache("example.test", "", "example.test", "80");
}

TEST(HostPortCacheTest, IPv4Target) {
  check_cache("127.0.0.1:8088", "", "127.0.0.1", "8088");
}

TEST(HostPortCacheTest, IPv6Target) {
  check_cache("[::1]:8088", "", "::1", "8088");
}

TEST(HostPortCacheTest, ProxyWithExplicitPort) {
  check_cache("example.test:8088", "proxy:3128", "proxy", "3128");
}

TEST(HostPortCacheTest, ProxyWithDefaultPort) {
  check_cache("example.test:8088", "proxy", "proxy", "8080");
}

TEST(HostPortCacheTest, IPv6Proxy) {
  check_cache("example.test:8088", "[::1]:3128", "::1", "3128");
}

TEST(HostPortCacheTest, LongTargetHost) {
  const std::string long_host = std::string(64, 'a') + ".test";
  check_cache(long_host + ":8088", "", long_host, "8088");
}

TEST(HostPortCacheTest, LongProxyHost) {
  const std::string long_host = std::string(64, 'a') + ".test";
  check_cache("example.test:8088", long_host + ":3128", long_host, "3128");
}
