#include "loopback_server.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/server_http.hpp>
#include <atomic>
#include <functional>
#include <future>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace litehttp;

namespace {
  std::string exchange_request(unsigned short port, const std::string &request, const std::function<void()> &on_headers = {}) {
    io_context context;
    HTTP socket(context);
    socket.connect({asio::ip::address_v4::loopback(), port});
    asio::write(socket, asio::buffer(request));
    asio::streambuf buffer;
    asio::steady_timer deadline(context, std::chrono::seconds(3));
    bool timed_out = false;
    deadline.async_wait([&](const error_code &ec) {
      if(!ec) {
        timed_out = true;
        error_code ignored;
        socket.close(ignored);
      }
    });
    const auto finish = [&](const error_code &ec, std::size_t) {
      EXPECT_TRUE(ec == error::eof || ec == error::connection_reset || ec == error::operation_aborted) << ec.message();
      deadline.cancel();
    };
    if(on_headers) {
      asio::async_read_until(socket, buffer, "\r\n\r\n", [&](const error_code &ec, std::size_t size) {
        if(ec) {
          finish(ec, size);
          return;
        }
        on_headers();
        asio::async_read(socket, buffer, finish);
      });
    }
    else
      asio::async_read(socket, buffer, finish);
    context.run();
    EXPECT_FALSE(timed_out);
    return {asio::buffers_begin(buffer.data()), asio::buffers_end(buffer.data())};
  }

  std::string request(const std::string &path, bool close = true, const std::string &method = "GET") {
    return method + " " + path + " HTTP/1.1\r\nHost: localhost\r\nConnection: " + (close ? "close" : "keep-alive") + "\r\n\r\n";
  }

  error_code read_bytes(io_context &context, HTTP &socket, const asio::mutable_buffer &buffer) {
    asio::steady_timer deadline(context, std::chrono::seconds(3));
    deadline.async_wait([&](const error_code &ec) {
      if(!ec) {
        ADD_FAILURE() << "Timed out waiting for the server";
        error_code ignored;
        socket.close(ignored);
      }
    });
    error_code result;
    asio::async_read(socket, buffer, [&](const error_code &ec, std::size_t) {
      result = ec;
      deadline.cancel();
    });
    restart(context);
    context.run();
    return result;
  }

  TEST(ServerResponseTest, HandlerExpiryReleasesSlotBeforeLateResponseRelease) {
    using Response = Server<HTTP>::Response;
    std::promise<std::shared_ptr<Response>> retained;
    auto response_future = retained.get_future();
    std::promise<error_code> late_send;
    auto late_result = late_send.get_future();
    test::LoopbackServer fixture;
    fixture.server.config.timeout_handler = 1;
    fixture.server.config.max_connections = 1;
    fixture.server.on_error = [&](auto request, const error_code &ec) {
      if(request->path == "/hang")
        late_send.set_value(ec);
    };
    fixture.server.router.get("/hang", [&](auto response, auto) { retained.set_value(response); });
    fixture.server.router.get("/ready", [](auto response, auto) { response->write("ready"); });
    fixture.start();

    EXPECT_TRUE(exchange_request(fixture.port, request("/hang")).empty());
    ASSERT_EQ(response_future.wait_for(std::chrono::seconds(0)), std::future_status::ready);
    auto expired_response = response_future.get();

    io_context context;
    HTTP replacement(context);
    const auto endpoint = asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), fixture.port);
    replacement.connect(endpoint);
    asio::write(replacement, asio::buffer(request("/ready", false)));
    const std::string expected = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nready";
    std::string received(expected.size(), '\0');
    ASSERT_FALSE(read_bytes(context, replacement, asio::buffer(received)));
    EXPECT_EQ(received, expected);

    expired_response.reset();
    ASSERT_EQ(late_result.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_EQ(late_result.get(), error::operation_aborted);

    HTTP rejected(context);
    rejected.connect(endpoint);
    error_code ignored;
    asio::write(rejected, asio::buffer(request("/ready")), ignored);
    char byte;
    const auto rejected_error = read_bytes(context, rejected, asio::buffer(&byte, 1));
    EXPECT_TRUE(rejected_error == error::eof || rejected_error == error::connection_reset);

    asio::write(replacement, asio::buffer(request("/ready")));
    ASSERT_FALSE(read_bytes(context, replacement, asio::buffer(received)));
    EXPECT_EQ(received, expected);
    EXPECT_EQ(read_bytes(context, replacement, asio::buffer(&byte, 1)), error::eof);
    EXPECT_EQ(exchange_request(fixture.port, request("/ready")), expected);
  }

  TEST(ServerResponseTest, EmptyIntermediateSendPreservesHandlerDeadline) {
    std::promise<error_code> sent;
    auto completion = sent.get_future();
    std::shared_ptr<Server<HTTP>::Response> retained;
    test::LoopbackServer fixture;
    fixture.server.config.timeout_handler = 1;
    fixture.server.router.get("/empty", [&](auto response, auto) {
      retained = response;
      response->send([&](const error_code &ec) { sent.set_value(ec); });
    });
    fixture.start();
    EXPECT_TRUE(exchange_request(fixture.port, request("/empty")).empty());
    ASSERT_EQ(completion.wait_for(std::chrono::seconds(0)), std::future_status::ready);
    EXPECT_FALSE(completion.get());
    fixture.stop();
    retained.reset();
  }

  TEST(ServerResponseTest, PromptResponseClearsHandlerDeadlineOnKeepAlive) {
    test::LoopbackServer fixture;
    fixture.server.config.timeout_handler = 1;
    fixture.server.router.get("/ready", [](auto response, auto) { response->write("ready"); });
    fixture.start();

    io_context context;
    HTTP socket(context);
    socket.connect({asio::ip::address_v4::loopback(), fixture.port});
    const std::string expected = "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nready";
    std::string received(expected.size(), '\0');
    asio::write(socket, asio::buffer(request("/ready", false)));
    ASSERT_FALSE(read_bytes(context, socket, asio::buffer(received)));
    EXPECT_EQ(received, expected);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    asio::write(socket, asio::buffer(request("/ready")));
    ASSERT_FALSE(read_bytes(context, socket, asio::buffer(received)));
    EXPECT_EQ(received, expected);
  }

  TEST(ServerResponseTest, ZeroDisablesHandlerDeadline) {
    test::LoopbackServer fixture;
    fixture.server.config.timeout_handler = 0;
    fixture.server.config.timeout_content = 1;
    fixture.server.router.get("/delayed", [&](auto response, auto) {
      auto delay = std::make_shared<asio::steady_timer>(*fixture.server.io_service, std::chrono::milliseconds(1500));
      delay->async_wait([response, delay](const error_code &ec) {
        if(!ec)
          response->write("ready");
      });
    });
    fixture.start();
    EXPECT_EQ(exchange_request(fixture.port, request("/delayed")), "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nready");
  }

  TEST(ServerResponseTest, UpgradedSocketOutlastsHandlerDeadline) {
    std::unique_ptr<HTTP> upgraded;
    test::LoopbackServer fixture;
    fixture.server.config.timeout_handler = 1;
    fixture.server.on_upgrade = [&](auto &socket, auto) {
      upgraded = std::move(socket);
      auto delay = std::make_shared<asio::steady_timer>(*fixture.server.io_service, std::chrono::milliseconds(1250));
      delay->async_wait([&, delay](const error_code &ec) {
        if(!ec) {
          error_code write_error;
          asio::write(*upgraded, asio::buffer("upgraded", 8), write_error);
          EXPECT_FALSE(write_error);
          upgraded.reset();
        }
      });
    };
    fixture.start();
    EXPECT_EQ(exchange_request(fixture.port, "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: Upgrade\r\nUpgrade: example\r\n\r\n"),
              "upgraded");
    fixture.stop();
    upgraded.reset();
  }

  TEST(ServerResponseTest, RejectsInvalidHeadersBeforeWritingResponse) {
    test::LoopbackServer fixture;
    const CaseInsensitiveMultimap::value_type invalid_fields[] = {
        {"", "value"}, {"Bad Name", "value"}, {"Bad:Name", "value"}, {"X-Test", "\r"},
        {"X-Test", "\n"}, {"X-Test", std::string(1, '\0')},
    };
    for(std::size_t i = 0; i < std::size(invalid_fields); ++i) {
      fixture.server.router.get("/invalid/" + std::to_string(i), [field = invalid_fields[i]](auto response, auto) {
        response->write("body", {{"X-Valid", "value"}, field});
      });
    }
    fixture.start();
    for(std::size_t i = 0; i < std::size(invalid_fields); ++i) {
      SCOPED_TRACE(i);
      EXPECT_EQ(exchange_request(fixture.port, request("/invalid/" + std::to_string(i))),
                "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n");
    }
  }

  TEST(ServerResponseTest, EventStreamMediaTypeAllowsParameters) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/events", [](auto response, auto) {
      response->write(CaseInsensitiveMultimap{{"Content-Type", "\tText/Event-Stream \t; charset=utf-8 "}});
      response->send();
      *response << "data: ready\n\n";
    });
    fixture.start();
    EXPECT_EQ(exchange_request(fixture.port, request("/events")),
              "HTTP/1.1 200 OK\r\nContent-Type: \tText/Event-Stream \t; charset=utf-8 \r\n\r\ndata: ready\n\n");
  }

  TEST(ServerResponseTest, EventStreamCanOutlastContentTimeout) {
    test::LoopbackServer fixture(2);
    fixture.server.config.timeout_handler = 1;
    fixture.server.config.timeout_content = 1;
    fixture.server.router.get("/events", [&](auto response, auto) {
      response->write(CaseInsensitiveMultimap{{"Content-Type", "text/event-stream"}});
      *response << "data: first\n\n";
      response->send([&, response](const error_code &ec) {
        ASSERT_FALSE(ec) << ec.message();
        auto delay = std::make_shared<asio::steady_timer>(*fixture.server.io_service, std::chrono::milliseconds(1250));
        delay->async_wait([response, delay](const error_code &ec) {
          if(!ec)
            *response << "data: last\n\n";
        });
      });
    });
    fixture.start();
    EXPECT_EQ(exchange_request(fixture.port, request("/events")),
              "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\ndata: first\n\ndata: last\n\n");
  }

  TEST(ServerResponseTest, ResponseSendTimesOutWhenReaderStalls) {
    std::promise<error_code> completion;
    auto result = completion.get_future();
    test::LoopbackServer fixture(2);
    fixture.server.config.timeout_content = 1;
    fixture.server.router.get("/large", [&](auto response, auto) {
      response->write(std::string(8 * 1024 * 1024, 'x'));
      response->send([&](const error_code &ec) { completion.set_value(ec); });
    });
    fixture.start();

    io_context context;
    HTTP socket(context);
    socket.open(asio::ip::tcp::v4());
    socket.set_option(asio::socket_base::receive_buffer_size(4096));
    socket.connect({asio::ip::address_v4::loopback(), fixture.port});
    asio::write(socket, asio::buffer(request("/large")));
    ASSERT_EQ(result.wait_for(std::chrono::seconds(4)), std::future_status::ready);
    EXPECT_TRUE(result.get());
  }

  TEST(ServerResponseTest, FinalSendFollowsQueuedWritesBeforeKeepAlive) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/stream", [](auto response, auto) {
      response->exceptions(std::ios::badbit);
      *response << "HTTP/1.1 200 OK\r\nContent-Length: 15\r\n\r\nfirst";
      response->send();
      *response << "second";
      response->send();
      *response << "last";
    });
    fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
    fixture.start();

    EXPECT_EQ(exchange_request(fixture.port, request("/stream", false) + request("/next")),
              "HTTP/1.1 200 OK\r\nContent-Length: 15\r\n\r\nfirstsecondlast"
              "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
  }

  TEST(ServerResponseTest, RequestConnectionOptionsControlPersistence) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
    fixture.start();
    const std::string expected = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext";
    for(const auto headers : {"Connection: close, TE\r\n",
                              "Connection: close \t\r\n",
                              "Connection: keep-alive\r\ncOnNeCtIoN:\tTE, ClOsE \t\r\n",
                              "Connection: close\r\nConnection: keep-alive\r\n"}) {
      SCOPED_TRACE(headers);
      const auto first = std::string("GET /next HTTP/1.1\r\nHost: localhost\r\n") + headers + "\r\n";
      EXPECT_EQ(exchange_request(fixture.port, first + request("/next")), expected);
    }
    const std::string persistent = "GET /next HTTP/1.0\r\nConnection: TE, keep-alive\r\n\r\n";
    EXPECT_EQ(exchange_request(fixture.port, persistent + request("/next")), expected + expected);
  }

  TEST(ServerResponseTest, ResponseConnectionCloseStopsPipelining) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/close", [](auto response, auto) {
      response->write("done", {{"Connection", "TE, ClOsE \t"}});
    });
    fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
    fixture.start();
    EXPECT_EQ(exchange_request(fixture.port, request("/close", false) + request("/next")),
              "HTTP/1.1 200 OK\r\nConnection: TE, ClOsE \t\r\nContent-Length: 4\r\n\r\ndone");
  }

  TEST(ServerResponseTest, RequiresConnectionUpgradeOptionForHandoff) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
    const std::string upgraded = "HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: example\r\n\r\n";
    fixture.server.on_upgrade = [&](auto &socket, auto) {
      error_code ec;
      asio::write(*socket, asio::buffer(upgraded), ec);
      EXPECT_FALSE(ec) << ec.message();
    };
    fixture.start();
    const std::string expected = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext";
    for(const auto headers : {"Connection: close\r\nUpgrade: example\r\n",
                              "Connection: close, x-upgrade\r\nUpgrade: example\r\n",
                              "Connection: close, upgrade\r\n"}) {
      SCOPED_TRACE(headers);
      EXPECT_EQ(exchange_request(fixture.port, std::string("GET /next HTTP/1.1\r\nHost: localhost\r\n") + headers + "\r\n"), expected);
    }
    EXPECT_EQ(exchange_request(fixture.port, "GET /next HTTP/1.0\r\nConnection: Upgrade\r\nUpgrade: example\r\n\r\n"), expected);
    EXPECT_EQ(exchange_request(fixture.port, "GET /next HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n"
                                             "Connection: TE, UpGrAdE \t\r\nUpgrade: example\r\n\r\n"), upgraded);
  }

  class NonSeekableStreambuf : public std::streambuf {
    char data[4] = {'t', 'e', 's', 't'};
  public:
    NonSeekableStreambuf() { setg(data, data, data + 4); }
  };

  TEST(ServerResponseTest, NotModifiedOmitsAutomaticLengthAndBody) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/empty", [](auto response, auto) {
      response->write(StatusCode::redirection_not_modified);
    });
    fixture.server.router.get("/string", [](auto response, auto) {
      response->write(StatusCode::redirection_not_modified, "data", {{"Content-Length", "4"}});
    });
    fixture.server.router.get("/stream", [](auto response, auto) {
      NonSeekableStreambuf buffer;
      std::istream content(&buffer);
      response->write(StatusCode::redirection_not_modified, content);
      EXPECT_EQ(content.peek(), 't');
    });
    fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
    fixture.start();

    const std::string next = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext";
    EXPECT_EQ(exchange_request(fixture.port, request("/empty", false) + request("/next")),
              "HTTP/1.1 304 Not Modified\r\n\r\n" + next);
    EXPECT_EQ(exchange_request(fixture.port, request("/string", false) + request("/next")),
              "HTTP/1.1 304 Not Modified\r\nContent-Length: 4\r\n\r\n" + next);
    EXPECT_EQ(exchange_request(fixture.port, request("/stream", false) + request("/next")),
              "HTTP/1.1 304 Not Modified\r\n\r\n" + next);
  }

  // Fail each operation independently, including tellg() after a successful
  // seek-to-end and rewind after a successful size calculation.
  class FailingStreambuf : public std::stringbuf {
    std::ios::seekdir failure;
  public:
    explicit FailingStreambuf(std::ios::seekdir failure) : std::stringbuf("test", std::ios::in), failure(failure) {}
    pos_type seekoff(off_type offset, std::ios::seekdir direction, std::ios::openmode mode) override {
      if(direction == failure)
        return pos_type(off_type(-1));
      return std::stringbuf::seekoff(offset, direction, mode);
    }
  };

  TEST(ServerResponseTest, StreamValidationAndErrorRecovery) {
    test::LoopbackServer fixture;
    fixture.server.router.get("/nonseekable", [](auto response, auto) {
      NonSeekableStreambuf buffer;
      std::istream content(&buffer);
      response->write(content);
    });
    const auto add_failure = [&](const std::string &path, std::ios::seekdir failure, bool exceptions = false) {
      fixture.server.router.get(path, [failure, exceptions](auto response, auto) {
        FailingStreambuf buffer(failure);
        std::istream content(&buffer);
        if(exceptions)
          content.exceptions(std::ios::failbit | std::ios::badbit);
        response->write(StatusCode::success_ok, content);
      });
    };
    add_failure("/bad-seek", std::ios::end);
    add_failure("/bad-tell", std::ios::cur);
    add_failure("/bad-rewind", std::ios::beg);
    add_failure("/bad-exceptions", std::ios::end, true);
    fixture.server.router.get("/bad-state", [](auto response, auto) {
      std::istringstream content("test");
      content.setstate(std::ios::badbit);
      response->write(content);
    });
    fixture.server.router.get("/good", [](auto response, auto) {
      std::istringstream content("test");
      content.seekg(2); // Preserve the existing contract of sending the whole stream.
      response->write(content);
    });
    fixture.server.router.get("/empty", [](auto response, auto) {
      std::istringstream content("");
      response->write(content);
    });
    fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
    fixture.server.router.get("/throw", [](auto, auto) { throw std::runtime_error("before output"); });
    fixture.server.router.get("/empty-send", [](auto response, auto) {
      response->send();
      throw std::runtime_error("no bytes committed");
    });
    fixture.server.router.head("/head", [](auto response, auto) {
      FailingStreambuf buffer(std::ios::end);
      std::istream content(&buffer);
      response->write(content);
      EXPECT_TRUE(content.good());
    });
    fixture.server.router.get("/no-content", [](auto response, auto) {
      FailingStreambuf buffer(std::ios::end);
      std::istream content(&buffer);
      response->write(StatusCode::success_no_content, content);
      EXPECT_TRUE(content.good());
    });
    fixture.start();
    const std::string empty_error = "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n";
    const std::string next = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext";
    for(const auto path : {"/nonseekable", "/bad-seek", "/bad-tell", "/bad-rewind", "/bad-exceptions", "/bad-state", "/throw", "/empty-send"}) {
      SCOPED_TRACE(path);
      auto wire = exchange_request(fixture.port, request(path, false) + request("/next"));
      EXPECT_EQ(wire, empty_error + next);
      EXPECT_EQ(wire.find("Content-Length: -1"), std::string::npos);
    }
    EXPECT_EQ(exchange_request(fixture.port, request("/good")), "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ntest");
    EXPECT_EQ(exchange_request(fixture.port, request("/empty")), "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
    EXPECT_EQ(exchange_request(fixture.port, request("/head", true, "HEAD")), "HTTP/1.1 200 OK\r\n\r\n");
    EXPECT_EQ(exchange_request(fixture.port, request("/no-content")), "HTTP/1.1 204 No Content\r\n\r\n");
  }

  void streaming_failure(bool wait_for_send, bool buffered_tail, bool queued_tail) {
    std::atomic<unsigned> next_calls{0}, callbacks{0}, cancelled_callbacks{0};
    const std::string first = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nfirst\r\n";
    test::LoopbackServer fixture(wait_for_send ? 2 : 1);
    fixture.server.router.get("/stream", [&](auto response, auto) {
      auto sent = std::make_shared<std::promise<error_code>>();
      auto completion = sent->get_future();
      *response << first;
      response->send([&, sent](const error_code &ec) {
        ++callbacks;
        if(ec == error::operation_aborted)
          ++cancelled_callbacks;
        sent->set_value(ec);
      });
      if(wait_for_send) {
        ASSERT_EQ(completion.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        EXPECT_FALSE(completion.get());
      }
      if(queued_tail) {
        *response << "7\r\ndiscard\r\n";
        response->send([&](const error_code &ec) {
          ++callbacks;
          if(ec == error::operation_aborted)
            ++cancelled_callbacks;
        });
      }
      if(buffered_tail)
        *response << "UNSENT TAIL";
      throw std::runtime_error("after send");
    });
    fixture.server.router.get("/next", [&](auto response, auto) {
      ++next_calls;
      response->write("next");
    });
    fixture.start();
    const auto wire = exchange_request(fixture.port, request("/stream", false) + request("/next"));
    SCOPED_TRACE(std::string(wait_for_send ? "completed send" : "queued send") +
                 (buffered_tail ? " with buffered tail" : "") + (queued_tail ? " with queued tail" : ""));
    EXPECT_EQ(wire, wait_for_send ? first : "");
    EXPECT_EQ(next_calls.load(), 0u);
    // Connection shutdown can wake the peer before every send callback has run.
    fixture.stop();
    EXPECT_EQ(callbacks.load(), queued_tail ? 2u : 1u);
    EXPECT_EQ(cancelled_callbacks.load(), wait_for_send ? 0u : (queued_tail ? 2u : 1u));
  }

  TEST(ServerResponseTest, StreamingFailureQueuedAndCompleted) {
    streaming_failure(false, false, false);
    streaming_failure(false, true, true);
    streaming_failure(true, false, false);
    streaming_failure(true, true, false);
  }

  TEST(ServerResponseTest, StreamingFailureInFlight) {
    std::promise<void> headers_received, send_done;
    auto headers_ready = headers_received.get_future();
    auto finished = send_done.get_future();
    std::atomic<unsigned> callbacks{0}, next_calls{0};
    test::LoopbackServer fixture(2);
    fixture.server.router.get("/large", [&](auto response, auto) {
      response->write(std::string(8 * 1024 * 1024, 'x'));
      response->send([&](const error_code &ec) {
        EXPECT_TRUE(!ec || ec == error::operation_aborted) << ec.message();
        ++callbacks;
        send_done.set_value();
      });
      // The peer has seen the header while the other worker sends the body.
      EXPECT_EQ(headers_ready.wait_for(std::chrono::seconds(2)), std::future_status::ready);
      *response << "UNSENT TAIL";
      throw std::runtime_error("during a large send");
    });
    fixture.server.router.get("/next", [&](auto response, auto) {
      ++next_calls;
      response->write("next");
    });
    fixture.start();
    const auto wire = exchange_request(fixture.port, request("/large", false) + request("/next"), [&] {
      headers_received.set_value();
    });
    EXPECT_TRUE(wire.starts_with("HTTP/1.1 200 OK\r\n"));
    EXPECT_EQ(wire.find("UNSENT TAIL"), std::string::npos);
    EXPECT_EQ(wire.find("HTTP/1.1", 1), std::string::npos);
    EXPECT_EQ(next_calls.load(), 0u);
    EXPECT_EQ(finished.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    fixture.stop();
    EXPECT_EQ(callbacks.load(), 1u);
  }
}
