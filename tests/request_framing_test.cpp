#include "loopback_server.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/server_http.hpp>
#include <atomic>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace litehttp;

struct Exchange {
  std::string response;
  bool timed_out = false;
};

// Read through connection closure rather than trusting the library's client parser.
Exchange exchange_request(unsigned short port, const std::string &request, const std::vector<std::string> &fragments = {}) {
  io_context context;
  HTTP socket(context);
  socket.connect({asio::ip::address_v4::loopback(), port});
  asio::write(socket, asio::buffer(request));

  asio::steady_timer fragment_delay(context);
  std::function<void(std::size_t)> send_fragment;
  send_fragment = [&](std::size_t index) {
    fragment_delay.expires_after(std::chrono::milliseconds(10));
    fragment_delay.async_wait([&, index](const error_code &ec) {
      if(!ec)
        asio::async_write(socket, asio::buffer(fragments[index]), [&, index](const error_code &ec, std::size_t) {
          if(!ec && index + 1 < fragments.size())
            send_fragment(index + 1);
        });
    });
  };
  if(!fragments.empty())
    send_fragment(0);

  Exchange result;
  asio::streambuf buffer;
  asio::steady_timer deadline(context, std::chrono::seconds(2));
  deadline.async_wait([&](const error_code &ec) {
    if(!ec) {
      result.timed_out = true;
      error_code ignored;
      socket.close(ignored);
    }
  });
  asio::async_read(socket, buffer, [&](const error_code &ec, std::size_t) {
    EXPECT_TRUE(ec == error::eof || ec == error::connection_reset || ec == error::operation_aborted) << ec.message();
    deadline.cancel();
    fragment_delay.cancel();
  });
  context.run();
  result.response.assign(asio::buffers_begin(buffer.data()), asio::buffers_end(buffer.data()));
  return result;
}

namespace {
  class RequestFramingTest : public ::testing::Test {
  protected:
    const std::string next = "GET /next HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
    const std::string prefix = "POST /echo HTTP/1.1\r\nHost: localhost\r\nConnection: keep-alive\r\n";
    std::atomic<unsigned> dispatched{0};
    std::atomic<unsigned> protocol_errors{0};
    std::atomic<unsigned> size_errors{0};
    test::LoopbackServer fixture;
    unsigned short port = 0;

    void SetUp() override {
      auto &server = fixture.server;
      server.config.max_request_streambuf_size = 1024;
      server.config.max_header_size = 512;
      server.config.max_header_count = 8;
      server.config.timeout_request = 1;
      server.config.timeout_content = 1;
      server.router.post("/echo", [this](auto response, auto request) {
        ++dispatched;
        auto length = request->header.find("Content-Length");
        if(length != request->header.end()) {
          EXPECT_EQ(request->header.count("Content-Length"), 1u);
          EXPECT_EQ(length->second, std::to_string(request->content.size()));
        }
        response->write(request->content.string());
      });
      server.router.get("/next", [this](auto response, auto) {
        ++dispatched;
        response->write("next");
      });
      server.on_error = [this](auto, const error_code &ec) {
        if(ec == make_error_code::make_error_code(errc::protocol_error))
          ++protocol_errors;
        else if(ec == make_error_code::make_error_code(errc::message_size))
          ++size_errors;
      };
      fixture.start();
      port = fixture.port;
    }
  };
}

TEST_F(RequestFramingTest, SendsContinueBeforeReadingFixedAndChunkedBodies) {
  const std::pair<std::string, std::string> bodies[] = {
      {"Content-Length: 4\r\n", "test"},
      {"Transfer-Encoding: chunked\r\n", "4\r\ntest\r\n0\r\n\r\n"},
  };
  for(const auto &[framing, body] : bodies) {
    SCOPED_TRACE(framing);
    io_context context;
    HTTP socket(context);
    socket.connect({asio::ip::address_v4::loopback(), port});
    asio::write(socket, asio::buffer(prefix + "Expect: \t100-CoNtInUe \r\n" + framing + "\r\n"));

    asio::streambuf buffer;
    bool timed_out = false;
    asio::steady_timer deadline(context, std::chrono::seconds(2));
    deadline.async_wait([&](const error_code &ec) {
      if(!ec) {
        timed_out = true;
        error_code ignored;
        socket.close(ignored);
      }
    });
    const std::string upload = body + next;
    asio::async_read_until(socket, buffer, "\r\n\r\n", [&](const error_code &ec, std::size_t bytes) {
      if(ec) {
        ADD_FAILURE() << ec.message();
        deadline.cancel();
        return;
      }
      const auto begin = asio::buffers_begin(buffer.data());
      EXPECT_EQ(std::string(begin, begin + static_cast<std::ptrdiff_t>(bytes)), "HTTP/1.1 100 Continue\r\n\r\n");
      buffer.consume(bytes);
      asio::async_write(socket, asio::buffer(upload), [&](const error_code &ec, std::size_t) {
        if(ec) {
          ADD_FAILURE() << ec.message();
          deadline.cancel();
          return;
        }
        asio::async_read(socket, buffer, [&](const error_code &ec, std::size_t) {
          EXPECT_EQ(ec, error::eof);
          deadline.cancel();
        });
      });
    });
    context.run();
    EXPECT_FALSE(timed_out);
    EXPECT_EQ(std::string(asio::buffers_begin(buffer.data()), asio::buffers_end(buffer.data())),
              "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\ntest"
              "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
  }
  EXPECT_EQ(dispatched.load(), 4u);
}

TEST_F(RequestFramingTest, SendsFinalResponseWithoutContinueWhenBodyIsRejected) {
  const auto oversized = exchange_request(port, prefix + "Expect: 100-continue\r\nContent-Length: 1025\r\n\r\n");
  EXPECT_FALSE(oversized.timed_out);
  EXPECT_EQ(oversized.response.find("HTTP/1.1 413 "), 0u);

  const auto unsupported = exchange_request(port, prefix + "Expect: other\r\nContent-Length: 4\r\n\r\n");
  EXPECT_FALSE(unsupported.timed_out);
  EXPECT_EQ(unsupported.response.find("HTTP/1.1 417 "), 0u);
  EXPECT_EQ(dispatched.load(), 0u);
}

TEST_F(RequestFramingTest, SkipsContinueForEmptyBody) {
  const auto result = exchange_request(port, prefix + "Expect: 100-continue\r\nContent-Length: 0\r\n\r\n" + next);
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(result.response, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"
                             "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
  EXPECT_EQ(dispatched.load(), 2u);
}

TEST_F(RequestFramingTest, MissingHttpVersionClosesConnection) {
  for(const auto ending : {"\n", "\r\n"}) {
    SCOPED_TRACE(::testing::PrintToString(ending));
    const auto before = protocol_errors.load();
    const auto result = exchange_request(port, std::string("POST /echo HTTP/") + ending + "Host: localhost\r\nContent-Length: 0\r\n\r\n");
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    EXPECT_EQ(dispatched.load(), 0u);
    EXPECT_EQ(protocol_errors.load(), before + 1);
  }
}

TEST_F(RequestFramingTest, RejectsInvalidRequestSyntaxAndHost) {
  const std::vector<std::string> invalid = {
      "GET /next HTTP/1.1\r\n\r\n",
      "GET /next HTTP/1.1\r\nHost:\t \r\n\r\n",
      "GET /next HTTP/1.1\r\nHost: localhost\r\nhost: localhost\r\n\r\n",
      "G(T /next HTTP/1.1\r\nHost: localhost\r\n\r\n",
      "GET /ne\txt HTTP/1.1\r\nHost: localhost\r\n\r\n",
      "GET /next?q=\x7f HTTP/1.1\r\nHost: localhost\r\n\r\n",
      "GET /next HTTP/1.1\nHost: localhost\n\n",
      "GET /next HTTP/1.1\r\nHost: localhost\n\r\n",
      "GET  HTTP/1.1\r\nHost: localhost\r\n\r\n",
  };
  for(const auto &wire : invalid) {
    SCOPED_TRACE(::testing::PrintToString(wire));
    const auto result = exchange_request(port, wire);
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
  }
  EXPECT_EQ(dispatched.load(), 0u);
  EXPECT_EQ(protocol_errors.load(), invalid.size());
  const auto legacy = exchange_request(port, "GET /next HTTP/1.0\r\n\r\n");
  EXPECT_FALSE(legacy.timed_out);
  EXPECT_EQ(legacy.response, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
}

TEST_F(RequestFramingTest, RejectsUnsupportedHttpVersionBeforeReadingBody) {
  const auto result = exchange_request(port, "POST /echo HTTP/9.9\r\nHost: localhost\r\nContent-Length: 10\r\n\r\n");
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(result.response, "HTTP/1.1 505 HTTP Version Not Supported\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
  EXPECT_EQ(dispatched.load(), 0u);
}

TEST_F(RequestFramingTest, LimitsHeaderBytesAndFieldCountIndependentlyOfBody) {
  const auto &config = fixture.server.config;
  const std::string field = prefix + "Content-Length: 600\r\nX-Test: ";
  const std::string body(600, 'x');
  const std::string padding(config.max_header_size - field.size() - 4, 'a');
  const auto valid = exchange_request(port, field + padding + "\r\n\r", {"\n" + body + next});
  EXPECT_FALSE(valid.timed_out);
  EXPECT_EQ(valid.response, "HTTP/1.1 200 OK\r\nContent-Length: 600\r\n\r\n" + body +
                           "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");

  std::string repeated = prefix;
  for(std::size_t i = 2; i < config.max_header_count; ++i)
    repeated += "X-Test: same\r\n";
  const auto exact_count = exchange_request(port, repeated + "\r\n" + next);
  EXPECT_FALSE(exact_count.timed_out);
  EXPECT_EQ(exact_count.response, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"
                                  "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");

  const std::string rejected = "HTTP/1.1 431 Request Header Fields Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
  for(const auto &wire : {field + padding + "a\r\n\r\n", repeated + "X-Test: extra\r\n\r\n"}) {
    const auto result = exchange_request(port, wire);
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, rejected);
  }
  // Apply the same byte limit to subsequent requests on a persistent connection.
  const auto pipelined = exchange_request(port, prefix + "\r\n" + field + padding + "a\r\n\r\n");
  EXPECT_FALSE(pipelined.timed_out);
  EXPECT_EQ(pipelined.response, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n" + rejected);
  EXPECT_EQ(dispatched.load(), 5u);
  EXPECT_EQ(size_errors.load(), 3u);
}

TEST(ServerConnectionLimitTest, DropsExcessConnectionsAndReusesCapacity) {
  test::LoopbackServer fixture;
  fixture.server.config.max_connections = 1;
  fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
  fixture.start();
  io_context context;
  const asio::ip::tcp::endpoint endpoint(asio::ip::address_v4::loopback(), fixture.port);
  HTTP held(context);
  held.connect(endpoint);
  const std::string first = "GET /next HTTP/1.1\r\nHost: localhost\r\n\r\n";
  asio::write(held, asio::buffer(first));
  asio::streambuf buffer;
  asio::read_until(held, buffer, "\r\n\r\n");

  HTTP excess(context);
  excess.connect(endpoint);
  char byte;
  error_code ec;
  EXPECT_EQ(excess.read_some(asio::buffer(&byte, 1), ec), 0u);
  EXPECT_TRUE(ec == error::eof || ec == error::connection_reset) << ec.message();

  held.shutdown(HTTP::shutdown_send);
  asio::read(held, buffer, ec);
  ASSERT_EQ(ec, error::eof);
  const auto result = exchange_request(fixture.port, "GET /next HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(result.response, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
}

TEST_F(RequestFramingTest, InvalidHeadersRejected) {
  const std::vector<std::string> invalid_headers = {
      "Content-Length: 0\r\nContent-Length: 5\r\n",
      "Content-Length: 5\r\ncontent-length: 0\r\n",
      "Content-Length: 5, 0\r\n",
      "Content-Length: 5, 5\r\nContent-Length: 0\r\n",
      "Content-Length: 0\r\nTransfer-Encoding: chunked\r\n",
      "transfer-encoding: chunked\r\ncontent-length: 5\r\n",
      "Content-Length: 0\r\nTransfer-Encoding: gzip\r\n",
      "Content-Length: 0\r\nTransfer-Encoding:\r\n",
      "Transfer-Encoding : chunked\r\n",
      "Omitted colon\r\nTransfer-Encoding: chunked\r\n",
      "Content-Length:\r\n",
      "Content-Length: \t \r\n",
      "Content-Length: +5\r\n",
      "Content-Length: -1\r\n",
      "Content-Length: 5junk\r\n",
      "Content-Length: 5 0\r\n",
      "Content-Length: 5\t0\r\n",
      "Content-Length: 0x5\r\n",
      "Content-Length: 5.0\r\n",
      "Content-Length: five\r\n",
      "Content-Length: ,5\r\n",
      "Content-Length: 5,\r\n",
      "Content-Length: 5,,5\r\n",
      "Content-Length: 5, garbage\r\n",
      "Content-Length: 5\r\nContent-Length: invalid\r\n",
      "Content-Length: " + std::to_string((std::numeric_limits<std::size_t>::max)()) + "0\r\n",
  };
  for(const auto &headers : invalid_headers) {
    SCOPED_TRACE(::testing::PrintToString(headers));
    const auto before = dispatched.load();
    const auto errors_before = protocol_errors.load();
    const auto result = exchange_request(port, prefix + headers + "\r\nhello" + next);
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    EXPECT_EQ(dispatched.load(), before);
    EXPECT_EQ(protocol_errors.load(), errors_before + 1);
  }
}

TEST_F(RequestFramingTest, ValidBodiesAndTrailers) {
  struct ValidCase {
    std::string headers, body, expected;
  };
  const std::vector<ValidCase> valid = {
      {"", "", ""},
      {"Content-Length: 0\r\n", "", ""},
      {"Content-Length: 5\r\n", "hello", "hello"},
      {"content-length:\t 005 \t\r\n", "hello", "hello"},
      {"Content-Length: 5\r\ncontent-length: 005\r\n", "hello", "hello"},
      {"Content-Length: 5, 005\r\n", "hello", "hello"},
      {"Content-Length: 5, 5\r\nContent-Length: 005\r\n", "hello", "hello"},
      {"Transfer-Encoding: chunked\r\n", "5\r\nhello\r\n0\r\n\r\n", "hello"},
      {"Transfer-Encoding: CHUNKED\r\n", "5\r\nhello\r\n0\r\n\r\n", "hello"},
      {"Transfer-Encoding: \t chunked \t\r\n", "5\r\nhello\r\n0\r\n\r\n", "hello"},
      {"Transfer-Encoding: chunked\r\n", "5\r\nhello\r\n0\r\nX-Checksum: " + std::string(128, 'a') + "\r\nOther: value\r\n\r\n", "hello"},
      {"Transfer-Encoding: chunked\r\n", "0\r\nX-Trailer: empty body\r\n\r\n", ""},
      {"Transfer-Encoding: chunked\r\n", "5\r\nhello\r\n0\r\nContent-Length: 999\r\nTransfer-Encoding: gzip\r\n\r\n", "hello"},
  };
  for(const auto &test : valid) {
    SCOPED_TRACE(::testing::PrintToString(test.headers));
    SCOPED_TRACE(::testing::PrintToString(test.body));
    const auto before = dispatched.load();
    const auto result = exchange_request(port, prefix + test.headers + "\r\n" + test.body + next);
    const std::string expected = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(test.expected.size()) +
                                 "\r\n\r\n" + test.expected + "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext";
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, expected);
    EXPECT_EQ(dispatched.load(), before + 2);
  }
}

TEST_F(RequestFramingTest, UnsupportedOrMalformedTransferEncodingClosesConnection) {
  for(const auto &[headers, expected] : {std::pair{"Transfer-Encoding: gzip\r\n", "501 Not Implemented"},
                                         {"Transfer-Encoding: gzip, chunked\r\n", "501 Not Implemented"},
                                         {"Transfer-Encoding: chunked, chunked\r\n", "400 Bad Request"},
                                         {"Transfer-Encoding:\r\n", "400 Bad Request"},
                                         {"Transfer-Encoding: chunked\r\ntransfer-encoding: CHUNKED\r\n", "400 Bad Request"},
                                         {"Transfer-Encoding: chunked,\r\n", "400 Bad Request"},
                                         {"Transfer-Encoding: chunked; param=1\r\n", "400 Bad Request"}}) {
    SCOPED_TRACE(::testing::PrintToString(headers));
    const auto before = protocol_errors.load();
    const auto result = exchange_request(port, prefix + headers + "\r\n" + next);
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, std::string("HTTP/1.1 ") + expected + "\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    EXPECT_EQ(dispatched.load(), 0u);
    EXPECT_EQ(protocol_errors.load(), before + 1);
  }
}

TEST_F(RequestFramingTest, MalformedChunkFramingClosesConnection) {
  const auto chunked = prefix + "Transfer-Encoding: chunked\r\n\r\n";
  const std::string overflow = std::string((std::numeric_limits<std::size_t>::digits + 3) / 4, 'f') + "0\r\n";
  const std::vector<std::vector<std::string>> cases = {
      {"-1\r\n"}, {"0x5\r\n"}, {"5junk\r\n"}, {"5\n"}, {overflow},
      {"5;ext=\"" + std::string(1024, 'a') + "\"\r\n"},
      {"5\r\nhelloXX0\r\n\r\n"}, {"5\r\nhelloX", "\n"}, {"5\r\n", "hello\rX"},
  };
  for(const auto &parts : cases) {
    SCOPED_TRACE(::testing::PrintToString(parts));
    const auto before = protocol_errors.load();
    const auto result = exchange_request(port, chunked + parts.front(), {parts.begin() + 1, parts.end()});
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, "HTTP/1.1 400 Bad Request\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    EXPECT_EQ(dispatched.load(), 0u);
    EXPECT_EQ(protocol_errors.load(), before + 1);
  }
}

TEST_F(RequestFramingTest, AcceptsFragmentedChunkExtensionsAndTerminator) {
  const auto chunked = prefix + "Transfer-Encoding: chunked\r\n\r\n";
  const auto result = exchange_request(port, chunked, {"5;long-extension=\"", "example\"\r", "\nhe",
                                                       "llo\r", "\n0;complete\r\n\r\n" + next});
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(result.response, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhelloHTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
  EXPECT_EQ(dispatched.load(), 2u);
}

TEST_F(RequestFramingTest, FragmentedAndOversizedTrailers) {
  {
    SCOPED_TRACE("fragmented trailers followed by a pipelined request");
    const auto before = dispatched.load();
    const auto result = exchange_request(port, prefix + "Transfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n",
                                         {"X-Trailer: partial", " value\r\nOther: yes\r\n", "\r", "\n" + next});
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhelloHTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
    EXPECT_EQ(dispatched.load(), before + 2);
  }
  for(const auto &trailer : {std::string("not-a-field\r\n"), std::string("Bad Name: value\r\n"), std::string(" Folded: value\r\n"), std::string("X-Large: ") + std::string(1024, 'a') + "\r\n"}) {
    SCOPED_TRACE(::testing::PrintToString(trailer));
    const auto before = dispatched.load();
    const auto result = exchange_request(port, prefix + "Transfer-Encoding: chunked\r\n\r\n0\r\n" + trailer + "\r\n" + next);
    EXPECT_FALSE(result.timed_out);
    EXPECT_TRUE(result.response.starts_with("HTTP/1.1 400 ")) << result.response;
    EXPECT_EQ(dispatched.load(), before);
  }

  {
    SCOPED_TRACE("cumulative request trailer limit");
    std::string many_trailers;
    for(unsigned i = 0; i < 8; ++i)
      many_trailers += "X-Trailer: " + std::string(128, 'a') + "\r\n";
    const auto before = dispatched.load();
    const auto result = exchange_request(port, prefix + "Transfer-Encoding: chunked\r\n\r\n0\r\n", {many_trailers + "\r\n" + next});
    EXPECT_FALSE(result.timed_out);
    EXPECT_TRUE(result.response.starts_with("HTTP/1.1 400 ")) << result.response;
    EXPECT_EQ(dispatched.load(), before);
  }
}

TEST_F(RequestFramingTest, OversizedBodyReturns413) {
  // A syntactically valid size beyond the configured limit remains a 413.
  const auto oversized = exchange_request(port, prefix + "Content-Length: 1025\r\n\r\n");
  EXPECT_FALSE(oversized.timed_out);
  EXPECT_TRUE(oversized.response.starts_with("HTTP/1.1 413 ")) << oversized.response;
  EXPECT_EQ(size_errors.load(), 1u);

  const std::string max_hex((std::numeric_limits<std::size_t>::digits + 3) / 4, 'f');
  const auto chunked = "Transfer-Encoding: chunked\r\n\r\n";
  const std::vector<std::string> cases = {"Content-Length: 1025\r\n\r\nhello", std::string(chunked) + "401\r\n",
                                          std::string(chunked) + "1\r\na\r\n400\r\n",
                                          std::string(chunked) + "1\r\na\r\n" + max_hex + "\r\n"};
  for(const auto &framing : cases) {
    SCOPED_TRACE(::testing::PrintToString(framing));
    const auto before = size_errors.load();
    const auto result = exchange_request(port, prefix + framing + next);
    EXPECT_FALSE(result.timed_out);
    EXPECT_EQ(result.response, "HTTP/1.1 413 Payload Too Large\r\nConnection: close\r\nContent-Length: 0\r\n\r\n");
    EXPECT_EQ(dispatched.load(), 0u);
    EXPECT_EQ(size_errors.load(), before + 1);
  }
}

TEST(ServerStartTest, InvalidAddressThrows) {
  Server<HTTP> server;
  server.config.address = "localhost";
  server.config.port = 0;
  EXPECT_THROW(server.start(), system_error);
}

TEST(ServerStartTest, CanRetryAfterBindFailure) {
  io_context context;
  asio::ip::tcp::acceptor occupied(context, {asio::ip::address_v4::loopback(), 0});
  test::LoopbackServer fixture;
  fixture.server.config.port = occupied.local_endpoint().port();
  fixture.server.router.get("/next", [](auto response, auto) { response->write("next"); });
  EXPECT_THROW(fixture.server.start(), system_error);
  occupied.close();

  ASSERT_NO_THROW(fixture.start());
  EXPECT_EQ(fixture.port, fixture.server.config.port);
  const auto result = exchange_request(fixture.port, "GET /next HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
  EXPECT_FALSE(result.timed_out);
  EXPECT_EQ(result.response, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext");
}

TEST(AcceptBackoffTest, StopsPendingRetryAndAllowsRetryAfterRestart) {
  class TestServer : public Server<HTTP> {
  public:
    using Server<HTTP>::accept_after_delay;
    unsigned accept_count = 0;

  private:
    void accept() override { ++accept_count; }
  };

  TestServer server;
  server.config.address = "127.0.0.1";
  server.config.port = 0;
  server.io_service = std::make_shared<io_context>();
  server.start();
  ASSERT_EQ(server.accept_count, 1u);
  server.accept_after_delay();
  EXPECT_EQ(server.accept_count, 1u);
  server.stop();
  EXPECT_EQ(server.io_service->poll(), 1u);
  EXPECT_EQ(server.accept_count, 1u);

  restart(*server.io_service);
  server.start();
  ASSERT_EQ(server.accept_count, 2u);
  server.accept_after_delay();
  server.accept_after_delay();
  EXPECT_EQ(server.io_service->run(), 1u);
  EXPECT_EQ(server.accept_count, 3u);
}
