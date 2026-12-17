#include <gtest/gtest.h>
#include <litehttpcpp/client_http.hpp>
#include <litehttpcpp/server_http.hpp>
#include <chrono>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>

using namespace litehttp;

namespace {
  constexpr auto max_streambuf_size = (std::numeric_limits<std::size_t>::max)();

  void expect_test_headers(const CaseInsensitiveMultimap &headers) {
    for(const auto &[name, expected] : {std::pair{"TestHeader", "test"},
                                       std::pair{"TestHeader2", "test2"},
                                       std::pair{"testheader", "test"},
                                       std::pair{"testheader2", "test2"}}) {
      SCOPED_TRACE(name);
      const auto field = headers.find(name);
      ASSERT_NE(field, headers.end());
      EXPECT_EQ(field->second, expected);
    }

    const auto [first, last] = headers.equal_range("testheader3");
    EXPECT_NE(last, headers.end());
    ASSERT_EQ(std::distance(first, last), 2);
    const auto second = std::next(first);
    EXPECT_TRUE((first->second == "test3a" && second->second == "test3b") ||
                (first->second == "test3b" && second->second == "test3a"));
  }
}

TEST(ParseTest, CaseInsensitiveHelpers) {
  EXPECT_TRUE(case_insensitive_equal("Test", "tesT"));
  EXPECT_TRUE(case_insensitive_equal("tesT", "test"));
  EXPECT_FALSE(case_insensitive_equal("test", "tseT"));
  CaseInsensitiveEqual equal;
  EXPECT_TRUE(equal("Test", "tesT"));
  EXPECT_TRUE(equal("tesT", "test"));
  EXPECT_FALSE(equal("test", "tset"));
  CaseInsensitiveHash hash;
  EXPECT_EQ(hash("Test"), hash("tesT"));
  EXPECT_EQ(hash("tesT"), hash("test"));
  EXPECT_NE(hash("test"), hash("tset"));
}

TEST(ParseTest, CaseInsensitiveHashWithHighBitBytes) {
  const std::string upper = "HEADER\x80\xff";
  const std::string lower = "header\x80\xff";
  EXPECT_TRUE(CaseInsensitiveEqual{}(upper, lower));
  EXPECT_EQ(CaseInsensitiveHash{}(upper), CaseInsensitiveHash{}(lower));
  const CaseInsensitiveMultimap headers{{upper, "value"}};
  EXPECT_TRUE(headers.contains(lower));
}

TEST(ParseTest, ChunkSize) {
  for(const auto &[line, expected] : {std::pair{"0\r", 0u}, {"a\r", 10u}, {"FF\r", 255u},
                                      {"10;ext=1\r", 16u}, {"5 \t; flag; key = \"a;b\\\"c\"\r", 5u}}) {
    SCOPED_TRACE(::testing::PrintToString(line));
    EXPECT_EQ(HttpHeader::parse_chunk_size(line), expected);
  }

  const std::string max_hex((std::numeric_limits<std::size_t>::digits + 3) / 4, 'F');
  EXPECT_EQ(HttpHeader::parse_chunk_size(max_hex + "\r"), max_streambuf_size);
  const std::string overflow = max_hex + "0\r";
  for(const auto line : std::initializer_list<std::string_view>{
          "", "\r", "5", " 5\r", "5 \r", "+5\r", "-1\r", "0x5\r", "5junk\r", overflow,
          "5;\r", "5;ext=\r", "5;name=\"unterminated\r", "5;ext=\"bad\rvalue\"\r",
          "5;ext=\"bad\nvalue\"\r", std::string_view("5;ext=\"a\0b\"\r", 12)}) {
    SCOPED_TRACE(::testing::PrintToString(line));
    EXPECT_EQ(HttpHeader::parse_chunk_size(line), std::nullopt);
  }
}

TEST(ParseTest, TransferEncoding) {
  using Encoding = HttpHeader::TransferEncoding;
  const auto parse = [](std::initializer_list<CaseInsensitiveMultimap::value_type> headers) {
    return HttpHeader::parse_transfer_encoding(CaseInsensitiveMultimap(headers));
  };
  EXPECT_EQ(parse({}), Encoding::None);
  EXPECT_EQ(parse({{"Transfer-Encoding", " \tCHUNKED \t"}}), Encoding::Chunked);
  EXPECT_EQ(parse({{"Transfer-Encoding", "gzip"}, {"transfer-encoding", "chunked"}}), Encoding::Unsupported);
  EXPECT_EQ(parse({{"Transfer-Encoding", "custom; option=\"a,b\", chunked"}}), Encoding::Unsupported);
  EXPECT_EQ(parse({{"Transfer-Encoding", "chunked"}, {"transfer-encoding", "CHUNKED"}}), Encoding::Invalid);
  EXPECT_EQ(parse({{"Transfer-Encoding", "chunked;option=1"}}), Encoding::Invalid);
  EXPECT_EQ(parse({{"Transfer-Encoding", "chunked,"}}), Encoding::Invalid);
}

TEST(ParseTest, PercentEncoding) {
  const auto decoded = "testing æøå !#$&'()*+,/:;=?@[]123-._~\r\n";
  const auto encoded = "testing%20%C3%A6%C3%B8%C3%A5%20%21%23%24%26%27%28%29%2A%2B%2C%2F%3A%3B%3D%3F%40%5B%5D123-._~%0D%0A";
  EXPECT_EQ(Percent::encode(decoded), encoded);
  EXPECT_EQ(Percent::decode(encoded), decoded);
  EXPECT_EQ(Percent::decode(Percent::encode(decoded)), decoded);

  std::string bytes;
  for(unsigned byte = 0; byte < 256; ++byte)
    bytes.push_back(static_cast<char>(byte));
  EXPECT_EQ(Percent::decode(Percent::encode(bytes)), bytes);
}

TEST(ParseTest, PercentDecodingPreservesMalformedEscapes) {
  for(const auto raw : {"%", "%a", "%GG", "%1g", "%g1", "%-1", "% 1", "%0x"}) {
    SCOPED_TRACE(raw);
    EXPECT_EQ(Percent::decode(raw), raw);
  }
  EXPECT_EQ(Percent::decode("bad%+1%2b%41"), "bad% 1+A");
  EXPECT_EQ(Percent::decode("%%4a%00%FF"), std::string("%J\0\xff", 4));
  EXPECT_EQ(QueryString::parse("q=%GG+%2B"), (CaseInsensitiveMultimap{{"q", "%GG +"}}));
}

TEST(ParseTest, ParsesBoundedStringViews) {
  const std::string_view encoded = "%00%2B";
  EXPECT_EQ(Percent::decode(encoded.substr(0, 3)), std::string(1, '\0'));
  EXPECT_EQ(Percent::decode(encoded.substr(3, 2)), "%2");
  EXPECT_TRUE(Percent::decode(std::string_view{}).empty());

  std::string query = "flag&&=ignored&name=a=b&name=%00suffix";
  const auto fields = QueryString::parse(std::string_view(query).substr(0, query.size() - 6));
  query.assign(query.size(), 'x');
  EXPECT_EQ(fields, (CaseInsensitiveMultimap{{"flag", ""}, {"name", "a=b"}, {"name", std::string(1, '\0')}}));

  using Attributes = HttpHeader::FieldValue::SemicolonSeparatedAttributes;
  const std::string_view attributes = "filename=hello%20world; ignored=value";
  EXPECT_EQ(Attributes::parse(attributes.substr(0, attributes.find(';'))),
            (CaseInsensitiveMultimap{{"filename", "hello world"}}));
  EXPECT_TRUE(CaseInsensitiveEqual{}(std::string_view("cLoSe,suffix", 5), "close"));
}

TEST(ParseTest, QueryString) {
  const CaseInsensitiveMultimap fields = {{"test1", "æøå"}, {"test2", "!#$&'()*+,/:;=?@[]"}};
  const auto query_string1 = "test1=%C3%A6%C3%B8%C3%A5&test2=%21%23%24%26%27%28%29%2A%2B%2C%2F%3A%3B%3D%3F%40%5B%5D";
  const auto query_string2 = "test2=%21%23%24%26%27%28%29%2A%2B%2C%2F%3A%3B%3D%3F%40%5B%5D&test1=%C3%A6%C3%B8%C3%A5";
  const auto serialized = QueryString::create(fields);
  EXPECT_TRUE(serialized == query_string1 || serialized == query_string2) << serialized;
  EXPECT_EQ(QueryString::parse(query_string1), fields);
  EXPECT_EQ(QueryString::parse(query_string2), fields);

  Server<HTTP>::Request request(max_streambuf_size, nullptr);
  for(const auto query : {"", "=", "=test"}) {
    SCOPED_TRACE(query);
    request.query_string = query;
    EXPECT_TRUE(request.parse_query_string().empty());
  }
  request.query_string = "a=1%202%20%203&b=3+4&c&d=æ%25ø%26å%3F";
  const auto queries = request.parse_query_string();
  for(const auto &[key, expected] : {std::pair{"a", "1 2  3"}, std::pair{"b", "3 4"},
                                     std::pair{"c", ""}, std::pair{"d", "æ%ø&å?"}}) {
    SCOPED_TRACE(key);
    const auto [first, last] = queries.equal_range(key);
    ASSERT_NE(first, last);
    EXPECT_EQ(first->second, expected);
  }
}

TEST(ParseTest, EmptyRequestContentReadsAsEofWithoutBodyBuffer) {
  Server<HTTP>::Request request(max_streambuf_size, nullptr);
  auto &content = request.content;
  EXPECT_TRUE(content.good());
  ASSERT_NE(content.rdbuf(), nullptr);
  EXPECT_EQ(content.size(), 0u);
  EXPECT_TRUE(content.string().empty());
  EXPECT_EQ(content.peek(), std::char_traits<char>::eof());
  EXPECT_TRUE(content.eof());
  EXPECT_FALSE(content.bad());
  EXPECT_FALSE(content.streambuf.has_value());
}

TEST(ParseTest, RequestMessage) {
  io_context io;
  Server<HTTP> server;
  Server<HTTP>::Session session(max_streambuf_size, server.create_connection(io));
  auto &request = *session.request;
  std::ostream stream(&request.content.body_buffer());
  stream << "GET /test/ HTTP/1.1\r\n";
  stream << "TestHeader: test\r\n";
  stream << "TestHeader2:test2\r\n";
  stream << "TestHeader3:test3a\r\n";
  stream << "TestHeader3:test3b\r\n";
  stream << "\r\n";

  ASSERT_TRUE(RequestMessage::parse(request.content, request.method, request.path,
                                    request.query_string, request.http_version, request.header));
  EXPECT_EQ(request.method, "GET");
  EXPECT_EQ(request.path, "/test/");
  EXPECT_EQ(request.http_version, "1.1");
  EXPECT_EQ(request.header.size(), 4u);
  expect_test_headers(request.header);
}

TEST(ParseTest, RequestHttpVersion) {
  for(const auto ending : {"\r\n", "\n"}) {
    SCOPED_TRACE(::testing::PrintToString(ending));
    for(const auto &[wire_version, valid] : {std::pair{"1.0", true}, {"1.1", true}, {"2.0", true}, {"", false},
                                              {"1", false}, {"1.", false}, {"1.a", false}, {"a.1", false},
                                              {"11.1", false}, {"1x1", false}, {"1.1 ", false}}) {
      SCOPED_TRACE(::testing::PrintToString(wire_version));
      std::istringstream stream(std::string("GET / HTTP/") + wire_version + ending + "Host: localhost" + ending + ending);
      std::string method, path, query, version;
      CaseInsensitiveMultimap header;
      const bool expected = valid && std::string_view(ending) == "\r\n";
      EXPECT_EQ(RequestMessage::parse(stream, method, path, query, version, header), expected);
      if(expected) {
        EXPECT_EQ(version, wire_version);
        EXPECT_EQ(header.count("Host"), 1u);
      }
    }
  }
}

TEST(ParseTest, ResponseNoContent) {
  using Response = Server<HTTP>::Response;
  auto expect_wire = [](auto write_response, const std::string &expected) {
    Response response(Response::PassKey{}, nullptr, 0);
    write_response(response);
    std::istream stream(response.streambuf.get());
    const std::string wire{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    EXPECT_EQ(wire, expected);
  };

  // Check the entire serialized message, including the absence of body bytes.
  for(bool explicit_framing : {false, true}) {
    SCOPED_TRACE(explicit_framing);
    CaseInsensitiveMultimap headers;
    std::string expected = "HTTP/1.1 204 No Content\r\n";
    if(explicit_framing) {
      headers = {{"content-LENGTH", "123"}, {"Content-Length", "0"},
                 {"TRANSFER-encoding", "chunked"}, {"ETag", "\"revision-1\""}};
      expected += "ETag: \"revision-1\"\r\n";
    }
    expected += "\r\n";

    expect_wire([&](Response &response) {
      response.write(StatusCode::success_no_content, headers);
    }, expected);
    expect_wire([&](Response &response) {
      response.write(StatusCode::success_no_content, "must not be sent", headers);
    }, expected);
    expect_wire([&](Response &response) {
      std::stringstream content("must not be sent");
      content.seekg(4);
      response.write(StatusCode::success_no_content, content, headers);
      EXPECT_EQ(content.tellg(), std::streampos(4));
    }, expected);
  }

  // Ordinary responses must retain their existing framing and content.
  expect_wire([](Response &response) {
    response.write(StatusCode::success_ok);
  }, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  expect_wire([](Response &response) {
    response.write(StatusCode::success_ok, "hello");
  }, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello");
  expect_wire([](Response &response) {
    std::stringstream content("hello");
    response.write(StatusCode::success_ok, content);
  }, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhello");
}

TEST(ParseTest, ResponseHeaders) {
  using Response = Server<HTTP>::Response;
  const auto check = [](const CaseInsensitiveMultimap &headers, bool automatic_length, StatusCode status = StatusCode::success_ok) {
    SCOPED_TRACE(::testing::PrintToString(headers));
    Response response(Response::PassKey{}, nullptr, 0);
    response.write(status, "hello", headers);
    std::istream stream(response.streambuf.get());
    std::string version, code;
    CaseInsensitiveMultimap actual;
    ASSERT_TRUE(ResponseMessage::parse(stream, version, code, actual));
    CaseInsensitiveMultimap expected;
    for(const auto &[name, value] : headers)
      expected.emplace(name, detail::trim_http_whitespace(value));
    if(status == StatusCode::success_no_content) {
      expected.erase("Content-Length");
      expected.erase("Transfer-Encoding");
    }
    else if(automatic_length)
      expected.emplace("Content-Length", "5");
    EXPECT_EQ(actual, expected);
    const std::string body{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    EXPECT_EQ(body, status == StatusCode::success_no_content ? "" : "hello");
  };
  check({{"cOnTeNt-LeNgTh", "5"}, {"ETag", "revision-1"}}, false);
  check({{"TRANSFER-Encoding", "CHUNKED"}}, false);
  check({{"Transfer-Encoding", "\tCHUNKED \t"}}, false);
  check({{"Transfer-Encoding", "gzip"}}, true);
  check({{"CONTENT-Type", "TEXT/EVENT-STREAM"}}, false);
  check({{"Content-Type", "\ttext/event-stream \t; charset=utf-8"}}, false);
  check({{"Content-Type", "text/plain"}}, true);
  // A matching value must survive a later duplicate.
  check({{"Transfer-Encoding", "chunked"}, {"Transfer-Encoding", "gzip"}}, false);
  check({{"Content-Type", "text/event-stream"}, {"Content-Type", "text/plain"}}, false);
  check({{"Transfer-Encoding", "gzip"}, {"Content-Type", "text/plain"}, {"ETag", "revision-1"}}, false, StatusCode::success_no_content);

  std::stringstream empty_header;
  EXPECT_TRUE(HttpHeader::parse(empty_header).empty());
  const CaseInsensitiveMultimap expected = {{"Content-Type", "application/json"}};
  for(const auto wire : {"Content-Type: application/json", "Content-Type: application/json\r",
                         "Content-Type: application/json\r\n"}) {
    SCOPED_TRACE(::testing::PrintToString(wire));
    std::stringstream header(wire);
    EXPECT_EQ(HttpHeader::parse(header), expected);
  }
}

TEST(ParseTest, ClientResponseHeader) {
  Client<HTTP>::Response response(max_streambuf_size, nullptr);
  std::ostream stream(&response.streambuf);
  stream << "HTTP/1.1 200 OK\r\n";
  stream << "TestHeader: test\r\n";
  stream << "TestHeader2: \t test2 \t\r\n";
  stream << "TestHeader3:test3a\r\n";
  stream << "TestHeader3:test3b\r\n";
  stream << "TestHeader4:\r\n";
  stream << "TestHeader5: \r\n";
  stream << "TestHeader6: \t \r\n";
  stream << "\r\n";

  ASSERT_TRUE(ResponseMessage::parse(response.content, response.http_version, response.status_code, response.header));
  EXPECT_EQ(response.http_version, "1.1");
  EXPECT_EQ(response.status_code, "200 OK");
  EXPECT_EQ(response.header.size(), 7u);
  expect_test_headers(response.header);

  for(const auto name : {"TestHeader4", "TestHeader5", "TestHeader6"}) {
    SCOPED_TRACE(name);
    const auto field = response.header.find(name);
    ASSERT_NE(field, response.header.end());
    EXPECT_TRUE(field->second.empty());
  }
}

TEST(ParseTest, ClientHostPortParsing) {
  struct HostPortCase {
    const char *input;
    const char *host;
    unsigned short port;
  };
  for(const auto &test_case : {HostPortCase{"test.org", "test.org", 80},
                               HostPortCase{"test.org:8080", "test.org", 8080},
                               HostPortCase{"test.org:test", "test.org", 80},
                               HostPortCase{"[::1]", "::1", 80},
                               HostPortCase{"[::1]:8080", "::1", 8080}}) {
    SCOPED_TRACE(test_case.input);
    Client<HTTP> client(test_case.input);
    EXPECT_EQ(client.host, test_case.host);
    EXPECT_EQ(client.port, test_case.port);
  }
}

TEST(ParseTest, ClientRequestHeaderWithIPv6Host) {
  struct RequestClient : Client<HTTP> {
    using Client<HTTP>::Client;
    using Client<HTTP>::create_request_header;
  };
  const auto serialize = [](const RequestClient &client) {
    const auto request = client.create_request_header("GET", "/", {});
    const auto bytes = request->data();
    return std::string(asio::buffers_begin(bytes), asio::buffers_end(bytes));
  };

  const RequestClient default_port("[::1]");
  EXPECT_EQ(serialize(default_port), "GET / HTTP/1.1\r\nHost: [::1]\r\n");

  RequestClient custom_port("[::1]:8080");
  EXPECT_EQ(serialize(custom_port), "GET / HTTP/1.1\r\nHost: [::1]:8080\r\n");
  custom_port.config.proxy_server = "proxy.test:3128";
  EXPECT_EQ(serialize(custom_port), "GET http://[::1]:8080/ HTTP/1.1\r\nHost: [::1]:8080\r\n");
}

TEST(ParseTest, HeaderEndMatchAcrossReads) {
  using Iterator = asio::buffers_iterator<const_buffer>;
  constexpr std::string_view header = "X-Test: value";
  for(std::string_view delimiter : {"\r\n\r\n", "\n\n"}) {
    SCOPED_TRACE(::testing::PrintToString(delimiter));
    const auto input = std::string(header) + std::string(delimiter) + "body";
    const const_buffer buffer(input.data(), input.size());
    const auto begin = Iterator::begin(buffer);
    const auto end = Iterator::end(buffer);
    const auto delimiter_begin = begin + static_cast<std::ptrdiff_t>(header.size());
    const auto delimiter_end = delimiter_begin + static_cast<std::ptrdiff_t>(delimiter.size());

    for(auto split = delimiter_begin; split <= delimiter_end; ++split) {
      SCOPED_TRACE(split - delimiter_begin);
      HeaderEndMatch match;
      const auto [resume, complete] = match(begin, split);
      ASSERT_EQ(resume, split);
      EXPECT_EQ(complete, split == delimiter_end);
      if(!complete) {
        const auto [body, found] = match(resume, end);
        EXPECT_TRUE(found);
        EXPECT_EQ(body, delimiter_end);
      }
    }
  }
}

TEST(ParseTest, HeaderEndMatchResetsOnOrdinaryText) {
  using Iterator = asio::buffers_iterator<const_buffer>;
  constexpr std::string_view partial = "X-First: one\r\n\r";
  constexpr std::string_view rest = "X-Second: two\r\n\r\n";
  const auto input = std::string(partial) + std::string(rest) + "body";
  const const_buffer buffer(input.data(), input.size());
  const auto begin = Iterator::begin(buffer);
  const auto split = begin + static_cast<std::ptrdiff_t>(partial.size());
  HeaderEndMatch match;
  const auto [resume, complete] = match(begin, split);
  ASSERT_FALSE(complete);
  ASSERT_EQ(resume, split);
  const auto [body, found] = match(resume, Iterator::end(buffer));
  EXPECT_TRUE(found);
  EXPECT_EQ(body - begin, static_cast<std::ptrdiff_t>(partial.size() + rest.size()));
}

TEST(ParseTest, SemicolonSeparatedAttributes) {
  const auto check = [](std::initializer_list<const char *> inputs, const CaseInsensitiveMultimap &expected) {
    for(const auto input : inputs) {
      SCOPED_TRACE(input);
      EXPECT_EQ(HttpHeader::FieldValue::SemicolonSeparatedAttributes::parse(input), expected);
    }
  };

  check({""}, {});
  check({"a"}, {{"a", ""}});
  check({"a; b", "a;b"}, {{"a", ""}, {"b", ""}});
  check({"a; b=c", "a;b=c"}, {{"a", ""}, {"b", "c"}});
  check({"form-data"}, {{"form-data", ""}});
  check({"form-data; test"}, {{"form-data", ""}, {"test", ""}});
  check({"form-data; name=\"file\"", "form-data; name=file"}, {{"form-data", ""}, {"name", "file"}});
  check({"form-data; name=\"file\"; filename=\"filename.png\"",
         "form-data;name=\"file\";filename=\"filename.png\"",
         "form-data; name=file; filename=filename.png",
         "form-data;name=file;filename=filename.png"},
        {{"form-data", ""}, {"name", "file"}, {"filename", "filename.png"}});
  check({"form-data; name=\"fi le\"; filename=\"file name.png\"",
         "form-data; name=\"fi%20le\"; filename=\"file%20name.png\"",
         "form-data; name=fi le; filename=file name.png",
         "form-data; name=fi%20le; filename=file%20name.png"},
        {{"form-data", ""}, {"name", "fi le"}, {"filename", "file name.png"}});
}

TEST(ParseTest, HttpDate) {
  using namespace std::chrono;
  constexpr auto year_boundary = sys_days{2025y / January / 1};
  EXPECT_EQ(Date::to_string(year_boundary - 100ms), "Tue, 31 Dec 2024 23:59:59 GMT");
  EXPECT_EQ(Date::to_string(year_boundary + 100ms), "Wed, 01 Jan 2025 00:00:00 GMT");
  EXPECT_EQ(Date::to_string(year_boundary + 900ms), "Wed, 01 Jan 2025 00:00:00 GMT");
}
