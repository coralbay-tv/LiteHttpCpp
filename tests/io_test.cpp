#include "loopback_server.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/client_http.hpp>
#include <litehttpcpp/server_http.hpp>
#include <algorithm>
#include <chrono>
#include <future>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace std;

using HttpServer = litehttp::Server<litehttp::HTTP>;
using HttpClient = litehttp::Client<litehttp::HTTP>;

namespace {
  class IoTest : public ::testing::Test {
  protected:
    litehttp::test::LoopbackServer fixture;
    vector<jthread> work_threads;
    string long_response;
    string endpoint;

    void SetUp() override {
      auto &server = fixture.server;
      server.router.post("/string", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        auto content = request->content.string();
        EXPECT_EQ(content, request->content.string());

        *response << "HTTP/1.1 200 OK\r\nContent-Length: " << content.length() << "\r\n\r\n"
                  << content;

        EXPECT_FALSE(request->remote_endpoint().address().to_string().empty());
        EXPECT_NE(request->remote_endpoint().port(), 0u);
      });

      server.router.post("/string/dup", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        auto content = request->content.string();

        // Send content twice, before it has a chance to be written to the socket.
        *response << "HTTP/1.1 200 OK\r\nContent-Length: " << (content.length() * 2) << "\r\n\r\n"
                  << content;
        response->send();
        *response << content;
        response->send();

        EXPECT_FALSE(request->remote_endpoint().address().to_string().empty());
        EXPECT_NE(request->remote_endpoint().port(), 0u);
      });

      server.router.post("/string2", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        response->write(request->content.string());
      });

      server.router.post("/string3", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        stringstream stream;
        stream << request->content.rdbuf();
        response->write(stream);
      });

      server.router.post("/string4", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        response->write(litehttp::StatusCode::client_error_forbidden, {{"Test1", "test2"}, {"tesT3", "test4"}});
      });

      server.router.get("/info", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        stringstream content_stream;
        content_stream << request->method << " " << request->path << " " << request->http_version << " ";
        const auto parameter = request->header.find("test-parameter");
        ASSERT_NE(parameter, request->header.end());
        content_stream << parameter->second;

        content_stream.seekp(0, ios::end);

        *response << "HTTP/1.1 200 OK\r\nContent-Length: " << content_stream.tellp() << "\r\n\r\n"
                  << content_stream.rdbuf();
      });

      server.router.get("/work", [this](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        work_threads.emplace_back([response] {
          this_thread::sleep_for(chrono::seconds(5));
          response->write("Work done");
        });
      });

      server.router.get("/match/:number", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        auto number = request->params.get("number");
        if(number.empty() || !std::all_of(number.begin(), number.end(), [](unsigned char c) { return c >= '0' && c <= '9'; })) {
          response->write(litehttp::StatusCode::client_error_not_found);
          return;
        }
        *response << "HTTP/1.1 200 OK\r\nContent-Length: " << number.length() << "\r\n\r\n"
                  << number;
      });

      server.router.get("/header", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        const auto first = request->header.find("test1");
        const auto second = request->header.find("test2");
        ASSERT_NE(first, request->header.end());
        ASSERT_NE(second, request->header.end());
        auto content = first->second + second->second;

        *response << "HTTP/1.1 200 OK\r\nContent-Length: " << content.length() << "\r\n\r\n"
                  << content;
      });

      server.router.get("/query_string", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        EXPECT_EQ(request->path, "/query_string");
        EXPECT_EQ(request->query_string, "testing");
        auto queries = request->parse_query_string();
        auto it = queries.find("Testing");
        ASSERT_NE(it, queries.end());
        EXPECT_EQ(it->first, "testing");
        EXPECT_TRUE(it->second.empty());
        response->write(request->query_string);
      });

      server.router.post("/chunked", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        EXPECT_EQ(request->path, "/chunked");

        EXPECT_EQ(request->content.string(), "LiteHttpCpp in\r\n\r\nchunks.");

        response->write("4\r\nLite\r\n7\r\nHttpCpp\r\nE\r\n in\r\n\r\nchunks.\r\n0\r\n\r\n", {{"Transfer-Encoding", "chunked"}});
      });

      server.router.post("/chunked2", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
        EXPECT_EQ(request->path, "/chunked2");

        EXPECT_EQ(request->content.string(), "HelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorld");

        response->write("258\r\nHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorld\r\n0\r\n\r\n", {{"Transfer-Encoding", "chunked"}});
      });

      for(const auto &[path, newline] : {pair{"/event-stream1", "\n"}, pair{"/event-stream2", "\r\n"}}) {
        server.router.get(path, [this, newline](auto response, auto) {
          work_threads.emplace_back([response, newline] {
            response->close_connection_after_response = true;

            auto header_sent = make_shared<promise<litehttp::error_code>>();
            auto header_result = header_sent->get_future();
            response->write({{"Content-Type", "text/event-stream"}});
            response->send([header_sent](const litehttp::error_code &ec) { header_sent->set_value(ec); });
            ASSERT_EQ(header_result.wait_for(chrono::seconds(5)), future_status::ready);
            EXPECT_FALSE(header_result.get());

            *response << "data: 1" << newline << newline;
            auto event_sent = make_shared<promise<litehttp::error_code>>();
            auto event_result = event_sent->get_future();
            response->send([event_sent](const litehttp::error_code &ec) { event_sent->set_value(ec); });
            ASSERT_EQ(event_result.wait_for(chrono::seconds(5)), future_status::ready);
            EXPECT_FALSE(event_result.get());

            *response << "data: 2" << newline << newline;
          });
        });
      }

      server.router.get("/session-close", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        response->close_connection_after_response = true; // Unspecified content length
        response->write("test", {{"Session", "close"}});
      });
      server.router.get("/session-close-without-correct-header", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        response->close_connection_after_response = true; // Unspecified content length
        response->write("test");
      });

      server.router.get("/non-standard-line-endings1", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        *response << "HTTP/1.1 200 OK\r\nname: value\n\n";
      });

      server.router.get("/non-standard-line-endings2", [](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        *response << "HTTP/1.1 200 OK\nname: value\n\n";
      });

      for(int c = 0; c < 1000; ++c)
        long_response += to_string(c);
      server.router.get("/long-response", [this](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> /*request*/) {
        response->write(long_response, {{"name", "value"}});
      });

      fixture.start();
      endpoint = "127.0.0.1:" + to_string(fixture.port);
    }

    void TearDown() override {
      fixture.stop();
      work_threads.clear();
    }
  };
}

TEST(IoScopeRunnerTest, StopWaitsForActiveScopes) {
  litehttp::ScopeRunner scope_runner;
  std::thread cancel_thread;
  {
    EXPECT_EQ(scope_runner.count.load(), 0);
    auto lock = scope_runner.continue_lock();
    EXPECT_TRUE(static_cast<bool>(lock));
    EXPECT_EQ(scope_runner.count.load(), 1);
    {
      auto lock = scope_runner.continue_lock();
      EXPECT_TRUE(static_cast<bool>(lock));
      EXPECT_EQ(scope_runner.count.load(), 2);
    }
    EXPECT_EQ(scope_runner.count.load(), 1);
    cancel_thread = thread([&scope_runner] {
      scope_runner.stop();
      EXPECT_EQ(scope_runner.count.load(), -1);
    });
    this_thread::sleep_for(chrono::milliseconds(500));
    EXPECT_EQ(scope_runner.count.load(), 1);
  }
  cancel_thread.join();
  EXPECT_EQ(scope_runner.count.load(), -1);
  auto lock = scope_runner.continue_lock();
  EXPECT_FALSE(static_cast<bool>(lock));
  scope_runner.stop();
  EXPECT_EQ(scope_runner.count.load(), -1);

  scope_runner.count = 0;

  vector<thread> threads;
  for(size_t c = 0; c < 100; ++c) {
    threads.emplace_back([&scope_runner] {
      auto lock = scope_runner.continue_lock();
      EXPECT_GT(scope_runner.count.load(), 0);
    });
  }
  for(auto &thread : threads)
    thread.join();
  EXPECT_EQ(scope_runner.count.load(), 0);
}

TEST_F(IoTest, Restart) {
  fixture.stop();
  fixture.start();
  HttpClient client("127.0.0.1:" + to_string(fixture.port));
  EXPECT_EQ(client.request("GET", "/match/123")->content.string(), "123");
}

TEST_F(IoTest, RequestTypesAndConnectionReuse) {
  {
    HttpClient client(endpoint);
    {
      stringstream output;
      auto r = client.request("POST", "/string", "A string");
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string");
    }

    {
      const char bytes[] = {'a', '\0', 'b', 'x'};
      const string_view body(bytes, 3);
      auto r = client.request(string_view("POST-extra", 4), string_view("/string/extra", 7), body);
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
      EXPECT_EQ(r->content.string(), body);
      EXPECT_EQ(r->content.string(), body);
    }

    {
      stringstream output;
      auto r = client.request("POST", "/string2", "A string");
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string");
    }

    {
      stringstream output;
      auto r = client.request("POST", "/string3", "A string");
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string");
    }

    {
      stringstream output;
      auto r = client.request("POST", "/string4", "A string");
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::client_error_forbidden);
      EXPECT_EQ(r->header.size(), 3u);
      for(const auto &[name, value] : {pair{"test1", "test2"}, pair{"tEst3", "test4"}, pair{"content-length", "0"}}) {
        SCOPED_TRACE(name);
        const auto field = r->header.find(name);
        ASSERT_NE(field, r->header.end());
        EXPECT_EQ(field->second, value);
      }
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "");
    }

    {
      stringstream output;
      stringstream content("A string");
      auto r = client.request("POST", "/string", content);
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string");
    }

    {
      // Test rapid calls to Response::send
      stringstream output;
      stringstream content("A string\n");
      auto r = client.request("POST", "/string/dup", content);
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string\nA string\n");
    }

    {
      stringstream output;
      auto r = client.request("GET", "/info", "", {{"Test-Parameter", "test value"}});
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "GET /info 1.1 test value");
    }

    {
      stringstream output;
      auto r = client.request("GET", "/match/123");
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "123");
    }
    {
      auto r = client.request("GET", "/match/not-a-number");
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::client_error_not_found);
    }
    {
      auto r = client.request("POST", "/chunked", "4\r\nLite\r\n7\r\nHttpCpp\r\nE\r\n in\r\n\r\nchunks.\r\n0\r\n\r\n", {{"Transfer-Encoding", "chunked"}});
      EXPECT_EQ(r->content.string(), "LiteHttpCpp in\r\n\r\nchunks.");
    }
    {
      const string body = "4\r\nLite\r\n7\r\nHttpCpp\r\nE\r\n in\r\n\r\nchunks.\r\n0\r\n\r\n";
      const litehttp::CaseInsensitiveMultimap header{{"Transfer-Encoding", " \tCHUNKED\t "}};
      auto r = client.request("POST", "/chunked", body, header);
      EXPECT_EQ(r->content.string(), "LiteHttpCpp in\r\n\r\nchunks.");
      stringstream content(body);
      r = client.request("POST", "/chunked", content, header);
      EXPECT_EQ(r->content.string(), "LiteHttpCpp in\r\n\r\nchunks.");
    }
    {
      auto r = client.request("POST", "/chunked2", "258\r\nHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorld\r\n0\r\n\r\n", {{"Transfer-Encoding", "chunked"}});
      EXPECT_EQ(r->content.string(), "HelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorldHelloWorld");
    }

    // Test reconnecting
    for(int c = 0; c < 20; ++c) {
      auto r = client.request("GET", "/session-close");
      EXPECT_EQ(r->content.string(), "test");
    }
    for(int c = 0; c < 20; ++c) {
      auto r = client.request("GET", "/session-close-without-correct-header");
      EXPECT_EQ(r->content.string(), "test");
    }

    // Test non-standard line endings
    {
      auto r = client.request("GET", "/non-standard-line-endings1");
      EXPECT_EQ(r->http_version, "1.1");
      EXPECT_EQ(r->status_code, "200 OK");
      ASSERT_EQ(r->header.size(), 1u);
      EXPECT_EQ(r->header.begin()->first, "name");
      EXPECT_EQ(r->header.begin()->second, "value");
      EXPECT_TRUE(r->content.string().empty());
    }
    {
      auto r = client.request("GET", "/non-standard-line-endings2");
      EXPECT_EQ(r->http_version, "1.1");
      EXPECT_EQ(r->status_code, "200 OK");
      ASSERT_EQ(r->header.size(), 1u);
      EXPECT_EQ(r->header.begin()->first, "name");
      EXPECT_EQ(r->header.begin()->second, "value");
      EXPECT_TRUE(r->content.string().empty());
    }
  }
  {
    HttpClient client(endpoint);

    HttpClient::Connection *connection;
    {
      // test performing the stream version of the request methods first
      stringstream output;
      stringstream content("A string");
      auto r = client.request("POST", "/string", content);
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string");
      ASSERT_EQ(client.connections.size(), 1u);
      connection = client.connections.begin()->get();
    }

    {
      stringstream output;
      auto r = client.request("POST", "/string", "A string");
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "A string");
      ASSERT_EQ(client.connections.size(), 1u);
      EXPECT_EQ(connection, client.connections.begin()->get());
    }

    {
      stringstream output;
      auto r = client.request("GET", "/header", "", {{"test1", "test"}, {"test2", "ing"}});
      output << r->content.rdbuf();
      EXPECT_EQ(output.str(), "testing");
      ASSERT_EQ(client.connections.size(), 1u);
      EXPECT_EQ(connection, client.connections.begin()->get());
    }

    {
      stringstream output;
      auto r = client.request("GET", "/query_string?testing");
      EXPECT_EQ(r->content.string(), "testing");
      ASSERT_EQ(client.connections.size(), 1u);
      EXPECT_EQ(connection, client.connections.begin()->get());
    }
  }
}

TEST_F(IoTest, LargeResponses) {
  {
    HttpClient client(endpoint);
    client.config.max_response_streambuf_size = 400;
    EXPECT_ANY_THROW(client.request("GET", "/long-response"));
  }
  HttpClient client(endpoint);
  client.config.max_response_streambuf_size = 400;
  {
    size_t calls = 0;
    bool end = false;
    std::string content;
    client.request("GET", "/long-response", [&calls, &content, &end](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
      EXPECT_FALSE(ec);
      content += response->content.string();
      calls++;
      if(calls == 1) {
        EXPECT_FALSE(response->content.end);
      }
      end = response->content.end;
    });
    client.io_service->run();
    EXPECT_EQ(content, long_response);
    EXPECT_GT(calls, 2u);
    EXPECT_TRUE(end);
  }
  {
    size_t calls = 0;
    std::string content;
    client.request("GET", "/long-response", [&calls, &content](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
      if(calls == 0) {
        EXPECT_FALSE(ec);
      }
      content += response->content.string();
      calls++;
      response->close();
    });
    litehttp::restart(*client.io_service);
    client.io_service->run();
    EXPECT_FALSE(content.empty());
    EXPECT_GE(calls, 2u);
  }
}

TEST_F(IoTest, ClientTimeout) {
  {
    HttpClient client(endpoint);
    client.config.timeout = 2;
    EXPECT_ANY_THROW(client.request("GET", "/work"));
  }
  {
    HttpClient client(endpoint);
    client.config.timeout = 2;
    bool call = false;
    client.request("GET", "/work", [&call](shared_ptr<HttpClient::Response> /*response*/, const litehttp::error_code &ec) {
      EXPECT_TRUE(static_cast<bool>(ec));
      call = true;
    });
    litehttp::restart(*client.io_service);
    client.io_service->run();
    EXPECT_TRUE(call);
  }
}

TEST_F(IoTest, AsyncRequestsAndConcurrency) {
  HttpClient client(endpoint);
  bool call = false;
  client.request("GET", "/match/123", [&call](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
    EXPECT_FALSE(ec);
    stringstream output;
    output << response->content.rdbuf();
    EXPECT_EQ(output.str(), "123");
    call = true;
  });
  client.io_service->run();
  EXPECT_TRUE(call);

  // Test event-stream
  {
    vector<int> calls(4, 0);
    std::size_t call_num = 0;
    client.request("GET", "/event-stream1", [&calls, &call_num](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
      ASSERT_LT(call_num, calls.size());
    calls[call_num] = 1;
      if(call_num == 0) {
        EXPECT_TRUE(response->content.string().empty());
        EXPECT_FALSE(ec);
      }
      else if(call_num == 1) {
        EXPECT_EQ(response->content.string(), "data: 1\n");
        EXPECT_FALSE(ec);
      }
      else if(call_num == 2) {
        EXPECT_EQ(response->content.string(), "data: 2\n");
        EXPECT_FALSE(ec);
      }
      else if(call_num == 3) {
        EXPECT_TRUE(response->content.string().empty());
        EXPECT_EQ(ec, litehttp::error::eof);
      }
      ++call_num;
    });
    litehttp::restart(*client.io_service);
    client.io_service->run();
    for(auto call : calls)
      EXPECT_TRUE(call);
  }
  {
    vector<int> calls(4, 0);
    std::size_t call_num = 0;
    client.request("GET", "/event-stream2", [&calls, &call_num](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
      ASSERT_LT(call_num, calls.size());
    calls[call_num] = 1;
      if(call_num == 0) {
        EXPECT_TRUE(response->content.string().empty());
        EXPECT_FALSE(ec);
      }
      else if(call_num == 1) {
        EXPECT_EQ(response->content.string(), "data: 1\n");
        EXPECT_FALSE(ec);
      }
      else if(call_num == 2) {
        EXPECT_EQ(response->content.string(), "data: 2\n");
        EXPECT_FALSE(ec);
      }
      else if(call_num == 3) {
        EXPECT_TRUE(response->content.string().empty());
        EXPECT_EQ(ec, litehttp::error::eof);
      }
      ++call_num;
    });
    litehttp::restart(*client.io_service);
    client.io_service->run();
    for(auto call : calls)
      EXPECT_TRUE(call);
  }

  // Test concurrent requests from same client
  {
    vector<int> calls(100, 0);
    vector<thread> threads;
    for(size_t c = 0; c < 100; ++c) {
      threads.emplace_back([c, &client, &calls] {
        client.request("GET", "/match/123", [c, &calls](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
          EXPECT_FALSE(ec);
          stringstream output;
          output << response->content.rdbuf();
          EXPECT_EQ(output.str(), "123");
          calls[c] = 1;
        });
      });
    }
    for(auto &thread : threads)
      thread.join();
    EXPECT_EQ(client.connections.size(), 100u);
    litehttp::restart(*client.io_service);
    client.io_service->run();
    EXPECT_EQ(client.connections.size(), 1u);
    for(auto call : calls)
      EXPECT_TRUE(call);
  }

  // Test concurrent synchronous request calls from same client
  {
    HttpClient client(endpoint);
    {
      vector<int> calls(5, 0);
      vector<thread> threads;
      for(size_t c = 0; c < 5; ++c) {
        threads.emplace_back([c, &client, &calls] {
          try {
            auto r = client.request("GET", "/match/123");
            EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
            EXPECT_EQ(r->content.string(), "123");
            calls[c] = 1;
          }
          catch(...) {
            ADD_FAILURE() << "Synchronous client request threw";
          }
        });
      }
      for(auto &thread : threads)
        thread.join();
      EXPECT_EQ(client.connections.size(), 1u);
      for(auto call : calls)
        EXPECT_TRUE(call);
    }
  }

  // Test concurrent requests from different clients
  {
    vector<int> calls(10, 0);
    vector<thread> threads;
    for(size_t c = 0; c < 10; ++c) {
      threads.emplace_back([this, c, &calls] {
        HttpClient client(endpoint);
        client.request("POST", "/string", "A string", [c, &calls](shared_ptr<HttpClient::Response> response, const litehttp::error_code &ec) {
          EXPECT_FALSE(ec);
          EXPECT_EQ(response->content.string(), "A string");
          calls[c] = 1;
        });
        client.io_service->run();
      });
    }
    for(auto &thread : threads)
      thread.join();
    for(auto call : calls)
      EXPECT_TRUE(call);
  }
}

TEST_F(IoTest, PersistentConnection) {
  HttpClient client(endpoint);
  EXPECT_EQ(client.connections.size(), 0u);
  for(size_t c = 0; c < 5000; ++c) {
    auto r1 = client.request("POST", "/string", "A string");
    EXPECT_EQ(litehttp::status_code(r1->status_code), litehttp::StatusCode::success_ok);
    EXPECT_EQ(r1->content.string(), "A string");
    EXPECT_EQ(client.connections.size(), 1u);

    stringstream content("A string");
    auto r2 = client.request("POST", "/string", content);
    EXPECT_EQ(litehttp::status_code(r2->status_code), litehttp::StatusCode::success_ok);
    EXPECT_EQ(r2->content.string(), "A string");
    EXPECT_EQ(client.connections.size(), 1u);
  }
}

TEST_F(IoTest, NewClients) {
  for(size_t c = 0; c < 100; ++c) {
    {
      HttpClient client(endpoint);
      auto r = client.request("POST", "/string", "A string");
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
      EXPECT_EQ(r->content.string(), "A string");
      EXPECT_EQ(client.connections.size(), 1u);
    }

    {
      HttpClient client(endpoint);
      stringstream content("A string");
      auto r = client.request("POST", "/string", content);
      EXPECT_EQ(litehttp::status_code(r->status_code), litehttp::StatusCode::success_ok);
      EXPECT_EQ(r->content.string(), "A string");
      EXPECT_EQ(client.connections.size(), 1u);
    }
  }
}

TEST_F(IoTest, StopCancelsClientRequest) {
  for(size_t c = 0; c < 40; ++c) {
    auto io_service = make_shared<litehttp::io_context>();
    bool call = false;
    HttpClient client(endpoint);
    client.io_service = io_service;
    client.request("GET", "/work", [&call](shared_ptr<HttpClient::Response> /*response*/, const litehttp::error_code &ec) {
      call = true;
      EXPECT_TRUE(static_cast<bool>(ec));
    });
    thread thread([io_service] {
      io_service->run();
    });
    this_thread::sleep_for(chrono::milliseconds(100));
    client.stop();
    this_thread::sleep_for(chrono::milliseconds(100));
    thread.join();
    EXPECT_TRUE(call);
  }
}

TEST_F(IoTest, ClientDestructionCancelsRequest) {
  for(size_t c = 0; c < 40; ++c) {
    SCOPED_TRACE(c);
    auto io_service = make_shared<litehttp::io_context>();
    jthread runner;
    {
      HttpClient client(endpoint);
      client.io_service = io_service;
      client.request("GET", "/work", [](auto, const auto &) {
        ADD_FAILURE() << "Client callback ran after destruction";
      });
      runner = jthread([io_service] { io_service->run(); });
      this_thread::sleep_for(chrono::milliseconds(100));
    }
    runner.join();
  }
}

TEST(IoServerTest, DestructionClosesActiveConnection) {
  auto io_service = make_shared<litehttp::io_context>();
  promise<shared_ptr<HttpServer::Response>> pending_response;
  auto response_ready = pending_response.get_future();
  jthread server_runner;
  future<void> client_call;
  {
    HttpServer server;
    server.config.address = "127.0.0.1";
    server.config.port = 0;
    server.config.timeout_request = 0;
    server.config.timeout_content = 0;
    server.io_service = io_service;
    server.router.get("/test", [&](auto response, auto) {
      pending_response.set_value(std::move(response));
    });

    auto ready = make_shared<promise<unsigned short>>();
    auto assigned_port = ready->get_future();
    server.start([ready](unsigned short port) { ready->set_value(port); });
    server_runner = jthread([io_service] { io_service->run(); });
    client_call = async(launch::async, [port = assigned_port.get()] {
      HttpClient client("127.0.0.1:" + to_string(port));
      EXPECT_ANY_THROW(client.request("GET", "/test"));
    });
    EXPECT_EQ(response_ready.wait_for(chrono::seconds(3)), future_status::ready);
  }

  server_runner.join();
  if(response_ready.wait_for(chrono::seconds(0)) == future_status::ready) {
    // Deliver a late send after destruction and drain its posted work.
    auto response = response_ready.get();
    response->write(litehttp::StatusCode::success_ok, "test");
    response->send([](const litehttp::error_code &) {
      ADD_FAILURE() << "Server send callback ran after destruction";
    });
  }
  litehttp::restart(*io_service);
  io_service->run();
  client_call.get();
}
