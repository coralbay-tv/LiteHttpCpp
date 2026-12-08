#ifndef LITEHTTPCPP_TEST_ALLOCATION_COUNTER_HPP
#define LITEHTTPCPP_TEST_ALLOCATION_COUNTER_HPP

#include <cstddef>
#include <cstdlib>
#include <new>

#if defined(__SANITIZE_ADDRESS__) || defined(LITEHTTPCPP_SKIP_ALLOCATION_CHECKS)
#define LITEHTTPCPP_HAS_ALLOCATION_COUNTER 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define LITEHTTPCPP_HAS_ALLOCATION_COUNTER 0
#endif
#endif

#ifndef LITEHTTPCPP_HAS_ALLOCATION_COUNTER
#define LITEHTTPCPP_HAS_ALLOCATION_COUNTER 1
#endif

namespace litehttp::test {
#if LITEHTTPCPP_HAS_ALLOCATION_COUNTER
  namespace detail {
    // Each probe measures allocations made on the thread running the operation.
    thread_local std::size_t *active_count = nullptr;
  }
#endif

  class AllocationScope {
#if LITEHTTPCPP_HAS_ALLOCATION_COUNTER
    std::size_t allocations = 0;
    std::size_t *previous_count = detail::active_count;
#endif

  public:
    AllocationScope() noexcept {
#if LITEHTTPCPP_HAS_ALLOCATION_COUNTER
      detail::active_count = &allocations;
#endif
    }

    ~AllocationScope() {
#if LITEHTTPCPP_HAS_ALLOCATION_COUNTER
      detail::active_count = previous_count;
#endif
    }

    AllocationScope(const AllocationScope &) = delete;
    AllocationScope &operator=(const AllocationScope &) = delete;

    std::size_t count() const noexcept {
#if LITEHTTPCPP_HAS_ALLOCATION_COUNTER
      return allocations;
#else
      return 0;
#endif
    }
  };
}

// Include this header in exactly one translation unit per test executable.
#if LITEHTTPCPP_HAS_ALLOCATION_COUNTER
#if defined(__GNUC__)
[[gnu::noinline]]
#endif
void *operator new(std::size_t size) {
  if(auto *count = litehttp::test::detail::active_count)
    ++*count;
  if(auto *ptr = std::malloc(size == 0 ? 1 : size))
    return ptr;
  throw std::bad_alloc();
}

#if defined(__GNUC__)
[[gnu::noinline]]
#endif
void operator delete(void *ptr) noexcept {
  std::free(ptr);
}

#if defined(__GNUC__)
[[gnu::noinline]]
#endif
void operator delete(void *ptr, std::size_t) noexcept {
  std::free(ptr);
}
#endif

#endif
