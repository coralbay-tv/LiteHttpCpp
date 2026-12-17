#include <gtest/gtest.h>
#include <litehttpcpp/client_http.hpp>
#include <functional>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using namespace litehttp;
using HttpClient = Client<HTTP>;

struct ResponseCase {
  std::string name, method;
  std::vector<std::string> fragments;
  std::string status, body;
  bool retire_connection = false;
  bool missing_final = false;
  bool invalid_framing = false;
  bool size_error = false;
  bool streamed = false;
};

void run_case(const ResponseCase &test, bool stream_request) {
  SCOPED_TRACE(test.name);
  SCOPED_TRACE(stream_request ? "stream request" : "string request");
  auto context = std::make_shared<io_context>();
  asio::ip::tcp::acceptor acceptor(*context, {asio::ip::address_v4::loopback(), 0});
  HTTP first_socket(*context), second_socket(*context);
  asio::streambuf first_request, second_request;
  asio::steady_timer deadline(*context, std::chrono::seconds(1));
  asio::steady_timer fragment_delay(*context);
  HttpClient client("127.0.0.1:" + std::to_string(acceptor.local_endpoint().port()));
  client.io_service = context;
  client.config.max_response_streambuf_size = 1024;
  unsigned first_callbacks = 0, second_callbacks = 0;
  std::string received_body;
  bool final_fragment_started = false;
  auto finish = [&] {
    deadline.cancel();
    fragment_delay.cancel();
    error_code ignored;
    first_socket.close(ignored);
    second_socket.close(ignored);
    acceptor.close(ignored);
    context->stop();
  };
  deadline.async_wait([&](const error_code &ec) {
    if(!ec) {
      ADD_FAILURE() << "Timed out waiting for response completion or connection reuse";
      finish();
    }
  });

  const std::string next_response = "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nnext";
  auto serve_next = [&](HTTP &socket) {
    asio::async_read_until(socket, second_request, "\r\n\r\n", [&, socket_ptr = &socket](const error_code &ec, std::size_t) {
      if(ec)
        return;
      asio::async_write(*socket_ptr, asio::buffer(next_response), [](const error_code &, std::size_t) {});
    });
  };
  std::function<void(std::size_t)> send_fragment;
  send_fragment = [&](std::size_t index) {
    if(index + 1 == test.fragments.size())
      final_fragment_started = true;
    asio::async_write(first_socket, asio::buffer(test.fragments[index]), [&, index](const error_code &ec, std::size_t) {
      if(ec)
        return;
      if(index + 1 < test.fragments.size()) {
        fragment_delay.expires_after(std::chrono::milliseconds(10));
        fragment_delay.async_wait([&, index](const error_code &ec) {
          if(!ec)
            send_fragment(index + 1);
        });
      }
      else if(test.missing_final) {
        error_code ignored;
        first_socket.close(ignored);
        acceptor.async_accept(second_socket, [&](const error_code &ec) {
          if(!ec) {
            ADD_FAILURE() << "Request was replayed after an informational response";
            finish();
          }
        });
      }
      else if(test.retire_connection) {
        // Keep the original socket open: completion must not depend on EOF.
        acceptor.async_accept(second_socket, [&](const error_code &ec) {
          if(!ec)
            serve_next(second_socket);
        });
      }
      else
        serve_next(first_socket);
    });
  };
  acceptor.async_accept(first_socket, [&](const error_code &ec) {
    if(ec)
      return;
    asio::async_read_until(first_socket, first_request, "\r\n\r\n", [&](const error_code &ec, std::size_t) {
      if(!ec) {
        std::istream request(&first_request);
        std::string request_line;
        std::getline(request, request_line);
        EXPECT_EQ(request_line, test.method + " /first HTTP/1.1\r");
        send_fragment(0);
      }
    });
  });

  auto on_response = [&](std::shared_ptr<HttpClient::Response> response, const error_code &ec) {
    ++first_callbacks;
    if(test.missing_final) {
      EXPECT_TRUE(static_cast<bool>(ec)) << "Connection closed without a final response";
      finish();
      return;
    }
    if(!response) {
      ADD_FAILURE() << "Missing response: " << ec.message();
      finish();
      return;
    }
    if(!ec && !response->content.end) {
      EXPECT_TRUE(test.streamed);
      received_body += response->content.string();
      return;
    }
    if(test.invalid_framing) {
      EXPECT_EQ(ec, make_error_code::make_error_code(test.size_error ? errc::message_size : errc::protocol_error));
      EXPECT_EQ(response->content.size(), 0u) << "Invalid response content was exposed";
    }
    else {
      EXPECT_FALSE(ec) << ec.message();
      EXPECT_TRUE(final_fragment_started);
      EXPECT_EQ(response->status_code, test.status);
      EXPECT_EQ(received_body + response->content.string(), test.body);
      EXPECT_TRUE(response->content.end);
      EXPECT_EQ(response->header.count("X-Interim"), 0u);
      EXPECT_EQ(response->header.count("X-Final"), 1u);
      EXPECT_EQ(response->header.count("X-Trailer"), 0u);
    }
    if(ec && !test.invalid_framing) {
      finish();
      return;
    }
    client.request("GET", "/next", [&](auto next, const error_code &next_ec) {
      ++second_callbacks;
      finish();
      EXPECT_FALSE(next_ec) << next_ec.message();
      ASSERT_NE(next, nullptr);
      EXPECT_EQ(next->status_code, "200 OK");
      EXPECT_EQ(next->content.string(), "next");
    });
  };
  std::stringstream request_content;
  const CaseInsensitiveMultimap headers = test.status == "101 Switching Protocols" ?
                                             CaseInsensitiveMultimap{{"Connection", "Upgrade"}, {"Upgrade", "example"}} : CaseInsensitiveMultimap{};
  {
    std::string method_buffer = test.method + "suffix";
    const std::string_view method(method_buffer.data(), test.method.size());
    const std::string_view path("/first/suffix", 6);
    if(stream_request)
      client.request(method, path, request_content, headers, std::move(on_response));
    else
      client.request(method, path, std::string_view{}, headers, std::move(on_response));
    // Response framing still needs to recognize HEAD after request() returns.
    method_buffer.replace(0, test.method.size(), test.method.size(), 'X');
  }
  try {
    context->run();
  }
  catch(const std::exception &error) {
    ADD_FAILURE() << "Exception escaped the I/O handler: " << error.what();
    finish();
  }
  EXPECT_EQ(first_callbacks, test.streamed ? 2u : 1u);
  EXPECT_EQ(second_callbacks, test.missing_final ? 0u : 1u);
}

TEST(ClientResponseTest, HandlesWireCases) {
  const std::string ok = "HTTP/1.1 200 OK\r\nX-Final: yes\r\nContent-Length: 5\r\n\r\nhello";
  const std::string interim = "HTTP/1.1 100 Continue\r\nX-Interim: yes\r\n\r\n";
  const std::string hints = "HTTP/1.1 103 Early Hints\r\nX-Interim: hints\r\nLink: </style.css>; rel=preload\r\n\r\n";
  std::vector<ResponseCase> cases = {
      {"ordinary GET", "GET", {ok}, "200 OK", "hello"},
      {"HEAD with length", "HEAD", {"HTTP/1.1 200 OK\r\nX-Final: yes\r\nContent-Length: 1234\r\n\r\n"}, "200 OK", ""},
      {"HEAD with transfer coding", "HEAD", {"HTTP/1.1 200 OK\r\nX-Final: yes\r\nTransfer-Encoding: chunked\r\n\r\n"}, "200 OK", ""},
      {"HEAD without framing", "HEAD", {"HTTP/1.1 200 OK\r\nX-Final: yes\r\n\r\n"}, "200 OK", ""},
      {"304 with length", "GET", {"HTTP/1.1 304 Not Modified\r\nX-Final: yes\r\nContent-Length: 1234\r\n\r\n"}, "304 Not Modified", ""},
      {"304 with transfer coding", "GET", {"HTTP/1.1 304 Not Modified\r\nX-Final: yes\r\nTransfer-Encoding: chunked\r\n\r\n"}, "304 Not Modified", ""},
      {"304 without framing", "GET", {"HTTP/1.1 304 Not Modified\r\nX-Final: yes\r\n\r\n"}, "304 Not Modified", ""},
      {"coalesced 100 and final", "GET", {interim + ok}, "200 OK", "hello"},
      {"fragmented 103 and final", "GET", {hints, ok.substr(0, 17), ok.substr(17)}, "200 OK", "hello"},
      {"multiple informational responses", "GET", {interim + "HTTP/1.1 102 Processing\r\n\r\n" + hints + ok}, "200 OK", "hello"},
      {"HEAD after informational response", "HEAD", {hints + "HTTP/1.1 200 OK\r\nX-Final: yes\r\nContent-Length: 1234\r\n\r\n"}, "200 OK", ""},
      {"304 after informational response", "GET", {interim, "HTTP/1.1 304 Not Modified\r\nX-Final: yes\r\nContent-Length: 1234\r\n\r\n"}, "304 Not Modified", ""},
      {"HEAD with Connection close", "HEAD", {"HTTP/1.1 200 OK\r\nX-Final: yes\r\nConnection: close\r\n\r\n"}, "200 OK", "", true},
      {"HEAD with Connection tokens", "HEAD", {"HTTP/1.1 200 OK\r\nX-Final: yes\r\nConnection: keep-alive, Close \t\r\n\r\n"}, "200 OK", "", true},
      {"HTTP/1.0 HEAD", "HEAD", {"HTTP/1.0 200 OK\r\nX-Final: yes\r\n\r\n"}, "200 OK", "", true},
      {"304 with Connection close", "GET", {"HTTP/1.1 304 Not Modified\r\nX-Final: yes\r\nConnection: close\r\n\r\n"}, "304 Not Modified", "", true},
      {"204 with Connection close", "GET", {"HTTP/1.1 204 No Content\r\nX-Final: yes\r\nConnection: close\r\n\r\n"}, "204 No Content", "", true},
      {"101 switches protocol", "GET", {"HTTP/1.1 101 Switching Protocols\r\nX-Final: yes\r\nConnection: Upgrade\r\nUpgrade: example\r\n\r\nupgraded bytes"}, "101 Switching Protocols", "", true},
      {"EOF after 100", "POST", {interim}, "", "", false, true},
  };
  const std::string chunked = "HTTP/1.1 200 OK\r\nX-Final: yes\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n";
  cases.push_back({"chunked trailers with Connection close", "GET", {"HTTP/1.1 200 OK\r\nX-Final: yes\r\nConnection: close\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\nX-Trailer: done\r\n\r\n"}, "200 OK", "hello", true});
  cases.push_back({"chunked empty trailers split", "GET", {chunked, "\r", "\n"}, "200 OK", "hello"});
  cases.push_back({"chunked trailers coalesced", "GET", {chunked + "X-Trailer: " + std::string(128, 'a') + "\r\nX-Final: must-not-replace\r\n\r\n"}, "200 OK", "hello"});
  cases.push_back({"chunked trailers fragmented", "GET", {chunked, "X-Trailer: partial", " value\r\nOther: yes\r\n", "\r", "\n"}, "200 OK", "hello"});
  cases.push_back({"chunked framing trailers ignored", "GET", {chunked + "Content-Length: 999\r\nTransfer-Encoding: gzip\r\n\r\n"}, "200 OK", "hello"});
  cases.push_back({"malformed chunked trailer", "GET", {chunked + "not-a-field\r\n\r\n"}, "", "", true, false, true});
  cases.push_back({"invalid trailer field name", "GET", {chunked + "Bad Name: value\r\n\r\n"}, "", "", true, false, true});
  cases.push_back({"truncated trailer", "GET", {chunked, "X-Trailer: unfinished"}, "", "", false, true});
  cases.push_back({"trailer missing final empty line", "GET", {chunked, "X-Trailer: complete\r\n"}, "", "", false, true});
  cases.push_back({"oversized trailer line", "GET", {chunked + "X-Trailer: " + std::string(1024, 'a') + "\r\n\r\n"}, "", "", true, false, true, true});
  std::string many_trailers;
  for(unsigned i = 0; i < 8; ++i)
    many_trailers += "X-Trailer: " + std::string(128, 'a') + "\r\n";
  cases.push_back({"cumulative trailer limit", "GET", {chunked, many_trailers + "\r\n"}, "", "", true, false, true, true});
  const std::vector<std::string> invalid_lengths = {
      "", " \t ", "+5", "-1", "5junk", "5 0", "5\t0", "0x5", "5.0", "five", ",5", "5,", "5,,5", "5, garbage", "5, 0",
      std::to_string((std::numeric_limits<std::size_t>::max)()) + "0"};
  for(const auto &length : invalid_lengths)
    cases.push_back({"invalid length [" + length + "]", "GET", {"HTTP/1.1 200 OK\r\nContent-Length: " + length + "\r\n\r\nhello"}, "", "", true, false, true});
  for(const auto &headers : {"Content-Length: 0\r\nContent-Length: 5\r\n", "Content-Length: 5\r\ncontent-length: 0\r\n", "Content-Length: 5\r\nContent-Length: invalid\r\n", "Content-Length: 5\r\nTransfer-Encoding: chunked\r\n"})
    cases.push_back({"ambiguous response length", "GET", {std::string("HTTP/1.1 200 OK\r\n") + headers + "\r\nhello"}, "", "", true, false, true});
  for(const auto &headers : {"Content-Length: 005 \t\r\n", "Content-Length: 5, 005\r\n", "Content-Length: 5\r\ncontent-length: 005\r\n"})
    cases.push_back({"matching response lengths", "GET", {std::string("HTTP/1.1 200 OK\r\nX-Final: yes\r\n") + headers + "\r\nhello"}, "200 OK", "hello"});
  for(const auto &test : cases)
    for(bool stream_request : {false, true})
      run_case(test, stream_request);
}

TEST(ClientResponseTest, ValidatesChunkFraming) {
  const std::string header = "HTTP/1.1 200 OK\r\nX-Final: yes\r\nTransfer-Encoding: chunked\r\n\r\n";
  const std::string max_hex((std::numeric_limits<std::size_t>::digits + 3) / 4, 'f');
  const std::string large_chunk(600, 'a');
  const std::vector<ResponseCase> cases = {
      {"fragmented extension and terminator", "GET", {header, "5;long-extension=\"", "example\"\r", "\nhe",
                                                       "llo\r", "\n0;complete\r\n\r\n"}, "200 OK", "hello"},
      {"streams individually bounded chunks", "GET", {header + "258\r\n" + large_chunk + "\r\n258\r\n" + large_chunk + "\r\n0\r\n\r\n"},
       "200 OK", large_chunk + large_chunk, false, false, false, false, true},
      {"negative size", "GET", {header + "-1\r\n"}, "", "", true, false, true},
      {"hex prefix", "GET", {header + "0x5\r\n"}, "", "", true, false, true},
      {"trailing garbage", "GET", {header + "5junk\r\n"}, "", "", true, false, true},
      {"bare LF", "GET", {header + "5\n"}, "", "", true, false, true},
      {"unrepresentable size", "GET", {header + max_hex + "0\r\n"}, "", "", true, false, true},
      {"oversized chunk line", "GET", {header, "5;ext=\"" + std::string(1024, 'a') + "\"\r\n"}, "", "", true, false, true, true},
      {"oversized chunk", "GET", {header + "401\r\n"}, "", "", true, false, true, true},
      {"oversized chunk after valid chunk", "GET", {header + "1\r\na\r\n" + max_hex + "\r\n"}, "", "", true, false, true, true},
      {"buffered bad terminator", "GET", {header + "5\r\nhelloXX0\r\n\r\n"}, "", "", true, false, true},
      {"fragmented bad terminator", "GET", {header + "5\r\nhelloX", "\n"}, "", "", true, false, true},
      {"bad terminator after fragmented body", "GET", {header + "5\r\n", "hello\rX"}, "", "", true, false, true},
  };
  for(const auto &test : cases)
    for(bool stream_request : {false, true})
      run_case(test, stream_request);
}

TEST(ClientResponseTest, ValidatesTransferEncoding) {
  const std::string header = "HTTP/1.1 200 OK\r\nX-Final: yes\r\nTransfer-Encoding:";
  for(const auto value : {" CHUNKED", " \t chunked \t"}) {
    const ResponseCase test{value, "GET", {header + value + "\r\n\r\n5\r\nhello\r\n0\r\n\r\n"}, "200 OK", "hello"};
    for(bool stream_request : {false, true})
      run_case(test, stream_request);
  }
  for(const auto value : {" gzip", " gzip, chunked", " chunked, chunked", "",
                         " chunked\r\ntransfer-encoding: CHUNKED"}) {
    const ResponseCase test{value, "GET", {header + value + "\r\nConnection: close\r\n\r\nhello"},
                            "", "", true, false, true};
    for(bool stream_request : {false, true})
      run_case(test, stream_request);
  }
  for(const auto wire : {"HTTP/1.1 200 OK\nTransfer-Encoding:\n\n",
                        "HTTP/1.1 200 OK\r\nTransfer-Encoding : chunked\r\n\r\n",
                        "HTTP/1.1 200 OK\r\nOmitted colon\r\nTransfer-Encoding: chunked\r\n\r\n"}) {
    const ResponseCase test{wire, "GET", {wire}, "", "", true, false, true};
    for(bool stream_request : {false, true})
      run_case(test, stream_request);
  }
}
