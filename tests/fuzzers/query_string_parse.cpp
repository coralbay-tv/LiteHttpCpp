#include <litehttpcpp/utility.hpp>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  litehttp::QueryString::parse(std::string(reinterpret_cast<const char *>(data), size));
  return 0;
}
