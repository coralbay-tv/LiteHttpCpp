#include "allocation_counter.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/client_http.hpp>
#include <litehttpcpp/server_http.hpp>
#include <barrier>
#include <chrono>
#include <thread>

using namespace litehttp;
using namespace std::chrono_literals;

namespace {
  struct ClientAccess : Client<HTTP> {
    using Client<HTTP>::Connection;
  };

  struct ServerAccess : Server<HTTP> {
    using Server<HTTP>::Connection;
  };

  template <typename Connection>
  class ConnectionTimerTest : public ::testing::Test {
  protected:
    io_context context;
    std::shared_ptr<Connection> connection = std::make_shared<Connection>(std::make_shared<ScopeRunner>(), context);
    HTTP peer{context};

    void connect_peer() {
      asio::ip::tcp::acceptor acceptor(context, {asio::ip::address_v4::loopback(), 0});
      peer.connect(acceptor.local_endpoint());
      acceptor.accept(*connection->socket);
      peer.non_blocking(true);
    }

    error_code peer_read_error() {
      error_code ec;
      char byte;
      peer.read_some(asio::buffer(&byte, 1), ec);
      return ec;
    }
  };

  using Connections = ::testing::Types<ClientAccess::Connection, ServerAccess::Connection>;
  TYPED_TEST_SUITE(ConnectionTimerTest, Connections);
}

TYPED_TEST(ConnectionTimerTest, RearmsWithoutAllocatingAfterWarmup) {
  constexpr unsigned cycles = 100;
  std::size_t allocations = 0;
  unsigned completed = 0;
  const auto cycle = [&](auto &repeat) -> void {
    {
      test::AllocationScope scope;
      this->connection->set_timeout(60);
      this->connection->cancel_timeout();
      if(completed != 0)
        allocations += scope.count();
    }
    // The cancellation is queued before the next cycle, so Asio can recycle
    // its completed wait operation on this runner.
    if(++completed < cycles)
      post(this->context, [&repeat] { repeat(repeat); });
  };
  post(this->context, [&cycle] { cycle(cycle); });
  this->context.run();

  EXPECT_EQ(completed, cycles);
  if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
    EXPECT_EQ(allocations, 0u);
  }
}

TYPED_TEST(ConnectionTimerTest, DisablingTimeoutCancelsPendingWait) {
  this->connect_peer();
  this->connection->set_timeout(0);
  EXPECT_EQ(this->context.poll(), 0u);
  restart(this->context);

  this->connection->set_timeout(60);
  this->connection->set_timeout(0);
  EXPECT_EQ(this->context.run(), 1u);
  const auto ec = this->peer_read_error();
  EXPECT_TRUE(ec == error::would_block || ec == error::try_again) << ec.message();
}

TYPED_TEST(ConnectionTimerTest, ExpirationShutsDownSocket) {
  this->connect_peer();
  this->connection->set_timeout(-1);
  EXPECT_EQ(this->context.run(), 1u);
  EXPECT_EQ(this->peer_read_error(), error::eof);
}

TYPED_TEST(ConnectionTimerTest, CancellationBeforeExpiryLeavesSocketOpen) {
  this->connect_peer();
  this->connection->set_timeout(60);
  this->connection->cancel_timeout();
  EXPECT_EQ(this->context.run(), 1u);
  const auto ec = this->peer_read_error();
  EXPECT_TRUE(ec == error::would_block || ec == error::try_again) << ec.message();
}

TYPED_TEST(ConnectionTimerTest, RearmingInvalidatesQueuedExpiry) {
  this->connect_peer();
  asio::steady_timer rearm(this->context, -2s);
  rearm.async_wait([&](const error_code &ec) {
    EXPECT_FALSE(ec) << ec.message();
    this->connection->set_timeout(60);
  });
  this->connection->set_timeout(-1);
  // The earlier timer runs first after the reactor queues both expired waits.
  ASSERT_EQ(this->context.poll(), 2u);
  const auto ec = this->peer_read_error();
  EXPECT_TRUE(ec == error::would_block || ec == error::try_again) << ec.message();
  this->connection->cancel_timeout();
  EXPECT_EQ(this->context.run(), 1u);
}

TYPED_TEST(ConnectionTimerTest, ConcurrentArmCancelAndShutdown) {
  this->connect_peer();
  std::barrier workers(2);
  post(this->context, [&] {
    workers.arrive_and_wait();
    for(unsigned i = 0; i < 100; ++i) {
      this->connection->set_timeout(60);
      this->connection->set_timeout(0);
    }
    workers.arrive_and_wait();
  });
  post(this->context, [&] {
    workers.arrive_and_wait();
    for(unsigned i = 0; i < 100; ++i)
      this->connection->cancel_timeout();
    workers.arrive_and_wait();
    this->connection->close();
  });
  std::jthread worker([&] { this->context.run(); });
  this->context.run();
  worker.join();
  EXPECT_EQ(this->peer_read_error(), error::eof);
}
