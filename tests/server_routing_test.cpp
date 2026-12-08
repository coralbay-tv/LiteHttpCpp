#include "loopback_server.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/server_http.hpp>
#include <future>
#include <sstream>
#include <string>

using namespace litehttp;

namespace {
  class RoutingServer : public test::LoopbackServer {
  public:
    RoutingServer() : LoopbackServer(2) {
      server.router.get("/known", [](auto response, auto) { response->write("known"); });
      server.router.post("/known", [](auto response, auto) { response->write("posted"); });
      server.router.get("/users/:id", [](auto response, auto request) { response->write(request->params.get("id")); });
      server.router.head("/head", [](auto response, auto) { response->write("omitted"); });
      server.router.head("/stream-head", [](auto response, auto) {
        std::istringstream content("omitted");
        response->write(StatusCode::success_ok, content);
        EXPECT_EQ(content.tellg(), std::streampos(0));
      });
      server.default_resource["GET"] = [](auto response, auto) { response->write("fallback"); };
      server.default_resource["OPTIONS"] = [](auto response, auto) {
        response->write(StatusCode::success_no_content, {{"Access-Control-Allow-Origin", "*"}});
      };
    }
  };

  std::string exchange(unsigned short port, const std::string &method, const std::string &path) {
    io_context context;
    HTTP socket(context);
    socket.connect({asio::ip::address_v4::loopback(), port});
    const auto request = method + " " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    asio::write(socket, asio::buffer(request));
    asio::streambuf buffer;
    asio::steady_timer deadline(context, std::chrono::seconds(2));
    bool timed_out = false;
    deadline.async_wait([&](const error_code &ec) {
      if(!ec) {
        timed_out = true;
        error_code ignored;
        socket.close(ignored);
      }
    });
    asio::async_read(socket, buffer, [&](const error_code &ec, std::size_t) {
      EXPECT_TRUE(ec == error::eof || ec == error::connection_reset || ec == error::operation_aborted);
      deadline.cancel();
    });
    context.run();
    EXPECT_FALSE(timed_out);
    return {asio::buffers_begin(buffer.data()), asio::buffers_end(buffer.data())};
  }

  std::string_view body(const std::string &response) {
    auto split = response.find("\r\n\r\n");
    if(split == std::string::npos) {
      ADD_FAILURE() << "Missing header terminator in response: " << response;
      return {};
    }
    return std::string_view(response).substr(split + 4);
  }
}

TEST(ServerRoutingTest, KnownRoutesAndParams) {
  RoutingServer fixture;
  fixture.start();
  EXPECT_TRUE(fixture.server.router.frozen());
  EXPECT_EQ(body(exchange(fixture.port, "GET", "/known")), "known");
  EXPECT_EQ(body(exchange(fixture.port, "GET", "/users/a%2Fb?ignored=yes")), "a%2Fb");
  EXPECT_EQ(body(exchange(fixture.port, "GET", "/missing")), "fallback");
}

TEST(ServerRoutingTest, MethodNotAllowedAndAllowHeader) {
  RoutingServer fixture;
  fixture.start();
  const auto response = exchange(fixture.port, "PUT", "/known");
  EXPECT_TRUE(response.starts_with("HTTP/1.1 405 "));
  EXPECT_NE(response.find("Allow: GET, POST\r\n"), std::string::npos);
  EXPECT_TRUE(exchange(fixture.port, "POST", "/missing").starts_with("HTTP/1.1 404 "));
}

TEST(ServerRoutingTest, CorsOptionsPreflightPriority) {
  RoutingServer fixture;
  fixture.start();
  const auto response = exchange(fixture.port, "OPTIONS", "/known");
  EXPECT_TRUE(response.starts_with("HTTP/1.1 204 "));
  EXPECT_NE(response.find("Access-Control-Allow-Origin: *\r\n"), std::string::npos);
  EXPECT_TRUE(body(response).empty());
}

TEST(ServerRoutingTest, HeadResponseSuppression) {
  RoutingServer fixture;
  fixture.start();
  const auto disallowed = exchange(fixture.port, "HEAD", "/known");
  EXPECT_TRUE(disallowed.starts_with("HTTP/1.1 405 "));
  EXPECT_NE(disallowed.find("Allow: GET, POST\r\n"), std::string::npos);
  EXPECT_TRUE(body(disallowed).empty());
  EXPECT_EQ(disallowed.find("Content-Length:"), std::string::npos);

  const auto missing = exchange(fixture.port, "HEAD", "/missing");
  EXPECT_TRUE(missing.starts_with("HTTP/1.1 404 "));
  EXPECT_TRUE(body(missing).empty());
  EXPECT_EQ(missing.find("Content-Length:"), std::string::npos);

  for(const auto path : {"/head", "/stream-head"}) {
    SCOPED_TRACE(path);
    const auto response = exchange(fixture.port, "HEAD", path);
    EXPECT_TRUE(response.starts_with("HTTP/1.1 200 "));
    EXPECT_TRUE(body(response).empty());
    EXPECT_EQ(response.find("Content-Length:"), std::string::npos);
  }
}

TEST(ServerRoutingTest, ShutdownWithActiveHandlerAndRestart) {
  bool stopped_inside_handler = false, held_handler_survived = false;
  std::promise<void> held_handler_started, release_held_handler;
  auto started = held_handler_started.get_future();
  auto release = release_held_handler.get_future();
  RoutingServer fixture;
  fixture.server.router.get("/held", [&, captured = std::make_shared<int>(43)](auto, auto) {
    held_handler_started.set_value();
    EXPECT_EQ(release.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    fixture.server.stop();
    EXPECT_EQ(*captured, 43);
    held_handler_survived = true;
  });
  fixture.server.router.get("/stop", [&, captured = std::make_shared<int>(42)](auto, auto) {
    fixture.server.stop();
    // stop() must not destroy a handler that is still executing.
    EXPECT_EQ(*captured, 42);
    stopped_inside_handler = true;
  });
  fixture.start();

  // Both handlers can call stop() while the server waits for its workers to exit.
  auto held_request = std::async(std::launch::async, [&] {
    exchange(fixture.port, "GET", "/held");
  });
  ASSERT_EQ(started.wait_for(std::chrono::seconds(2)), std::future_status::ready);
  exchange(fixture.port, "GET", "/stop");
  release_held_handler.set_value();
  held_request.get();
  fixture.stop();
  EXPECT_TRUE(stopped_inside_handler);
  EXPECT_TRUE(held_handler_survived);
  EXPECT_TRUE(fixture.server.router.has_route(Method::Get, "/known"));
  fixture.start();
  EXPECT_EQ(body(exchange(fixture.port, "GET", "/known")), "known");
  fixture.stop();
  fixture.server.router.unfreeze();
  fixture.server.router.clear();
  EXPECT_FALSE(fixture.server.router.has_route(Method::Get, "/known"));
}
