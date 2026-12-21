#ifndef LITEHTTPCPP_SERVER_HTTP_HPP
#define LITEHTTPCPP_SERVER_HTTP_HPP

#include "config.hpp"
#include "asio_compatibility.hpp"
#include "router.hpp"
#include "utility.hpp"
#include <atomic>
#include <functional>
#include <istream>
#include <list>
#include <map>
#include <optional>
#include <ostream>
#include <streambuf>
#include <unordered_map>
#include <utility>

namespace litehttp {
  template <class socket_type>
  class Server;

  template <class socket_type>
  class ServerBase {
  protected:
    class Connection;
    class Session;
    struct Connections;

  public:
    /// Response class where the content of the response is sent to client when the object is about to be destroyed.
    class Response : public std::enable_shared_from_this<Response>, public std::ostream {
      friend class ServerBase<socket_type>;
      friend class Server<socket_type>;

      struct PassKey {
        explicit PassKey() = default;
      };

      std::shared_ptr<asio::streambuf> streambuf = std::make_shared<asio::streambuf>();

      std::shared_ptr<Session> session;
      long timeout_content;

      struct PendingSend {
        std::shared_ptr<asio::streambuf> buffer;
        std::function<void(const error_code &)> callback;
        bool final;
      };
      std::list<PendingSend> send_queue;

      bool send_in_progress{false};
      // Caller-owned state, like streambuf. Only the abort flag is shared with
      // asynchronous send handlers on write_strand.
      bool response_started{false};
      bool response_requests_close{false};
      std::atomic<bool> aborted{false};

      void abort();

      bool allows_body(StatusCode status_code) const noexcept;

      template <typename size_type>
      void write_headers(StatusCode status_code, const CaseInsensitiveMultimap &header, size_type size);

      void send_final(std::function<void(const error_code &)> callback) noexcept;

      void queue_send(std::shared_ptr<asio::streambuf> buffer, std::function<void(const error_code &)> callback, bool final = false) noexcept;

      // Must only be called on write_strand
      void send_next_on_strand();

      void handle_error_on_strand(const error_code &ec);

    public:
      Response(PassKey pk, std::shared_ptr<Session> session_, long timeout_content) noexcept;

      std::size_t size() const noexcept;

      /// Send the content of the response stream to client. The callback is called when the send has completed.
      ///
      /// Use this function if you need to recursively send parts of a longer message, or when using server-sent events.
      void send(std::function<void(const error_code &)> callback = nullptr) noexcept;

      /// Write directly to stream buffer using std::ostream::write.
      void write(const char_type *ptr, const std::streamsize n);

      /// Convenience function for writing status line, potential header fields, and empty content.
      void write(const StatusCode status_code = StatusCode::success_ok, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

      /// Convenience function for writing status line, header fields, and content.
      /// For HEAD, 204 No Content, and 304 Not Modified, content is ignored and no Content-Length is generated.
      /// An explicit Content-Length on a 304 must match the length of the corresponding 200 response.
      /// For 204 No Content, framing headers are omitted.
      void write(const StatusCode status_code, string_view content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

      /// Convenience function for writing status line, header fields, and content.
      /// For HEAD, 204 No Content, and 304 Not Modified, the stream is untouched.
      /// The same framing rules apply as for the string overload.
      /// Otherwise the stream must support sizing and rewinding to its beginning.
      /// Failure to size or rewind throws before any response bytes are written.
      void write(const StatusCode status_code, std::istream &content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

      /// Convenience function for writing success status line, header fields, and content.
      void write(const string_view content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

      /// Convenience function for writing success status line, header fields, and content.
      void write(std::istream &content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

      /// Convenience function for writing success status line, and header fields.
      void write(const CaseInsensitiveMultimap &header);

      /// If set to true, force server to close the connection after the response have been sent.
      ///
      /// This is useful when implementing a HTTP/1.0-server sending content
      /// without specifying the content length.
      bool close_connection_after_response = false;
    };

    class Content : public std::istream {
      friend class ServerBase<socket_type>;

    public:
      std::size_t size() const noexcept;
      /// Convenience function to return content as std::string.
      std::string string() const noexcept;

    private:
      struct EmptyBuffer : std::streambuf {};

      EmptyBuffer empty_buffer;
      std::optional<asio::streambuf> streambuf;
      std::size_t max_size;

      explicit Content(std::size_t max_size) noexcept;
      asio::streambuf &body_buffer();
    };

    class Request {
      friend class ServerBase<socket_type>;
      friend class Server<socket_type>;
      friend class Session;

      std::unique_ptr<asio::streambuf> streambuf;
      std::weak_ptr<Connection> connection;

      struct PassKey {
        explicit PassKey() = default;
      };

      Request(std::size_t max_request_streambuf_size, const std::shared_ptr<Connection> &connection_) noexcept;

    public:
      Request(PassKey, std::size_t max_request_streambuf_size, const std::shared_ptr<Connection> &connection_,
              std::unique_ptr<asio::streambuf> &&previous_streambuf) noexcept;

      std::string method, path, query_string, http_version;

      Content content;

      CaseInsensitiveMultimap header;

      /// Parameters captured by the router (e.g. params.get("id") for pattern "/users/:id").
      /// Values are non-owning views into the request path; they remain valid for the lifetime of this Request.
      RouteParams params;

      /// The time point when the request header was fully read.
      std::chrono::system_clock::time_point header_read_time;

      asio::ip::tcp::endpoint remote_endpoint() const noexcept;

      asio::ip::tcp::endpoint local_endpoint() const noexcept;

      /// Returns query keys with percent-decoded values.
      CaseInsensitiveMultimap parse_query_string() const noexcept;
    };

  protected:
    class Connection : public std::enable_shared_from_this<Connection> {
    public:
      template <typename... Args>
      Connection(std::shared_ptr<ScopeRunner> handler_runner_, Args &&...args) noexcept;

      std::shared_ptr<ScopeRunner> handler_runner;

      std::unique_ptr<socket_type> socket; // Socket must be unique_ptr since asio::ssl::stream<asio::ip::tcp::socket> is not movable

      /**
       * Needed for TLS communication where async_write could be called outside of the io_context runners.
       * For more information see https://stackoverflow.com/a/12801042.
       */
      strand write_strand;

      void close() noexcept;

      void set_timeout(long seconds) noexcept;

      bool start_send_timeout(long seconds) noexcept;

      void set_handler_timeout(long seconds) noexcept;

      bool handler_timed_out() noexcept;

      void cancel_timeout() noexcept;

    private:
      friend class ServerBase<socket_type>;
      std::weak_ptr<Connections> registry;
      detail::ConnectionTimeout timeout;
    };

    class Session {
    public:
      Session(std::size_t max_request_streambuf_size, std::shared_ptr<Connection> connection_) noexcept;
      Session(std::size_t max_request_streambuf_size, std::shared_ptr<Connection> connection_, std::unique_ptr<asio::streambuf> &&previous_streambuf) noexcept;

      std::shared_ptr<Connection> connection;
      std::shared_ptr<Request> request;
    };

  public:
    class Config {
      friend class ServerBase<socket_type>;

      Config(const unsigned short port) noexcept;

    public:
      /// Port number to use. Defaults to 80 for HTTP and 443 for HTTPS. Set to 0 get an assigned port.
      unsigned short port;
      /// If io_service is not set, number of threads that the server will use when start() is called.
      /// Defaults to 1 thread.
      std::size_t thread_pool_size = 1;
      /// Timeout in seconds for request headers and, separately, the TLS handshake.
      /// Defaults to 5 seconds. Zero disables this timeout.
      long timeout_request = 5;
      /// Timeout in seconds for reading a request body or completing each nonempty response send.
      /// Defaults to 300 seconds. Zero disables this timeout.
      long timeout_content = 300;
      /// Seconds from handler dispatch until the first nonempty or final send starts.
      /// Defaults to 300 seconds. Zero disables this timeout.
      long timeout_handler = 300;
      /// Maximum request body and chunked trailer size. Defaults to 8 MiB.
      std::size_t max_request_streambuf_size = 8 * 1024 * 1024; // 8 MiB; raise if you accept bigger bodies
      /// Maximum bytes in the request line and header section, including CRLF delimiters.
      std::size_t max_header_size = 32 * 1024;
      /// Maximum number of request header fields. Repeated fields count separately.
      std::size_t max_header_count = 100;
      /// Maximum accepted connections before dropping new connections. Zero disables the cap.
      std::size_t max_connections = 1024;
      /// IPv4 address in dotted decimal form or IPv6 address in hexadecimal notation.
      /// If empty, the address will be any address.
      std::string address;
      /// Set to false to avoid binding the socket to an address that is already in use. Defaults to true.
      bool reuse_address = true;
      /// Make use of RFC 7413 or TCP Fast Open (TFO)
      bool fast_open = false;
    };
    /// Set before calling start().
    Config config;

  public:
    using handler_type = std::function<void(std::shared_ptr<ServerBase<socket_type>::Response>,
                                            std::shared_ptr<ServerBase<socket_type>::Request>)>;

    /// Segment-trie router. Register all routes before calling start().
    /// Patterns: "/path", "/path/:param", "/path/*wildcard"
    /// Warning: do not call add()/get()/post()/etc. after start() is called.
    Router<handler_type> router;

    /// Fallback handler called when no router route matched the request path.
    /// Keyed by HTTP method string (e.g. "GET", "OPTIONS").
    std::map<std::string, handler_type> default_resource;

    /// Called when an error occurs.
    std::function<void(std::shared_ptr<Request>, const error_code &)> on_error;

    /// Called when an HTTP/1.1 request includes Upgrade and lists upgrade in Connection.
    std::function<void(std::unique_ptr<socket_type> &, std::shared_ptr<typename ServerBase<socket_type>::Request>)> on_upgrade;

    /// If you want to reuse an already created asio::io_service, store its pointer here before calling start().
    std::shared_ptr<io_context> io_service;

    /// Start the server.
    /// If io_service is not set, an internal io_service is created instead.
    /// The callback argument is called after the server is accepting connections,
    /// where its parameter contains the assigned port.
    void start(const std::function<void(unsigned short /*port*/)> &callback = nullptr);

    /// Stop accepting new requests, and close current connections.
    void stop() noexcept;

    virtual ~ServerBase() noexcept;

  protected:
    std::mutex start_stop_mutex;

    bool internal_io_service = false;

    std::optional<asio::ip::tcp::acceptor> acceptor;
    std::shared_ptr<asio::steady_timer> accept_retry_timer;

    struct Connections {
      std::mutex mutex;
      // The value records whether the socket has been admitted after accept.
      std::unordered_map<Connection *, bool> sockets;
      std::size_t active = 0;

      void remove(Connection *connection);
    };
    std::shared_ptr<Connections> connections;

    std::shared_ptr<ScopeRunner> handler_runner;

    explicit ServerBase(unsigned short port) noexcept;

    virtual void after_bind();
    virtual void accept() = 0;

    void accept_after_delay();

    template <typename... Args>
    std::shared_ptr<Connection> create_connection(Args &&...args) noexcept;

    bool admit_connection(Connection *connection);

    std::shared_ptr<Session> make_session(const std::shared_ptr<Connection> &connection);

    void reject_request(const std::shared_ptr<Session> &session, StatusCode status, decltype(errc::protocol_error) error);

    void read(const std::shared_ptr<Session> &session);

    template <typename StartRead>
    void read_body(const std::shared_ptr<Session> &session, bool expect_continue, StartRead start_read);

    void read_chunked_trailers(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &trailers, std::size_t consumed = 0);

    void read_chunked_transfer_encoded(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &chunk_size_streambuf);

    void find_resource(const std::shared_ptr<Session> &session);

    /// Creates a Response that is sent (and keep-alive handled) when the last
    /// reference to the returned pointer is dropped.
    std::shared_ptr<Response> make_response(const std::shared_ptr<Session> &session);

    void write(const std::shared_ptr<Session> &session,
               const handler_type &resource_function);
  };

  template <class socket_type>
  class Server : public ServerBase<socket_type> {};

  using HTTP = asio::ip::tcp::socket;

  template <>
  class LITEHTTPCPP_API Server<HTTP> : public ServerBase<HTTP> {
  public:
    /// Constructs a server object.
    Server() noexcept;

  protected:
    void accept() override;
  };
} // namespace litehttp

// ServerBase template definitions are needed in every build mode.
#include "detail/server_base.ipp"

#ifndef LITEHTTPCPP_COMPILED
#include "detail/server_http.ipp"
#endif

#endif /* LITEHTTPCPP_SERVER_HTTP_HPP */
