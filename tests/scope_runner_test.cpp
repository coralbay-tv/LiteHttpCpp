#include "allocation_counter.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/utility.hpp>
#include <chrono>
#include <future>
#include <latch>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using litehttp::ScopeRunner;
static_assert(std::is_same_v<decltype(std::declval<ScopeRunner &>().continue_lock()), ScopeRunner::SharedLock>);
static_assert(!std::is_copy_constructible_v<ScopeRunner::SharedLock>);
static_assert(!std::is_move_constructible_v<ScopeRunner::SharedLock>);
static_assert(!std::is_copy_assignable_v<ScopeRunner::SharedLock>);
static_assert(!std::is_move_assignable_v<ScopeRunner::SharedLock>);
static_assert(!std::is_convertible_v<ScopeRunner::SharedLock, bool>);

TEST(ScopeRunnerTest, NestedAndExceptionUnwinding) {
  ScopeRunner runner;
  {
    auto outer = runner.continue_lock();
    EXPECT_TRUE(static_cast<bool>(outer));
    EXPECT_EQ(runner.count.load(), 1);
    {
      auto inner = runner.continue_lock();
      EXPECT_TRUE(static_cast<bool>(inner));
      EXPECT_EQ(runner.count.load(), 2);
    }
    EXPECT_EQ(runner.count.load(), 1);
  }
  EXPECT_EQ(runner.count.load(), 0);
  EXPECT_THROW({
    auto guard = runner.continue_lock();
    EXPECT_TRUE(static_cast<bool>(guard));
    throw 17;
  }, int);
  EXPECT_EQ(runner.count.load(), 0);
}

TEST(ScopeRunnerTest, ConcurrentStop) {
  ScopeRunner runner;
  std::latch acquired(4), release(1);
  std::vector<std::thread> workers;
  for(unsigned i = 0; i < 4; ++i) {
    workers.emplace_back([&] {
      auto guard = runner.continue_lock();
      EXPECT_TRUE(static_cast<bool>(guard));
      acquired.count_down();
      release.wait();
    });
  }
  acquired.wait();
  EXPECT_EQ(runner.count.load(), 4);
  std::promise<void> started, stopped;
  auto stop_finished = stopped.get_future();
  std::thread stopper([&] {
    started.set_value();
    runner.stop();
    stopped.set_value();
  });
  started.get_future().wait();
  EXPECT_EQ(stop_finished.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
  release.count_down();
  for(auto &thread : workers)
    thread.join();
  stopper.join();
  EXPECT_EQ(runner.count.load(), -1);
  {
    auto rejected = runner.continue_lock();
    EXPECT_FALSE(static_cast<bool>(rejected));
  }
  EXPECT_EQ(runner.count.load(), -1);
  runner.stop();
  EXPECT_EQ(runner.count.load(), -1);
}

TEST(ScopeRunnerTest, ZeroAllocAcquisitions) {
  ScopeRunner active;
  bool all_acquired = true;
  std::size_t active_allocations;
  {
    litehttp::test::AllocationScope scope;
    for(unsigned i = 0; i < 10000; ++i) {
      auto guard = active.continue_lock();
      all_acquired &= static_cast<bool>(guard);
    }
    active_allocations = scope.count();
  }
  EXPECT_TRUE(all_acquired);
  EXPECT_EQ(active.count.load(), 0);
  if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
    EXPECT_EQ(active_allocations, 0u);
  }

  ScopeRunner stopped;
  stopped.stop();
  bool all_rejected = true;
  std::size_t stopped_allocations;
  {
    litehttp::test::AllocationScope scope;
    for(unsigned i = 0; i < 10000; ++i) {
      auto rejected = stopped.continue_lock();
      all_rejected &= !rejected;
    }
    stopped_allocations = scope.count();
  }
  EXPECT_TRUE(all_rejected);
  EXPECT_EQ(stopped.count.load(), -1);
  if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
    EXPECT_EQ(stopped_allocations, 0u);
  }
}
