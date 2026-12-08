#include "loopback_server.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/server_http.hpp>
#include <atomic>
#include <functional>
#include <future>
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

  class NonSeekableStreambuf : public std::streambuf {
    char data[4] = {'t', 'e', 's', 't'};
  public:
    NonSeekableStreambuf() { setg(data, data, data + 4); }
  };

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
