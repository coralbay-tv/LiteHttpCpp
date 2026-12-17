#ifndef LITEHTTPCPP_CLIENT_HTTP_HPP
#define LITEHTTPCPP_CLIENT_HTTP_HPP

#include "config.hpp"
#include "asio_compatibility.hpp"
#include "utility.hpp"
#include <cstddef>
#include <functional>
#include <istream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace litehttp {
  class HeaderEndMatch {
    int crlfcrlf = 0;
    int lflf = 0;

  public:
    /// Match condition for asio::read_until to match both standard and non-standard HTTP header endings.
    std::pair<asio::buffers_iterator<const_buffer>, bool> operator()(asio::buffers_iterator<const_buffer> begin, asio::buffers_iterator<const_buffer> end) {
      auto it = begin;
      for(; it != end; ++it) {
        if(*it == '\n') {
          if(crlfcrlf == 1)
            ++crlfcrlf;
          else if(crlfcrlf == 2)
            crlfcrlf = 0;
          else if(crlfcrlf == 3)
            return {++it, true};
          if(lflf == 0)
            ++lflf;
          else if(lflf == 1)
            return {++it, true};
        }
        else if(*it == '\r') {
          if(crlfcrlf == 0)
            ++crlfcrlf;
          else if(crlfcrlf == 2)
            ++crlfcrlf;
          else
            crlfcrlf = 0;
          lflf = 0;
        }
        else {
          crlfcrlf = 0;
          lflf = 0;
        }
      }
      return {it, false};
    }
  };
} // namespace litehttp
#ifndef ASIO_STANDALONE
namespace boost {
#endif
  namespace asio {
    template <>
    struct is_match_condition<litehttp::HeaderEndMatch> : public std::true_type {};
  } // namespace asio
#ifndef ASIO_STANDALONE
} // namespace boost
#endif

namespace litehttp {
  template <class socket_type>
  class Client;

  template <class socket_type>
  class ClientBase {
  public:
    class Content : public std::istream {
      friend class ClientBase<socket_type>;

    public:
      std::size_t size() const noexcept {
        return streambuf.size();
      }
      /// Convenience function to return content as a string.
      std::string string() const noexcept {
        return std::string(asio::buffers_begin(streambuf.data()), asio::buffers_end(streambuf.data()));
      }

      /// When true, this is the last response content part from server for the current request.
      bool end = true;

    private:
      asio::streambuf &streambuf;
      Content(asio::streambuf &streambuf) noexcept : std::istream(&streambuf), streambuf(streambuf) {}
    };

  protected:
    class Connection;

  public:
    class Response {
      friend class ClientBase<socket_type>;
      friend class Client<socket_type>;

      class Shared {
      public:
        std::string http_version, status_code;

        CaseInsensitiveMultimap header;
      };

      asio::streambuf streambuf;

      std::shared_ptr<Shared> shared;

      std::weak_ptr<Connection> connection_weak;

      Response(std::size_t max_response_streambuf_size, const std::shared_ptr<Connection> &connection_) noexcept
          : streambuf(max_response_streambuf_size), shared(new Shared()), connection_weak(connection_), http_version(shared->http_version), status_code(shared->status_code), header(shared->header), content(streambuf) {}

      /// Constructs a response object that has empty content, but otherwise is equal to the response parameter
      Response(const Response &response) noexcept
          : streambuf(response.streambuf.max_size()), shared(response.shared), connection_weak(response.connection_weak), http_version(shared->http_version), status_code(shared->status_code), header(shared->header), content(streambuf) {}

    public:
      std::string &http_version, &status_code;

      CaseInsensitiveMultimap &header;

      Content content;

      /// Closes the connection to the server, preventing further response content parts from server.
      void close() noexcept {
        if(auto connection = this->connection_weak.lock())
          connection->close();
      }
    };

    class Config {
      friend class ClientBase<socket_type>;

    private:
      Config() noexcept {}

    public:
      /// Set timeout on requests in seconds. Default value: 0 (no timeout).
      long timeout = 0;
      /// Set connect timeout in seconds. Default value: 0 (Config::timeout is then used instead).
      long timeout_connect = 0;
      /// Maximum size of response stream buffer. Defaults to architecture maximum.
      /// Reaching this limit will result in a message_size error code.
      std::size_t max_response_streambuf_size = (std::numeric_limits<std::size_t>::max)();
      /// Set proxy server (server:port)
      std::string proxy_server;
    };

  protected:
    class Connection : public std::enable_shared_from_this<Connection> {
    public:
      template <typename... Args>
      Connection(std::shared_ptr<ScopeRunner> handler_runner_, Args &&...args) noexcept
          : handler_runner(std::move(handler_runner_)), socket(new socket_type(std::forward<Args>(args)...)) {}

      std::shared_ptr<ScopeRunner> handler_runner;

      std::unique_ptr<socket_type> socket; // Socket must be unique_ptr since asio::ssl::stream<asio::ip::tcp::socket> is not movable
      bool in_use = false;
      bool attempt_reconnect = true;

      void close() noexcept {
        timeout.close(socket->lowest_layer());
      }

      void set_timeout(long seconds) noexcept {
        timeout.set(*this, seconds);
      }

      void cancel_timeout() noexcept {
        timeout.cancel();
      }

    private:
      detail::ConnectionTimeout timeout;
    };

    class Session {
    public:
      Session(std::size_t max_response_streambuf_size, std::shared_ptr<Connection> connection_, std::unique_ptr<asio::streambuf> request_streambuf_, std::string_view method_) noexcept
          : connection(std::move(connection_)), request_streambuf(std::move(request_streambuf_)), response(new Response(max_response_streambuf_size, connection)), method(method_) {}

      std::shared_ptr<Connection> connection;
      std::unique_ptr<asio::streambuf> request_streambuf;
      std::shared_ptr<Response> response;
      std::string method;
      std::function<void(const error_code &)> callback;
    };

  public:
    /// Set before calling a request function.
    Config config;

    /// If you want to reuse an already created asio::io_service, store its pointer here before calling a request function.
    /// Do not set when using synchronous request functions.
    std::shared_ptr<io_context> io_service;

    /// Convenience function to perform synchronous request. The io_service is started in this function.
    /// Should not be combined with asynchronous request functions.
    /// If you reuse the io_service for other tasks, use the asynchronous request functions instead.
    /// When requesting Server-Sent Events: will throw on error::eof, please use asynchronous request functions instead.
    std::shared_ptr<Response> request(std::string_view method, std::string_view path = "/", string_view content = {}, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

    /// Convenience function to perform synchronous request. The io_service is started in this function.
    /// Should not be combined with asynchronous request functions.
    /// If you reuse the io_service for other tasks, use the asynchronous request functions instead.
    /// When requesting Server-Sent Events: will throw on error::eof, please use asynchronous request functions instead.
    std::shared_ptr<Response> request(std::string_view method, std::string_view path, std::istream &content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap());

    /// Asynchronous request where running Client's io_service is required.
    /// Do not use concurrently with the synchronous request functions.
    /// When requesting Server-Sent Events: request_callback might be called more than twice, first call with empty contents on open, and with ec = error::eof on last call
    void request(std::string_view method, std::string_view path, string_view content, const CaseInsensitiveMultimap &header,
                 std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback);

    /// Asynchronous request where running Client's io_service is required.
    /// Do not use concurrently with the synchronous request functions.
    /// When requesting Server-Sent Events: request_callback might be called more than twice, first call with empty contents on open, and with ec = error::eof on last call
    void request(std::string_view method, std::string_view path, string_view content,
                 std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback);

    /// Asynchronous request where running Client's io_service is required.
    /// Do not use concurrently with the synchronous request functions.
    /// When requesting Server-Sent Events: request_callback might be called more than twice, first call with empty contents on open, and with ec = error::eof on last call
    void request(std::string_view method, std::string_view path,
                 std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback);

    /// Asynchronous request where running Client's io_service is required.
    /// Do not use concurrently with the synchronous request functions.
    /// When requesting Server-Sent Events: request_callback might be called more than twice, first call with empty contents on open, and with ec = error::eof on last call
    void request(std::string_view method, std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback);

    /// Asynchronous request where running Client's io_service is required.
    /// Do not use concurrently with the synchronous request functions.
    /// When requesting Server-Sent Events: request_callback might be called more than twice, first call with empty contents on open, and with ec = error::eof on last call
    void request(std::string_view method, std::string_view path, std::istream &content, const CaseInsensitiveMultimap &header,
                 std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback);

    /// Asynchronous request where running Client's io_service is required.
    /// Do not use concurrently with the synchronous request functions.
    /// When requesting Server-Sent Events: request_callback might be called more than twice, first call with empty contents on open, and with ec = error::eof on last call
    void request(std::string_view method, std::string_view path, std::istream &content,
                 std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback);

    /// Close connections.
    void stop() noexcept;

    virtual ~ClientBase() noexcept;

  private:
    std::function<void(const error_code &)> make_session_callback(
        const std::shared_ptr<Session> &session,
        std::function<void(std::shared_ptr<Response>, const error_code &)> &&callback);

  protected:
    bool internal_io_service = false;

    std::string host;
    unsigned short port;
    unsigned short default_port;

    std::optional<std::pair<std::string, std::string>> host_port;

    std::mutex connections_mutex;
    std::unordered_set< std::shared_ptr<Connection> > connections;

    std::shared_ptr<ScopeRunner> handler_runner;

    std::mutex synchronous_request_mutex;
    bool synchronous_request_called{false};

    ClientBase(std::string_view host_port, unsigned short default_port) noexcept;

    template <typename ContentType>
    std::shared_ptr<Response> sync_request(std::string_view method, std::string_view path, ContentType &content, const CaseInsensitiveMultimap &header);

    std::shared_ptr<Connection> get_connection() noexcept;

    std::pair<std::string, unsigned short> parse_host_port(std::string_view host_port, unsigned short default_port) const noexcept;

    virtual std::shared_ptr<Connection> create_connection() noexcept = 0;
    virtual void connect(const std::shared_ptr<Session> &) = 0;

    std::unique_ptr<asio::streambuf> create_request_header(std::string_view method, std::string_view path, const CaseInsensitiveMultimap &header) const;

    void write(const std::shared_ptr<Session> &session);

    bool response_closes_connection(const std::shared_ptr<Session> &session) const;

    void fail_response(const std::shared_ptr<Session> &session, const error_code &ec);

    void read(const std::shared_ptr<Session> &session);

    void reconnect(const std::shared_ptr<Session> &session, const error_code &ec);

    void read_content(const std::shared_ptr<Session> &session, std::size_t remaining_length);

    /// Ignore end of file error codes
    virtual error_code clean_error_code(const error_code &ec);

    void read_content(const std::shared_ptr<Session> &session);

    void read_chunked_trailers(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &trailers, std::size_t consumed = 0);

    void read_chunked_transfer_encoded(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &chunk_size_streambuf);

    void read_server_sent_event(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &events_streambuf);
  };

  template <class socket_type>
  class Client : public ClientBase<socket_type> {};

  using HTTP = asio::ip::tcp::socket;

  template <>
  class LITEHTTPCPP_API Client<HTTP> : public ClientBase<HTTP> {
  public:
    /**
     * Constructs a client object.
     *
     * @param server_port_path Server resource given by host[:port][/path]
     */
    Client(std::string_view server_port_path) noexcept;

  protected:
    std::shared_ptr<Connection> create_connection() noexcept override;

    void connect(const std::shared_ptr<Session> &session) override;
  };
} // namespace litehttp

// ClientBase template definitions are needed in every build mode.
#include "detail/client_base.ipp"

#ifndef LITEHTTPCPP_COMPILED
#include "detail/client_http.ipp"
#endif

#endif /* LITEHTTPCPP_CLIENT_HTTP_HPP */
