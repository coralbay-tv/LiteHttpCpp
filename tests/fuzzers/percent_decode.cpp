#include <litehttpcpp/utility.hpp>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  litehttp::Percent::decode(std::string(reinterpret_cast<const char *>(data), size));
  return 0;
}
