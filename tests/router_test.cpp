#include "allocation_counter.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/router.hpp>
#include <atomic>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace litehttp;

namespace {
  std::string deep_path(std::size_t depth) {
    std::string result;
    for(std::size_t i = 0; i < depth; ++i)
      result += "/a";
    return result;
  }

  Router<int> make_router() {
    Router<int> router;
    router.get("/", 1);
    router.get("/health/", 2);
    router.get("/users/admin", 3);
    router.get("/users/:id", 4);
    router.post("/users/:user", 5);
    router.get("/orgs/:org/repos/:repo", 6);
    router.get("/files/*path", 7);
    router.get("/a/b/c", 8);
    router.get("/a/:x/d", 9);
    router.get("/choice/:id", 10);
    router.get("/choice/*rest", 11);
    router.get(deep_path(Router<int>::max_depth), 12);
    return router;
  }

  Router<int> make_router_for_readers() {
    auto router = make_router();
    router.get("/:a/:b/:c/:d/:e/:f/:g/:h", 14);
    router.erase(Method::Post, "/users/:user");
    router.erase("/users/:id");
    router.freeze();
    return router;
  }
}

TEST(RouterTest, MethodParsingAndAllowHeader) {
  for(std::size_t i = 0; i < method_count; ++i) {
    const auto method = static_cast<Method>(i);
    EXPECT_EQ(parse_method(method_name(method)), method);
  }
  EXPECT_EQ(parse_method("get"), Method::Unknown);
  EXPECT_EQ(parse_method("TRACE"), Method::Unknown);
  EXPECT_EQ(allow_header_value(0), "");
  EXPECT_EQ(allow_header_value(3), "GET, POST");
  EXPECT_EQ(allow_header_value(0x60), "HEAD, OPTIONS");
  EXPECT_EQ(allow_header_value(0x7f), "GET, POST, PUT, DELETE, PATCH, HEAD, OPTIONS");
  EXPECT_TRUE(allow_header_value(0x80).empty());
  EXPECT_EQ(allow_header_value(0xff), "GET, POST, PUT, DELETE, PATCH, HEAD, OPTIONS");
}

TEST(RouterTest, MatchingAndPrecedence) {
  auto router = make_router();
  router.freeze();
  RouteParams params;
  auto check = [&](std::string_view path, int expected, Method method = Method::Get) {
    SCOPED_TRACE(path);
    SCOPED_TRACE(method_name(method));
    auto result = router.match(method, path, params);
    ASSERT_NE(result.handler, nullptr);
    EXPECT_EQ(*result.handler, expected);
  };
  check("/", 1);
  check("/health", 2);
  check("/health/", 2);
  check("/users/admin", 3);
  EXPECT_TRUE(params.empty());
  check("/users/123", 4);
  EXPECT_EQ(params.size(), 1u);
  EXPECT_EQ(params[0], "123");
  EXPECT_EQ(params.get("id"), "123");
  EXPECT_TRUE(params[1].empty());
  EXPECT_TRUE(params.get("missing").empty());
  check("/users/a%2Fb", 4);
  EXPECT_EQ(params.get("id"), "a%2Fb");
  check("/users/42", 5, Method::Post);
  EXPECT_EQ(params.get("user"), "42");
  EXPECT_TRUE(params.get("id").empty());
  check("/orgs/acme/repos/http", 6);
  EXPECT_EQ(params.size(), 2u);
  EXPECT_EQ(params.get("org"), "acme");
  EXPECT_EQ(params.get("repo"), "http");
  check("/files/css/site.css", 7);
  EXPECT_EQ(params.get("path"), "css/site.css");
  const auto wildcard_at_limit = "/files" + deep_path(Router<int>::max_depth - 1);
  check(wildcard_at_limit, 7);
  check("/a/b/d", 9);
  EXPECT_EQ(params.get("x"), "b");
  check("/choice/value", 10);
  EXPECT_EQ(params.get("id"), "value");
  check("/choice/value/more", 11);
  EXPECT_EQ(params.size(), 1u);
  EXPECT_EQ(params.get("rest"), "value/more");
  check(deep_path(Router<int>::max_depth), 12);
  auto wrong_method = router.match(Method::Put, "/users/123", params);
  EXPECT_EQ(wrong_method.handler, nullptr);
  EXPECT_EQ(allow_header_value(wrong_method.allowed), "GET, POST");
  EXPECT_TRUE(params.empty());
  EXPECT_TRUE(params.get("id").empty());
}

TEST(RouterTest, InvalidPathsAndLimits) {
  auto router = make_router();
  router.freeze();
  RouteParams params;
  for(const auto path : {"", "health", "//", "/health//", "/users/", "/users//42", "/files/", "/files/a//b", "/files/a//"}) {
    SCOPED_TRACE(path);
    auto result = router.match(Method::Get, path, params);
    EXPECT_EQ(result.handler, nullptr);
    EXPECT_EQ(result.allowed, 0);
    EXPECT_TRUE(params.empty());
  }
  EXPECT_EQ(router.match(Method::Get, "/files" + deep_path(Router<int>::max_depth), params).handler, nullptr);
  EXPECT_EQ(router.match(static_cast<Method>(255), "/health", params).handler, nullptr);

  router.unfreeze();
  for(const auto pattern : {"", "no-slash", "//", "/a//b", "/a//", "/:", "/*", "/*rest/more"}) {
    SCOPED_TRACE(pattern);
    EXPECT_THROW(router.get(pattern, 13), std::invalid_argument);
    EXPECT_THROW(router.erase(Method::Get, pattern), std::invalid_argument);
    EXPECT_THROW(router.erase(pattern), std::invalid_argument);
    EXPECT_FALSE(router.has_route(Method::Get, pattern));
  }
  EXPECT_THROW(router.get(deep_path(Router<int>::max_depth + 1), 13), std::invalid_argument);
  router.get("/:a/:b/:c/:d/:e/:f/:g/:h", 14);
  EXPECT_THROW(router.get("/:a/:b/:c/:d/:e/:f/:g/:h/:i", 15), std::invalid_argument);
  EXPECT_THROW(router.add(Method::Unknown, "/unknown", 13), std::invalid_argument);
  EXPECT_THROW(router.add(static_cast<Method>(255), "/unknown", 13), std::invalid_argument);
  EXPECT_THROW(router.erase(Method::Get, "/health//"), std::invalid_argument);
  EXPECT_TRUE(router.has_route(Method::Get, "/health"));
}

TEST(RouterTest, FreezeUnfreezeAndMutation) {
  auto router = make_router();
  router.freeze();
  EXPECT_THROW(router.get("/later", 13), std::logic_error);
  EXPECT_THROW(router.erase("/health"), std::logic_error);
  EXPECT_THROW(router.clear(), std::logic_error);

  router.unfreeze();
  EXPECT_THROW(router.unfreeze(), std::logic_error);
  EXPECT_THROW(router.get("/users/:different", 13), std::logic_error);
  router.erase(Method::Post, "/users/:user");
  EXPECT_FALSE(router.has_route(Method::Post, "/users/:user"));
  EXPECT_TRUE(router.has_route(Method::Get, "/users/:id"));
  router.erase("/users/:id");
  EXPECT_FALSE(router.has_route(Method::Get, "/users/:id"));

  const auto &registered = router;
  EXPECT_TRUE(registered.has_route(Method::Get, "/users/admin"));
  EXPECT_TRUE(registered.has_route(Method::Get, "/files/*path"));
  EXPECT_FALSE(registered.has_route(Method::Get, "/users/adm"));
  EXPECT_THROW(router.erase("/users/adm"), std::logic_error);
  router.erase(Method::Get, "/users/admin/");
  router.erase("/files/*path");
  EXPECT_FALSE(registered.has_route(Method::Get, "/users/admin"));
  EXPECT_FALSE(registered.has_route(Method::Get, "/files/*path"));
}

TEST(RouterTest, ZeroAllocMatching) {
  auto router = make_router_for_readers();
  RouteParams params;
  bool route_matched = true;
  bool wrong_method_rejected = true;
  bool missing_route_rejected = true;
  bool health_route_found = true;
  std::size_t allocations;
  {
    test::AllocationScope scope;
    for(unsigned i = 0; i < 10000; ++i) {
      auto result = router.match(Method::Get, "/orgs/acme/repos/http", params);
      route_matched &= result.handler && params.get("repo") == "http";
      wrong_method_rejected &= !router.match(Method::Put, "/files/a/b", params).handler;
      missing_route_rejected &= !router.match(Method::Get, "/missing", params).handler;
      health_route_found &= router.has_route(Method::Get, "/health");
    }
    allocations = scope.count();
  }
  EXPECT_TRUE(route_matched);
  EXPECT_TRUE(wrong_method_rejected);
  EXPECT_TRUE(missing_route_rejected);
  EXPECT_TRUE(health_route_found);
  if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
    EXPECT_EQ(allocations, 0u);
  }
}

TEST(RouterTest, ConcurrentReaders) {
  auto router = make_router_for_readers();
  std::atomic<bool> valid{true};
  std::vector<std::thread> workers;
  for(unsigned i = 0; i < 4; ++i) {
    workers.emplace_back([&] {
      RouteParams local;
      for(unsigned j = 0; j < 1000; ++j) {
        auto result = router.match(Method::Get, "/orgs/acme/repos/http", local);
        if(!result.handler || local.get("org") != "acme" || local.get("repo") != "http")
          valid = false;
      }
    });
  }
  for(auto &worker : workers)
    worker.join();
  EXPECT_TRUE(valid.load());
  router.unfreeze();
  router.clear();
  EXPECT_FALSE(router.has_route(Method::Get, "/health"));
}
