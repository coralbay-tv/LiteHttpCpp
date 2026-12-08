# LiteHttpCpp fuzzers

The fuzzers exercise percent decoding, query parsing, header parsing, and HTTP
request/response parsing through the `litehttp` namespace. Build them separately
with Clang and libFuzzer, from the repository root:

```sh
CXX=clang++ cmake -S . -B build-fuzz -DBUILD_FUZZING=ON -DBUILD_TESTING=OFF
cmake --build build-fuzz --parallel
./build-fuzz/tests/litehttpcpp_fuzz_request_message_parse -runs=1000
```

All fuzzer executable names begin with `litehttpcpp_fuzz_`. C++23 is inherited
from `LiteHttpCpp::LiteHttpCpp`, and the targets enable AddressSanitizer and
libFuzzer.
