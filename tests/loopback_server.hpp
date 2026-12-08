#ifndef LITEHTTPCPP_TEST_LOOPBACK_SERVER_HPP
#define LITEHTTPCPP_TEST_LOOPBACK_SERVER_HPP

#include <litehttpcpp/server_http.hpp>
#include <exception>
#include <future>
#include <memory>
#include <thread>

namespace litehttp::test {
  class LoopbackServer {
  public:
    Server<HTTP> server;
    unsigned short port = 0;

    explicit LoopbackServer(std::size_t workers = 1) {
      server.config.address = "127.0.0.1";
      server.config.port = 0;
      server.config.thread_pool_size = workers;
    }

    void start() {
      auto ready = std::make_shared<std::promise<unsigned short>>();
      auto assigned_port = ready->get_future();
      runner = std::thread([this, ready] {
        try {
          server.start([ready](unsigned short assigned) { ready->set_value(assigned); });
        }
        catch(...) {
          ready->set_exception(std::current_exception());
        }
      });
      port = assigned_port.get();
    }

    void stop() {
      server.stop();
      if(runner.joinable())
        runner.join();
    }

    ~LoopbackServer() { stop(); }

  private:
    std::thread runner;
  };
}

#endif
