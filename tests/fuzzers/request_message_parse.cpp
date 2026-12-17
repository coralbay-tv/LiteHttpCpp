#include <litehttpcpp/utility.hpp>
#include <cstdlib>
#include <sstream>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  const std::string input(reinterpret_cast<const char *>(data), size);
  std::istringstream stream(input);
  std::string method, path, query_string, version;
  litehttp::CaseInsensitiveMultimap header;
  using litehttp::RequestMessage;
  if(RequestMessage::parse(stream, method, path, query_string, version, header)) {
    const auto count = header.size();
    const std::size_t limit = size % 16;
    std::istringstream bounded(input);
    const auto result = RequestMessage::parse_with_header_limit(bounded, method, path, query_string, version, header, limit);
    const auto expected = count <= limit ? RequestMessage::ParseResult::success : RequestMessage::ParseResult::too_many_headers;
    if(result != expected || header.size() != std::min(count, limit))
      std::abort();
  }
  return 0;
}
