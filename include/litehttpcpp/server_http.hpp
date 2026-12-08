#ifndef LITEHTTPCPP_SERVER_HTTP_HPP
#define LITEHTTPCPP_SERVER_HTTP_HPP

#include "asio_compatibility.hpp"
#include "router.hpp"
#include "utility.hpp"
#include <boost/core/ignore_unused.hpp>
#include <atomic>
#include <functional>
#include <iostream>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <sstream>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace litehttp {
  template <class socket_type>
  class Server;

  template <class socket_type>
  class ServerBase {
  protected:
    class Connection;
    class Session;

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

      std::list<std::pair<std::shared_ptr<asio::streambuf>, std::function<void(const error_code &)>>> send_queue;

      bool send_in_progress{false};
      // Caller-owned state, like streambuf. Only the abort flag is shared with
      // asynchronous send handlers on write_strand.
      bool response_started{false};
      std::atomic<bool> aborted{false};

      void abort() {
        aborted.store(true, std::memory_order_relaxed);
        streambuf->consume(streambuf->size());
        auto self = this->shared_from_this();
        post(session->connection->write_strand, [self] {
          self->session->connection->close();
          // An active write still owns the front buffer through send_queue.
          // Its completion will cancel callbacks and discard the queue safely.
        });
      }

      bool is_head_request() const noexcept {
        return session && session->request->method == "HEAD";
      }

      template <typename size_type>
      void write_header(StatusCode status_code, const CaseInsensitiveMultimap &header, size_type size) {
        const bool no_content = status_code == StatusCode::success_no_content;
        bool content_length_written = false;
        bool chunked_transfer_encoding = false;
        bool event_stream = false;
        for(const auto &field : header) {
          if((no_content || !content_length_written) && detail::case_insensitive_equal(field.first, "content-length")) {
            // A 204 response must not carry framing headers, including duplicates.
            if(no_content)
              continue;
            content_length_written = true;
          }
          else if((no_content || !chunked_transfer_encoding) && detail::case_insensitive_equal(field.first, "transfer-encoding")) {
            if(no_content)
              continue;
            chunked_transfer_encoding = detail::case_insensitive_equal(detail::trim_http_whitespace(field.second), "chunked");
          }
          else if(!event_stream && detail::case_insensitive_equal(field.first, "content-type"))
            event_stream = detail::case_insensitive_equal(field.second, "text/event-stream");

          *this << field.first << ": " << field.second << "\r\n";
        }
        if(!no_content && !is_head_request() && !content_length_written && !chunked_transfer_encoding && !event_stream && !close_connection_after_response)
          *this << "Content-Length: " << size << "\r\n\r\n";
        else
          *this << "\r\n";
      }

      // Must only be called on write_strand
      void send_next_on_strand() {
        if(send_queue.empty()) {
          send_in_progress = false;
          return;
        }
        if(aborted.load(std::memory_order_relaxed)) {
          handle_error_on_strand(error::operation_aborted);
          return;
        }

        send_in_progress = true;
        auto buffer = send_queue.front().first->data();
        auto self = this->shared_from_this();

        asio::async_write(*session->connection->socket, buffer,
                          bind_executor(session->connection->write_strand,
                                        [self](const error_code &ec, std::size_t /*bytes_transferred*/) {
                                          auto lock = self->session->connection->handler_runner->continue_lock();
                                          if(!lock) {
                                            // Server is shutting down. Drop pending sends. This also breaks the
                                            // Response -> send_queue -> callback -> Response reference cycle.
                                            self->send_queue.clear();
                                            self->send_in_progress = false;
                                            return;
                                          }

                                          // We're on write_strand, no mutex needed!
                                          if(const bool is_aborted = self->aborted.load(std::memory_order_relaxed);
                                             !ec && !is_aborted) {
                                            // 1. Take ownership of the callback
                                            auto callback = std::move(self->send_queue.front().second);

                                            // 2. Remove the item we just finished sending
                                            self->send_queue.pop_front();

                                            // 3. Trigger the next send immediately (Recursion/Loop)
                                            // We do this BEFORE the callback to ensure the queue state is clean
                                            self->send_next_on_strand();

                                            // 4. Execute User Callback
                                            // If this callback triggers another send, the queue state is already ready for it.
                                            if(callback) {
                                              callback(ec);
                                            }
                                          }
                                          else {
                                            self->handle_error_on_strand(is_aborted ? error_code(error::operation_aborted) : ec);
                                          }
                                        }));
      }

      void handle_error_on_strand(const error_code &ec) {
        // Call all remaining callbacks with error
        for(auto &pair : send_queue) {
          if(pair.second) {
            pair.second(ec);
          }
        }
        send_queue.clear();
        send_in_progress = false;
      }

    public:
      Response(PassKey pk, std::shared_ptr<Session> session_, long timeout_content) noexcept : std::ostream(nullptr), session(std::move(session_)), timeout_content(timeout_content) {
        boost::ignore_unused(pk);
        rdbuf(streambuf.get());
      }

      std::size_t size() const noexcept {
        return streambuf->size();
      }

      /// Send the content of the response stream to client. The callback is called when the send has completed.
      ///
      /// Use this function if you need to recursively send parts of a longer message, or when using server-sent events.
      void send(std::function<void(const error_code &)> callback = nullptr) noexcept {
        // Mark commitment before posting: another runner may send these bytes
        // before the calling handler returns or throws.
        if(streambuf->size() != 0)
          response_started = true;
        auto streambuf_to_send = std::exchange(streambuf, std::make_shared<asio::streambuf>());
        rdbuf(streambuf.get());

        auto self = this->shared_from_this();

        // ALL access to send_queue happens on write_strand - no mutex needed!
        post(session->connection->write_strand, [self, streambuf_to_send = std::move(streambuf_to_send), callback = std::move(callback)]() mutable {
          if(self->aborted.load(std::memory_order_relaxed)) {
            auto lock = self->session->connection->handler_runner->continue_lock();
            if(lock && callback)
              callback(error::operation_aborted);
            return;
          }
          self->send_queue.emplace_back(std::move(streambuf_to_send), std::move(callback));

          if(!self->send_in_progress)
            self->send_next_on_strand();
        });
      }

      /// Write directly to stream buffer using std::ostream::write.
      void write(const char_type *ptr, const std::streamsize n) {
        std::ostream::write(ptr, n);
      }

      /// Convenience function for writing status line, potential header fields, and empty content.
      void write(const StatusCode status_code = StatusCode::success_ok, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap()) {
        *this << "HTTP/1.1 " << litehttp::status_code(status_code) << "\r\n";
        write_header(status_code, header, 0);
      }

      /// Convenience function for writing status line, header fields, and content.
      /// For HEAD and 204 No Content, content is ignored. HEAD omits automatic Content-Length.
      /// For 204 No Content, framing headers are omitted.
      void write(const StatusCode status_code, string_view content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap()) {
        *this << "HTTP/1.1 " << litehttp::status_code(status_code) << "\r\n";
        write_header(status_code, header, content.size());
        if(status_code != StatusCode::success_no_content && !is_head_request() && !content.empty())
          *this << content;
      }

      /// Convenience function for writing status line, header fields, and content.
      /// For HEAD and 204 No Content, the stream is untouched.
      /// HEAD omits automatic Content-Length; 204 omits framing headers.
      /// Otherwise the stream must support sizing and rewinding to its beginning.
      /// Failure to size or rewind throws before any response bytes are written.
      void write(const StatusCode status_code, std::istream &content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap()) {
        if(status_code == StatusCode::success_no_content || is_head_request()) {
          write(status_code, header);
          return;
        }
        content.seekg(0, std::ios::end);
        auto size = content.tellg();
        if(!content || size < std::streampos(0))
          throw std::ios_base::failure("Could not determine response content length");
        content.seekg(0, std::ios::beg);
        if(!content)
          throw std::ios_base::failure("Could not rewind response content stream");
        *this << "HTTP/1.1 " << litehttp::status_code(status_code) << "\r\n";
        write_header(status_code, header, size);
        if(size)
          *this << content.rdbuf();
      }

      /// Convenience function for writing success status line, header fields, and content.
      void write(const string_view content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap()) {
        write(StatusCode::success_ok, content, header);
      }

      /// Convenience function for writing success status line, header fields, and content.
      void write(std::istream &content, const CaseInsensitiveMultimap &header = CaseInsensitiveMultimap()) {
        write(StatusCode::success_ok, content, header);
      }

      /// Convenience function for writing success status line, and header fields.
      void write(const CaseInsensitiveMultimap &header) {
        write(StatusCode::success_ok, std::string(), header);
      }

      /// If set to true, force server to close the connection after the response have been sent.
      ///
      /// This is useful when implementing a HTTP/1.0-server sending content
      /// without specifying the content length.
      bool close_connection_after_response = false;
    };

    class Content : public std::istream {
      friend class ServerBase<socket_type>;

    public:
      std::size_t size() const noexcept {
        return streambuf.size();
      }
      /// Convenience function to return content as std::string.
      std::string string() const noexcept {
        return {asio::buffers_begin(streambuf.data()), asio::buffers_end(streambuf.data())};
      }

    private:
      asio::streambuf &streambuf;
      Content(asio::streambuf &streambuf) noexcept : std::istream(&streambuf), streambuf(streambuf) {}
    };

    class Request {
      friend class ServerBase<socket_type>;
      friend class Server<socket_type>;
      friend class Session;

      std::unique_ptr<asio::streambuf> streambuf;
      asio::streambuf content_streambuf;
      std::weak_ptr<Connection> connection;

      Request(const std::size_t max_request_streambuf_size, const std::shared_ptr<Connection> &connection_) noexcept
          : streambuf(new asio::streambuf(max_request_streambuf_size)), content_streambuf(max_request_streambuf_size), connection(connection_), content(content_streambuf) {}
      Request(const std::size_t max_request_streambuf_size, const std::shared_ptr<Connection> &connection_, std::unique_ptr<asio::streambuf> &&previous_streambuf) noexcept
          : streambuf(std::move(previous_streambuf)), content_streambuf(max_request_streambuf_size), connection(connection_), content(content_streambuf) {
      }

    public:
      std::string method, path, query_string, http_version;

      Content content;

      CaseInsensitiveMultimap header;

      /// Parameters captured by the router (e.g. params.get("id") for pattern "/users/:id").
      /// Values are non-owning views into the request path; they remain valid for the lifetime of this Request.
      RouteParams params;

      /// The time point when the request header was fully read.
      std::chrono::system_clock::time_point header_read_time;

      asio::ip::tcp::endpoint remote_endpoint() const noexcept {
        try {
          if(auto connection = this->connection.lock())
            return connection->socket->lowest_layer().remote_endpoint();
        }
        catch(...) {
        }
        return {};
      }

      asio::ip::tcp::endpoint local_endpoint() const noexcept {
        try {
          if(auto connection = this->connection.lock())
            return connection->socket->lowest_layer().local_endpoint();
        }
        catch(...) {
        }
        return {};
      }

      /// Returns query keys with percent-decoded values.
      CaseInsensitiveMultimap parse_query_string() const noexcept {
        return litehttp::QueryString::parse(query_string);
      }
    };

  protected:
    class Connection : public std::enable_shared_from_this<Connection> {
    public:
      template <typename... Args>
      Connection(std::shared_ptr<ScopeRunner> handler_runner_, Args &&...args) noexcept : handler_runner(std::move(handler_runner_)), socket(new socket_type(std::forward<Args>(args)...)), write_strand(get_executor(socket->lowest_layer())) {}

      std::shared_ptr<ScopeRunner> handler_runner;

      std::unique_ptr<socket_type> socket; // Socket must be unique_ptr since asio::ssl::stream<asio::ip::tcp::socket> is not movable

      /**
       * Needed for TLS communication where async_write could be called outside of the io_context runners.
       * For more information see https://stackoverflow.com/a/12801042.
       */
      strand write_strand;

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
      Session(std::size_t max_request_streambuf_size, std::shared_ptr<Connection> connection_) noexcept
          : connection(std::move(connection_)), request(new Request(max_request_streambuf_size, connection)) {}
      Session(std::size_t max_request_streambuf_size, std::shared_ptr<Connection> connection_, std::unique_ptr<asio::streambuf> &&previous_streambuf) noexcept
          : connection(std::move(connection_)), request(new Request(max_request_streambuf_size, connection, std::move(previous_streambuf))) {}

      std::shared_ptr<Connection> connection;
      std::shared_ptr<Request> request;
    };

  public:
    class Config {
      friend class ServerBase<socket_type>;

      Config(const unsigned short port) noexcept : port(port) {}

    public:
      /// Port number to use. Defaults to 80 for HTTP and 443 for HTTPS. Set to 0 get an assigned port.
      unsigned short port;
      /// If io_service is not set, number of threads that the server will use when start() is called.
      /// Defaults to 1 thread.
      std::size_t thread_pool_size = 1;
      /// Timeout on request completion. Defaults to 5 seconds.
      long timeout_request = 5;
      /// Timeout on request/response content completion. Defaults to 300 seconds.
      long timeout_content = 300;
      /// Maximum size of request stream buffer. Defaults to architecture maximum.
      /// Reaching this limit will result in a message_size error code.
      std::size_t max_request_streambuf_size = 8 * 1024 * 1024; // 8 MiB; raise if you accept bigger bodies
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

    /// Called on upgrade requests.
    std::function<void(std::unique_ptr<socket_type> &, std::shared_ptr<typename ServerBase<socket_type>::Request>)> on_upgrade;

    /// If you want to reuse an already created asio::io_service, store its pointer here before calling start().
    std::shared_ptr<io_context> io_service;

    /// Start the server.
    /// If io_service is not set, an internal io_service is created instead.
    /// The callback argument is called after the server is accepting connections,
    /// where its parameter contains the assigned port.
    void start(const std::function<void(unsigned short /*port*/)> &callback = nullptr) {
      std::unique_lock<std::mutex> lock(start_stop_mutex);
      router.freeze();

      asio::ip::tcp::endpoint endpoint;
      if(!config.address.empty())
        endpoint = asio::ip::tcp::endpoint(make_address(config.address), config.port);
      else
        endpoint = asio::ip::tcp::endpoint(asio::ip::tcp::v6(), config.port);

      if(!io_service) {
        io_service = std::make_shared<io_context>();
        internal_io_service = true;
      }

      if(!acceptor)
        acceptor.emplace(*io_service);
      try {
        acceptor->open(endpoint.protocol());
      }
      catch(const system_error &error) {
        if(error.code() == asio::error::address_family_not_supported && config.address.empty()) {
          endpoint = asio::ip::tcp::endpoint(asio::ip::tcp::v4(), config.port);
          acceptor->open(endpoint.protocol());
        }
        else
          throw;
      }
      acceptor->set_option(asio::socket_base::reuse_address(config.reuse_address));
      if(config.fast_open) {
#if defined(__linux__) && defined(TCP_FASTOPEN)
        const int qlen = 5; // This seems to be the value that is used in other examples.
        error_code ec;
        acceptor->set_option(asio::detail::socket_option::integer<IPPROTO_TCP, TCP_FASTOPEN>(qlen), ec);
#endif // End Linux
      }
      acceptor->bind(endpoint);

      after_bind();

      auto port = acceptor->local_endpoint().port();

      acceptor->listen();
      accept();

      if(internal_io_service && io_service->stopped())
        restart(*io_service);

      if(callback)
        post(*io_service, [callback, port] {
          callback(port);
        });

      if(internal_io_service) {
        std::vector<std::thread> workers;
        for(std::size_t c = 1; c < config.thread_pool_size; c++) {
          workers.emplace_back([this]() {
            this->io_service->run();
          });
        }

        lock.unlock();

        // Main thread
        if(config.thread_pool_size > 0)
          io_service->run();

        // Accept completions and handlers may still need start_stop_mutex during shutdown.
        for(auto &worker : workers)
          worker.join();
      }
    }

    /// Stop accepting new requests, and close current connections.
    void stop() noexcept {
      std::lock_guard<std::mutex> lock(start_stop_mutex);

      if(acceptor) {
        error_code ec;
        acceptor->close(ec);
        accept_retry_timer.reset();

        {
          std::scoped_lock lock2(connections->mutex);
          for(auto &connection : connections->set)
            connection->close();
          connections->set.clear();
        }

        if(internal_io_service)
          io_service->stop();

        // Preserve the frozen routes for restart. stop() does not join workers;
        // clearing here could destroy handlers that are still executing.
      }
    }

    virtual ~ServerBase() noexcept {
      handler_runner->stop();
      stop();
    }

  protected:
    std::mutex start_stop_mutex;

    bool internal_io_service = false;

    std::optional<asio::ip::tcp::acceptor> acceptor;
    std::shared_ptr<asio::steady_timer> accept_retry_timer;

    struct Connections {
      std::mutex mutex;
      std::unordered_set<Connection *> set;
    };
    std::shared_ptr<Connections> connections;

    std::shared_ptr<ScopeRunner> handler_runner;

    explicit ServerBase(unsigned short port) noexcept : config(port), connections(new Connections()), handler_runner(std::make_shared<ScopeRunner>()) {}

    virtual void after_bind() {}
    virtual void accept() = 0;

    void accept_after_delay() {
      std::lock_guard<std::mutex> guard(start_stop_mutex);
      if(!acceptor || !acceptor->is_open() || accept_retry_timer)
        return;

      accept_retry_timer = std::make_shared<asio::steady_timer>(*io_service, std::chrono::milliseconds(100));
      accept_retry_timer->async_wait([this, runner = handler_runner, timer = std::weak_ptr(accept_retry_timer)](const error_code &ec) {
        if(ec)
          return;
        auto lock = runner->continue_lock();
        if(!lock)
          return;

        std::lock_guard<std::mutex> guard(start_stop_mutex);
        // A ready completion can still be queued when stop() cancels the retry.
        if(!accept_retry_timer || timer.lock() != accept_retry_timer)
          return;
        accept_retry_timer.reset();
        this->accept();
      });
    }

    template <typename... Args>
    std::shared_ptr<Connection> create_connection(Args &&...args) noexcept {
      auto connections = this->connections;
      auto connection = std::shared_ptr<Connection>(new Connection(handler_runner, std::forward<Args>(args)...), [connections](Connection *connection) {
        {
          std::scoped_lock lock(connections->mutex);
          auto it = connections->set.find(connection);
          if(it != connections->set.end())
            connections->set.erase(it);
        }
        delete connection;
      });
      {
        std::scoped_lock lock(connections->mutex);
        connections->set.emplace(connection.get());
      }
      return connection;
    }

    void reject_request(const std::shared_ptr<Session> &session, StatusCode status, decltype(errc::protocol_error) error) {
      auto response = std::make_shared<Response>(typename Response::PassKey(), session, config.timeout_content);
      response->write(status, {{"Connection", "close"}});
      response->send([connection = session->connection](const error_code &) {
        connection->close();
      });
      if(on_error)
        on_error(session->request, make_error_code::make_error_code(error));
    }

    void read(const std::shared_ptr<Session> &session) {
      session->connection->set_timeout(config.timeout_request);
      asio::async_read_until(*session->connection->socket, *session->request->streambuf, "\r\n\r\n", [this, session](const error_code &ec, std::size_t bytes_transferred) {
        auto lock = session->connection->handler_runner->continue_lock();
        if(!lock)
          return;
        session->request->header_read_time = std::chrono::system_clock::now();

        if(!ec) {
          session->connection->set_timeout(this->config.timeout_content);
          // request->streambuf->size() is not necessarily the same as bytes_transferred, from Boost-docs:
          // "After a successful async_read_until operation, the streambuf may contain additional data beyond the delimiter"
          // The chosen solution is to extract lines from the stream directly when parsing the header. What is left of the
          // streambuf (maybe some bytes of the content) is appended to in the async_read-function below (for retrieving content).
          const std::size_t num_additional_bytes = session->request->streambuf->size() - bytes_transferred;

          std::istream istream(session->request->streambuf.get());
          if(!RequestMessage::parse(istream, session->request->method, session->request->path,
                                    session->request->query_string, session->request->http_version, session->request->header)) {
            reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
            return;
          }

          const auto transfer_encoding = HttpHeader::parse_transfer_encoding(session->request->header);
          const auto header_it = session->request->header.find("Content-Length");
          if(header_it != session->request->header.end()) {
            std::size_t content_length = 0;
            if(transfer_encoding != HttpHeader::TransferEncoding::None ||
               !HttpHeader::parse_content_length(session->request->header, content_length)) {
              reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
              return;
            }
            // Expose one canonical value to application handlers as well.
            auto lengths = session->request->header.equal_range("Content-Length");
            lengths.first->second = std::to_string(content_length);
            ++lengths.first;
            session->request->header.erase(lengths.first, lengths.second);
            if(content_length > session->request->streambuf->max_size()) {
              reject_request(session, StatusCode::client_error_payload_too_large, errc::message_size);
              return;
            }

            detail::move_bytes(*session->request->streambuf, session->request->content_streambuf,
                               std::min(content_length, num_additional_bytes));

            if(content_length > num_additional_bytes) {
              asio::async_read(*session->connection->socket, session->request->content_streambuf, asio::transfer_exactly(content_length - num_additional_bytes), [this, session](const error_code &ec, std::size_t /*bytes_transferred*/) {
                auto lock = session->connection->handler_runner->continue_lock();
                if(!lock)
                  return;

                if(!ec) {
                  this->find_resource(session);
                }
                else if(this->on_error) {
                  this->on_error(session->request, ec);
                }
              });
            }
            else {
              this->find_resource(session);
            }
          }
          else if(transfer_encoding == HttpHeader::TransferEncoding::Chunked) {
            auto &source = *session->request->streambuf;
            auto chunk_size_streambuf = std::make_shared<asio::streambuf>(
                std::max(source.size(), std::min(source.max_size(), detail::max_chunk_line_size)));

            // Move leftover bytes
            detail::move_all_bytes(source, *chunk_size_streambuf);

            this->read_chunked_transfer_encoded(session, chunk_size_streambuf);
          }
          else if(transfer_encoding == HttpHeader::TransferEncoding::None)
            this->find_resource(session);
          else if(transfer_encoding == HttpHeader::TransferEncoding::Unsupported)
            reject_request(session, StatusCode::server_error_not_implemented, errc::protocol_error);
          else
            reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
        }
        else if(this->on_error)
          this->on_error(session->request, ec);
      });
    }

    void read_chunked_trailers(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &trailers, std::size_t consumed = 0) {
      asio::async_read_until(*session->connection->socket, *trailers, "\r\n", [this, session, trailers, consumed](const error_code &ec, std::size_t bytes_transferred) {
        auto lock = session->connection->handler_runner->continue_lock();
        if(!lock)
          return;
        if(ec) {
          if(ec == error::not_found)
            reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          else {
            session->connection->close();
            if(on_error)
              on_error(session->request, ec);
          }
          return;
        }
        if(bytes_transferred > trailers->max_size() - consumed) {
          reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          return;
        }
        std::istream stream(trailers.get());
        std::string line;
        std::getline(stream, line);
        if(line.empty() || line.back() != '\r' || line.size() + 1 != bytes_transferred) {
          reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          return;
        }
        line.pop_back();
        if(line.empty()) {
          // Only bytes after the complete trailer section belong to the next request.
          detail::move_all_bytes(*trailers, *session->request->streambuf);
          find_resource(session);
        }
        else if(!HttpHeader::valid_trailer_field(line))
          reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
        else
          read_chunked_trailers(session, trailers, consumed + bytes_transferred);
      });
    }

    void read_chunked_transfer_encoded(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &chunk_size_streambuf) {
      asio::async_read_until(*session->connection->socket, *chunk_size_streambuf, '\n', [this, session, chunk_size_streambuf](const error_code &ec, std::size_t bytes_transferred) {
        auto lock = session->connection->handler_runner->continue_lock();
        if(!lock)
          return;

        if(ec || bytes_transferred > detail::max_chunk_line_size) {
          if(!ec || ec == error::not_found)
            reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          else if(on_error)
            on_error(session->request, ec);
          return;
        }

        std::istream stream(chunk_size_streambuf.get());
        std::string line;
        std::getline(stream, line);
        const auto parsed_size = HttpHeader::parse_chunk_size(line);
        if(!parsed_size) {
          reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          return;
        }

        const auto chunk_size = *parsed_size;
        auto &source = *chunk_size_streambuf;
        if(chunk_size == 0) {
          auto trailers = std::make_shared<asio::streambuf>(session->request->streambuf->max_size());
          detail::move_all_bytes(source, *trailers);
          read_chunked_trailers(session, trailers);
          return;
        }

        auto &target = session->request->content_streambuf;
        if(chunk_size > target.max_size() - target.size()) {
          reject_request(session, StatusCode::client_error_payload_too_large, errc::message_size);
          return;
        }

        auto read_terminator = [this, session, chunk_size_streambuf] {
          detail::read_chunk_terminator(*session->connection->socket, chunk_size_streambuf, [this, session, chunk_size_streambuf](const error_code &ec) {
            auto lock = session->connection->handler_runner->continue_lock();
            if(!lock)
              return;
            if(!ec)
              read_chunked_transfer_encoded(session, chunk_size_streambuf);
            else if(ec == make_error_code::make_error_code(errc::protocol_error))
              reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
            else if(on_error)
              on_error(session->request, ec);
          });
        };

        const auto buffered = std::min(chunk_size, source.size());
        detail::move_bytes(source, target, buffered);
        if(buffered == chunk_size)
          read_terminator();
        else
          asio::async_read(*session->connection->socket, target, asio::transfer_exactly(chunk_size - buffered),
                           [this, session, read_terminator](const error_code &ec, std::size_t) {
                             auto lock = session->connection->handler_runner->continue_lock();
                             if(!lock)
                               return;
                             if(!ec)
                               read_terminator();
                             else if(on_error)
                               on_error(session->request, ec);
                           });
      });
    }

    void find_resource(const std::shared_ptr<Session> &session) {
      // Upgrade connection
      if(on_upgrade) {
        auto it = session->request->header.find("Upgrade");
        if(it != session->request->header.end()) {
          // remove connection from connections
          {
            std::scoped_lock lock(connections->mutex);
            auto it2 = connections->set.find(session->connection.get());
            if(it2 != connections->set.end())
              connections->set.erase(it2);
          }

          session->connection->cancel_timeout();
          on_upgrade(session->connection->socket, session->request);
          return;
        }
      }

      // 1. Perform segment-trie routing.
      auto match = router.match(parse_method(session->request->method),
                                session->request->path,
                                session->request->params);
      if(match.handler) {
        write(session, *match.handler);
        return;
      }

      // 2. CORS preflight priority: dispatch OPTIONS to default_resource before
      //    emitting a 405, so that a global CORS handler registered as
      //    default_resource["OPTIONS"] can service preflight requests for paths
      //    that only register e.g. GET.
      if(session->request->method == "OPTIONS") {
        auto it = default_resource.find("OPTIONS");
        if(it != default_resource.end()) {
          write(session, it->second);
          return;
        }
      }

      // 3. If the path is known but the requested method is not registered,
      //    respond with 405 Method Not Allowed and an Allow header (RFC 9110 §15.5.6).
      if(match.allowed) {
        auto response = make_response(session);
        CaseInsensitiveMultimap header;
        header.emplace("Content-Type", "text/plain");
        header.emplace("Allow", allow_header_value(match.allowed));
        response->write(StatusCode::client_error_method_not_allowed, "Method Not Allowed", header);
        return;
      }

      // 4. Fall back to default_resource (e.g. a catch-all 404 logger or static file server).
      {
        auto it = default_resource.find(session->request->method);
        if(it != default_resource.end()) {
          write(session, it->second);
          return;
        }
      }

      // 5. No match at all — return 404.
      auto response = make_response(session);
      CaseInsensitiveMultimap header;
      header.emplace("Content-Type", "text/plain");
      response->write(StatusCode::client_error_not_found, "Not Found", header);
    }

    /// Creates a Response that is sent (and keep-alive handled) when the last
    /// reference to the returned pointer is dropped.
    std::shared_ptr<Response> make_response(const std::shared_ptr<Session> &session) {
      auto response = std::make_shared<Response>(typename Response::PassKey(), session, config.timeout_content);

      struct SendOnScopeExit {
        std::shared_ptr<Response> response;
        ServerBase *server{};

        ~SendOnScopeExit() {
          if(response && !response->aborted.load(std::memory_order_relaxed)) {
            auto cb = [server = this->server, response = this->response](const error_code &ec) {
              response->session->connection->cancel_timeout();
              if(!ec) {
                if(response->close_connection_after_response)
                  return;

                auto range = response->session->request->header.equal_range("Connection");
                for(auto it = range.first; it != range.second; ++it) {
                  if(case_insensitive_equal(it->second, "close"))
                    return;
                  if(case_insensitive_equal(it->second, "keep-alive")) {
                    auto new_session = std::make_shared<Session>(server->config.max_request_streambuf_size, response->session->connection, std::move(response->session->request->streambuf));
                    server->read(new_session);
                    return;
                  }
                }
                if(response->session->request->http_version >= "1.1") {
                  auto new_session = std::make_shared<Session>(server->config.max_request_streambuf_size, response->session->connection, std::move(response->session->request->streambuf));
                  server->read(new_session);
                }
              }
              else if(server->on_error) {
                server->on_error(response->session->request, ec);
              }
            };
            response->send(cb);
          }
        }
      };

      auto sentinel = std::make_shared<SendOnScopeExit>();
      sentinel->response = response;
      sentinel->server = this;
      return std::shared_ptr<Response>(sentinel, response.get());
    }

    void write(const std::shared_ptr<Session> &session,
               const handler_type &resource_function) {
      auto response = make_response(session);

      try {
        resource_function(response, session->request);
      }
      catch(...) {
        if(response->response_started) {
          response->abort();
        }
        else if(response->size() == 0) {
          response->write(StatusCode::server_error_internal_server_error);
        }
        else {
          response->close_connection_after_response = true; // partial response: can't recover, close
        }
        if(on_error) {
          on_error(session->request, make_error_code::make_error_code(errc::operation_canceled));
        }
      }
    }
  };

  template <class socket_type>
  class Server : public ServerBase<socket_type> {};

  using HTTP = asio::ip::tcp::socket;

  template <>
  class Server<HTTP> : public ServerBase<HTTP> {
  public:
    /// Constructs a server object.
    Server() noexcept : ServerBase<HTTP>::ServerBase(80) {}

  protected:
    void accept() override {
      auto connection = create_connection(*io_service);

      acceptor->async_accept(*connection->socket, [this, connection](const error_code &ec) {
        auto lock = connection->handler_runner->continue_lock();
        if(!lock)
          return;

        // Start accepting a new connection (unless io_service has been stopped).
        // Back off briefly on real errors (EMFILE, ENFILE, ENOBUFS, ...) to avoid a busy loop.
        if(ec != error::operation_aborted) {
          if(!ec || ec == error::connection_aborted)
            this->accept();
          else
            this->accept_after_delay();
        }

        auto session = std::make_shared<Session>(config.max_request_streambuf_size, connection);

        if(!ec) {
          asio::ip::tcp::no_delay option(true);
          error_code ec;
          session->connection->socket->set_option(option, ec);

          this->read(session);
        }
        else if(this->on_error)
          this->on_error(session->request, ec);
      });
    }
  };
} // namespace litehttp

#endif /* LITEHTTPCPP_SERVER_HTTP_HPP */
