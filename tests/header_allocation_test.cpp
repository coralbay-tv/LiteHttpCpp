#include "allocation_counter.hpp"
#include <gtest/gtest.h>
#include <litehttpcpp/server_http.hpp>
#include <string>

using namespace litehttp;

TEST(HeaderAllocationTest, PublicComparatorSignature) {
  // The public signature must remain unambiguous and unchanged.
  using Comparator = bool (*)(const std::string &, const std::string &) noexcept;
  Comparator compare = &case_insensitive_equal;
  EXPECT_TRUE(compare("TRANSFER-encoding", "transfer-ENCODING"));
  EXPECT_FALSE(compare("content-type", "content-length"));
  EXPECT_TRUE(compare(std::string("A\0B", 3), std::string("a\0b", 3)));
  EXPECT_FALSE(compare(std::string("A\0B", 3), std::string("a\0c", 3)));
}

TEST(HeaderAllocationTest, WriteHeaderZeroAllocations) {
  using Response = Server<HTTP>::Response;
  for(const auto &header : {
          CaseInsensitiveMultimap{{"ETag", "revision-1"}},
          CaseInsensitiveMultimap{{"TRANSFER-encoding", "CHUNKED"}},
          CaseInsensitiveMultimap{{"Transfer-Encoding", "\tCHUNKED \t"}},
          CaseInsensitiveMultimap{{"Content-Type", "TEXT/EVENT-STREAM"}},
          CaseInsensitiveMultimap{{"Content-Type", "text/plain"}},
          CaseInsensitiveMultimap{{"Content-Length", "5"}}}) {
    SCOPED_TRACE(::testing::PrintToString(header));
    for(const auto status : {StatusCode::success_ok, StatusCode::success_no_content}) {
      SCOPED_TRACE(static_cast<int>(status));
      Response response(Response::PassKey{}, nullptr, 0);
      // Exclude buffer growth and one-time numeric-formatting setup from the check.
      response.streambuf->prepare(4096);
      response.write_header(StatusCode::success_ok, {}, 5);
      response.streambuf->consume(response.streambuf->size());
      std::size_t allocations;
      {
        test::AllocationScope scope;
        response.write_header(status, header, 5);
        allocations = scope.count();
      }
      if constexpr(LITEHTTPCPP_HAS_ALLOCATION_COUNTER) {
        EXPECT_EQ(allocations, 0u);
      }
    }
  }
}
