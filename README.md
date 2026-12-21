# LiteHttpCpp

LiteHttpCpp is an HTTP/1.1 and HTTPS client/server library for C++23. It is a
fork of [Simple-Web-Server](https://gitlab.com/eidheim/Simple-Web-Server),
originally created by **Ole Christian Eidheim**. LiteHttpCpp focuses on HTTP
framing correctness, predictable connection handling, and regression-tested
fixes while retaining a straightforward Asio-based API.

The public namespace is `litehttp`, headers are included as
`<litehttpcpp/server_http.hpp>`, and the CMake target is
`LiteHttpCpp::LiteHttpCpp`. The former namespace, targets, and flat header paths
are not provided as compatibility aliases.

## Improvements in this fork

Relative to the imported upstream code, LiteHttpCpp provides:

- Strict request and response `Content-Length` validation, including conflicting
  fields, malformed values, numeric overflow, and combinations with
  `Transfer-Encoding`.
- Correct `204 No Content` response generation: convenience helpers omit framing
  headers and suppress supplied content.
- Client handling of HEAD, 204, and 304 responses without waiting for body bytes,
  and handling of informational responses before the final response.
- Complete chunked-trailer consumption, including fragmented input, size limits,
  and preservation of subsequent request bytes on persistent connections.
- Regression tests using raw HTTP peers to check malformed messages, connection
  closure, and connection reuse.
- A C++23 build requirement propagated to consumers and Boost package-config
  discovery compatible with current CMake.
- ScopeRunner guards that acquire without heap allocation, plus inline storage
  for the client's lazily initialized host/port cache.
- A segment-trie router with named parameters, terminal wildcards, immutable
  registration while running, and allocation-free matching without regex evaluation.
- Streaming handler failures abort committed responses without inserting another
  status line. Stream response helpers validate sizing and rewinding before headers.

Inherited capabilities include asynchronous handlers, synchronous and asynchronous
client requests, HTTP persistent connections, optional server thread pools,
configurable timeouts and buffer limits, HTTPS, and server-sent events. Both
Boost.Asio and standalone Asio backends are supported.

Performance optimisation is ongoing.

## Quick start

```cpp
#include <litehttpcpp/server_http.hpp>

int main() {
  litehttp::Server<litehttp::HTTP> server;
  server.config.address = "127.0.0.1";
  server.config.port = 8080;

  server.router.get("/hello", [](auto response, auto /*request*/) {
    response->write(litehttp::StatusCode::success_ok, "Hello from LiteHttpCpp!",
                    {{"Content-Type", "text/plain"}});
  });

  server.start();
}
```

Visit `http://localhost:8080/hello` after building and running your application.
Responses are sent when the handler releases its response pointer; retain that
pointer when doing asynchronous work. Use `response->send()` for incremental
sending, as shown in the examples.

For a synchronous client request:

```cpp
#include <litehttpcpp/client_http.hpp>
#include <iostream>

int main() {
  litehttp::Client<litehttp::HTTP> client("localhost:8080");
  client.config.timeout = 5;
  const auto response = client.request("GET", "/hello");
  std::cout << response->content.string() << '\n';
}
```

## Requirements and building

- A compiler supporting C++23 and CMake 3.20 or newer.
- Boost headers; the default backend uses Boost.Asio. CMake discovers Boost via
  its `BoostConfig.cmake` package. The bundled examples also use Boost.PropertyTree
  headers. File serving uses `std::filesystem` and does not require Boost.Filesystem.
- Standalone Asio headers when selecting `USE_STANDALONE_ASIO=ON`. Some library
  headers still include Boost utilities, so this backend also needs Boost headers.
- OpenSSL for HTTPS and the cryptographic helpers/tests.

Build from the repository root:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Tests are enabled by default for a standalone build. With `BUILD_TESTING=ON`,
CMake looks for an installed GoogleTest package and fetches GoogleTest 1.15.2
through FetchContent if the package is unavailable. `BUILD_TESTING=OFF`, the
default when using LiteHttpCpp as a subproject, skips both steps.

CMake registers individual GoogleTest cases with CTest using
`gtest_discover_tests()`. Network tests bind to ephemeral loopback ports so the
cases can run in parallel.

```sh
ctest --test-dir build --output-on-failure --parallel 4
ctest --test-dir build -R RouterTest --output-on-failure
```

The allocation suites disable allocation counting under AddressSanitizer or with
`-DLITEHTTPCPP_SKIP_ALLOCATION_CHECKS=ON`. Their behavioral checks still run.

The fourteen test executables
cover parsing and response generation, status codes, cryptography, general I/O,
request framing, client response handling, cross-translation-unit linking, and
response-header and host/port-cache allocations, plus ScopeRunner lifetime and
allocation checks. The `litehttpcpp_timer_allocation_test` suite checks
connection-timer allocations, expiry, cancellation, and concurrent shutdown.
Dedicated router tests cover matching, precedence, validation,
allocation counts, and concurrent readers; server-routing tests cover dispatch,
405/Allow, HEAD responses, fallback handlers, shutdown, and restart.
Server-response tests cover stream validation, clean error recovery, and aborting
queued, completed, and in-flight streaming sends.
Cryptographic tests require OpenSSL; some parsing, general I/O, and allocation
tests use a compiler access-control flag and are excluded on MSVC.

| CMake option | Default | Purpose |
| --- | --- | --- |
| `LITEHTTPCPP_LIBRARY_TYPE` | `HEADER_ONLY` | Select `HEADER_ONLY`, `STATIC`, or `SHARED`. |
| `USE_STANDALONE_ASIO` | `OFF` | Select standalone Asio instead of Boost.Asio. |
| `USE_OPENSSL` | `ON` | Discover OpenSSL to enable HTTPS examples and crypto tests. |
| `BUILD_TESTING` | `ON` standalone, `OFF` as a subproject | Build and register tests. |
| `LITEHTTPCPP_SKIP_ALLOCATION_CHECKS` | `OFF` | Disable allocation counting in GoogleTest cases. |
| `BUILD_FUZZING` | `OFF` | Build the libFuzzer targets with Clang. |

See the [fuzzer instructions](tests/fuzzers/README.md) for a separate fuzzing build.

### Library modes

`HEADER_ONLY` is the default and still works by including the source-tree headers
without CMake. To build a compiled library instead:

```sh
cmake -S . -B build-static -DLITEHTTPCPP_LIBRARY_TYPE=STATIC
cmake --build build-static --parallel
ctest --test-dir build-static --output-on-failure

cmake -S . -B build-shared -DLITEHTTPCPP_LIBRARY_TYPE=SHARED
cmake --build build-shared --parallel
ctest --test-dir build-shared --output-on-failure
```

All modes use the same headers, API, and `LiteHttpCpp::LiteHttpCpp` target.
Compiled modes build the non-template parsing, encoding, status-code, date,
route pattern validation, Allow header formatting, and cryptographic helpers
once, along with the concrete HTTP and HTTPS client and server methods.
The generic router and socket templates are defined in the headers.
Compiled HTTPS and crypto support require OpenSSL support to be enabled and found.
CMake propagates the compiled/static/shared configuration to consumers. Use a
consistent mode, Asio backend, compiler ABI, and dependency configuration across
the library and its consumers; do not mix header-only and compiled definitions
in one program. When linking manually, compiled consumers must define
`LITEHTTPCPP_COMPILED`, and shared consumers must also define `LITEHTTPCPP_SHARED`.

### Using LiteHttpCpp from CMake

Add the source tree to your project, for example under `external/LiteHttpCpp`:

```cmake
add_subdirectory(external/LiteHttpCpp)
target_link_libraries(your_app PRIVATE LiteHttpCpp::LiteHttpCpp)
```

The target supplies the LiteHttpCpp include directory, configured dependency
linkage, and C++23 minimum. With standalone Asio, applications that use the
server headers must add Boost's include directory to their own target if Boost
is outside the compiler's default include paths.
Public headers live under `include/litehttpcpp/`, with the same include spelling
in source-tree and installed builds. To install the headers and license:

```sh
cmake --install build --prefix /your/install/prefix
```

This installs headers under `include/litehttpcpp/`, the license under
`share/licenses/LiteHttpCpp/`, and a CMake package under the platform library
directory. Compiled modes also install the static or shared library. Installed
consumers can use:

```cmake
find_package(LiteHttpCpp CONFIG REQUIRED)
target_link_libraries(your_app PRIVATE LiteHttpCpp::LiteHttpCpp)
```

Set `CMAKE_PREFIX_PATH` to the installation prefix when configuring the consumer.

## Examples

The [HTTP example](http_examples.cpp) and [HTTPS example](https_examples.cpp)
include echo and JSON handlers, request information, named route parameters,
numeric parameter validation, asynchronous work, file serving, and client calls.

Run the HTTP example from the repository root:

```sh
./build/litehttpcpp_http_example
```

It listens on port 8080 and serves files from [web/](web/). For the HTTPS example,
create a certificate and key for local use, then run:

```sh
openssl req -x509 -newkey rsa:2048 -nodes -keyout server.key -out server.crt \
  -days 1 -subj "/CN=localhost" -addext "subjectAltName=DNS:localhost"
./build/litehttpcpp_https_example
```

The HTTPS example also uses port 8080, so run the examples separately. Its client
calls disable certificate verification to work with this local self-signed
certificate; applications should configure certificate verification for their
own servers.

## Routing

Register routes before `start()` using `server.router.get()`, `post()`, `put()`,
`del()`, `patch()`, `head()`, or `options()`:

```cpp
server.router.get("/users/:id", [](auto response, auto request) {
  response->write(request->params.get("id"));
});
server.router.get("/files/*path", [](auto response, auto request) {
  response->write(request->params.get("path"));
});
```

Static segments take priority over parameters, then wildcards, with backtracking
when a branch cannot complete a match for the requested method. `:id` captures
one nonempty segment; a terminal `*path` captures one or more remaining segments.
One trailing slash is ignored. Empty segments (`//`) are rejected, and paths
are limited to 32 segments with at most eight captured parameters per pattern.
Duplicate registrations for the same method and pattern shape throw.

These limits govern router matching. A path with empty segments or excessive
depth returns no match and can still reach `default_resource`. Applications
requiring global rejection must validate such paths before dispatch or in their
default handlers; the router does not silently collapse repeated slashes.

Parameters are raw, percent-encoded `std::string_view` values, accessible by name
or zero-based index (`request->params[0]`). Keep the request path unchanged while
using these views, and keep the router alive and unchanged while accessing names.
Copy values needed beyond those lifetimes. Validate parameter contents in the
handler; for example, `/match/:number` does not itself restrict the value to digits.
Decoding and filesystem validation remain the application's responsibility.

Known paths with an unregistered supported method return `405 Method Not Allowed`
with `Allow`. A `default_resource["OPTIONS"]` handler takes priority over automatic
405 responses for CORS preflight. Other method-specific defaults handle unmatched
paths; requests without a matching route or default receive 404. HEAD routes
require explicit registration; there is no implicit GET fallback. Response
convenience helpers suppress HEAD content and omit automatically generated
`Content-Length`; code writing raw HTTP bytes must handle HEAD itself.

`start()` freezes registration. `stop()` preserves the frozen routes so the server
can restart. To change or release routes, stop the server, join all I/O workers,
and finish application work using handlers or parameters before calling
`router.unfreeze()` and then `erase()`, `clear()`, or new registration methods.
The former regex `resource` map and `Request::path_match` API have been removed.

## HTTP behaviour and limits

The server uses separate timeouts for these phases. Set a timeout to zero to disable it.

| Setting | Phase | Default |
|---|---|---|
| `timeout_request` | Reading the request line and headers, including the wait for the next keep-alive request. HTTPS uses a separate deadline of the same duration for the TLS handshake. | 5 seconds |
| `timeout_content` | Reading a request body or completing an individual nonempty response send. | 300 seconds |
| `timeout_handler` | Waiting from handler dispatch until the first nonempty send or the final send starts. | 300 seconds |

Handler expiry shuts down the connection and releases its connection slot even
if the application retains the response. Timeout callbacks run on the I/O context.
A synchronous handler can delay them when all I/O workers are occupied. If you
previously customised `timeout_content`, set `timeout_handler` explicitly to
preserve that pre-send wait.

Each nonempty send gets a fresh deadline. SSE streams can stay idle between
events. Periodic comments such as `: keepalive\n\n` give the server regular
opportunities to detect a dead peer.

If a route handler throws after queueing nonempty response bytes with `send()`,
the server aborts the response, closes the connection, and discards remaining
buffered output.
Pending sends report cancellation through their callbacks; a send already completed
can still have reported success. No replacement 500 response is appended, and
pipelined requests on that connection are not dispatched.

A handler exception produces a clean `500 Internal Server Error` when the
response buffer is empty and no nonempty send has been queued. If the handler
has buffered bytes without queueing a nonempty send, the server sends those bytes
and then closes the connection.

The `std::istream` response overload requires a usable stream that supports sizing
and rewinding to the beginning. Failures in those operations throw
`std::ios_base::failure` before the helper writes a status line or headers; an
uncaught failure on a fresh response produces a clean 500. Non-seekable streams
must use an explicit streaming path instead. HEAD and 204 still leave input streams
untouched.

Requests with conflicting `Content-Length` values, malformed or overflowing
lengths, or both `Content-Length` and `Transfer-Encoding` receive `400 Bad Request`
and the connection is closed. Malformed header field lines, including whitespace
between a field name and its colon, receive the same response. Matching repeated
lengths, including comma-separated lists, are accepted and normalised to one field
for handlers. A valid length above
the configured request buffer limit receives `413 Payload Too Large`. The default
`max_request_streambuf_size` is 8 MiB.

The server accepts HTTP/1.0 and HTTP/1.1. Unsupported HTTP versions receive
`505 HTTP Version Not Supported`. Request lines and header fields must use CRLF
line endings. HTTP/1.1 requests must include one nonempty `Host` field.

`max_header_size` defaults to 32 KiB and includes the request line and header
delimiters. `max_header_count` defaults to 100 and counts repeated fields
individually. Exceeding either limit returns `431 Request Header Fields Too Large`
and closes the connection. `max_connections` defaults to 1024. The server drops
new TCP connections at capacity, before any TLS handshake. Set it to zero to
disable the connection cap.

Clients and servers accept a single `chunked` transfer coding case-insensitively.
The server returns `501 Not Implemented` for unsupported transfer codings and
`400 Bad Request` for malformed transfer codings. It closes the connection after
either response.

For HTTP/1.1 requests with `Expect: 100-continue` and framing that indicates a
body will follow, the server can send `100 Continue` before reading the body.
Header-based rejections can return a final response immediately. An error found
while reading a chunked body can produce a final 4xx after the interim response.
The fixed-length path skips `100 Continue` when the length is zero or the entire
body is already buffered.

For responses with bodies, malformed or conflicting lengths, malformed or
unsupported transfer codings, and combinations of `Content-Length` with
`Transfer-Encoding` produce a protocol error through the client callback and
close the connection. Matching repeated lengths are normalised.

The client reads through informational responses such as `100 Continue` and
`103 Early Hints` and delivers the final response to the request callback. HEAD,
204, and 304 responses complete at the end of their headers with empty content,
regardless of framing headers. If the peer closes after an informational response
without sending a final response, the request fails without being replayed.
`101 Switching Protocols` is returned with empty content and its connection is
closed; the client does not provide a protocol-upgrade handoff API.

Both client and server consume the complete chunked trailer section before
completing a message. Trailer fields are validated and discarded without being
merged into headers. The total trailer size is bounded by
`max_response_streambuf_size` on the client and `max_request_streambuf_size` on
the server. Oversized response trailers report `message_size`; malformed fields
report a protocol error. Truncated trailer sections fail rather than completing
successfully. Malformed or oversized request trailer fields receive `400 Bad Request`
and close the connection.

The client's default `max_response_streambuf_size` is the architecture maximum,
and its default request timeout is zero. Set both limits to suit your application.
The synchronous and asynchronous client interfaces should not be mixed on the same
client instance. HTTP/2 and HTTP/3 are not implemented.

### Status-code conversion

`litehttp::status_code(std::string_view)` parses the first three decimal digits
without constructing lookup tables. Short or nonnumeric prefixes return
`StatusCode::unknown`; valid numeric prefixes also support unnamed/custom codes.
The remaining reason text is not validated.

`litehttp::status_code(StatusCode)` returns a `std::string_view` into a static
string literal using a switch. Unknown enum values return an empty view. Both
conversions avoid dynamic allocation, including on first use. The former
`status_code_strings()` map accessor has been removed. Callers needing an owning
string can explicitly construct `std::string` from the returned view.

## Documentation

The public headers document the API. With Doxygen installed and a local copy of
`docs/Doxyfile`, generate the API reference from the repository root:

```sh
doxygen docs/Doxyfile
```

[Upstream documentation](https://eidheim.gitlab.io/Simple-Web-Server/annotated.html)
is a historical reference for the original API and namespace. Local code and
examples describe this fork's current API.

## Upstream credit and license

Simple-Web-Server provides the original HTTP and HTTPS clients, servers, and
examples that LiteHttpCpp builds on. The [MIT license](LICENSE) includes the full
upstream license and the 2014–2020 copyright notice for Ole Christian Eidheim.
The exact upstream revision used for the initial import is unknown.

Eidheim described the original project in the [Journal of Open Source Software](https://doi.org/10.21105/joss.01592)
in 2019.

## Contributing

Contributions should include a reproducing regression test for protocol changes.
Please run the relevant tests and describe changes in behaviour and compatibility.
