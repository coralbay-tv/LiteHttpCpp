#ifndef LITEHTTPCPP_DETAIL_SERVER_BASE_IPP
#define LITEHTTPCPP_DETAIL_SERVER_BASE_IPP

#include <boost/core/ignore_unused.hpp>
#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <vector>

namespace litehttp {
  namespace detail {
    class RequestHeaderBuffer {
      asio::streambuf &buffer;
      std::size_t limit;

    public:
      using const_buffers_type = asio::streambuf::const_buffers_type;
      using mutable_buffers_type = asio::streambuf::mutable_buffers_type;

      // Pipelined bytes may already be buffered after a chunked request.
      // Keep those bytes available without permitting further reads past the limit.
      RequestHeaderBuffer(asio::streambuf &buffer, std::size_t limit) noexcept
          : buffer(buffer), limit(std::max(limit, buffer.size())) {}

      std::size_t size() const noexcept { return buffer.size(); }
      std::size_t max_size() const noexcept { return limit; }
      std::size_t capacity() const noexcept { return std::min(limit, buffer.capacity()); }
      const_buffers_type data() const noexcept { return buffer.data(); }
      mutable_buffers_type prepare(std::size_t size) { return buffer.prepare(size); }
      void commit(const std::size_t size) noexcept { buffer.commit(size); }
      void consume(const std::size_t size) noexcept { buffer.consume(size); }
    };

    class RequestHeaderEnd {
      std::size_t line_size = 0;
      bool trailing_cr = false;

    public:
      using Iterator = asio::buffers_iterator<const_buffer>;
      using result_type = std::pair<Iterator, bool>;

      result_type operator()(Iterator begin, Iterator end) {
        for(auto it = begin; it != end; ++it) {
          if(*it == '\n') {
            // Stop at the blank line or at a line ending the parser will reject.
            if(!trailing_cr || line_size == 1)
              return {++it, true};
            line_size = 0;
          }
          else
            ++line_size;
          trailing_cr = *it == '\r';
        }
        return {end, false};
      }
    };
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::abort() {
    aborted.store(true, std::memory_order_relaxed);
    streambuf->consume(streambuf->size());
    auto self = this->shared_from_this();
    post(session->connection->write_strand, [self] {
      self->session->connection->close();
      // An active write still owns the front buffer through send_queue.
      // Its completion will cancel callbacks and discard the queue safely.
    });
  }

  template <class socket_type>
  bool ServerBase<socket_type>::Response::allows_body(StatusCode status_code) const noexcept {
    return status_code != StatusCode::success_no_content && status_code != StatusCode::redirection_not_modified &&
           (!session || session->request->method != "HEAD");
  }

  template <class socket_type>
  template <typename size_type>
  void ServerBase<socket_type>::Response::write_headers(StatusCode status_code, const CaseInsensitiveMultimap &header, size_type size) {
    for(const auto &[name, value] : header) {
      if(name.empty() || !std::ranges::all_of(name, detail::is_http_token_char))
        throw std::invalid_argument("Invalid response header name");
      if(value.find_first_of(std::string_view("\r\n\0", 3)) != std::string::npos)
        throw std::invalid_argument("Invalid response header value");
    }
    response_requests_close = response_requests_close || detail::has_connection_option(header, "close");
    *this << "HTTP/1.1 " << litehttp::status_code(status_code) << "\r\n";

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
      else if(!event_stream && detail::case_insensitive_equal(field.first, "content-type")) {
        const std::string_view content_type(field.second);
        const auto media_type = content_type.substr(0, content_type.find(';'));
        event_stream = detail::case_insensitive_equal(detail::trim_http_whitespace(media_type), "text/event-stream");
      }

      *this << field.first << ": " << field.second << "\r\n";
    }
    if(allows_body(status_code) && !content_length_written && !chunked_transfer_encoding && !event_stream && !close_connection_after_response)
      *this << "Content-Length: " << size << "\r\n\r\n";
    else
      *this << "\r\n";
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::send_next_on_strand() {
    if(send_queue.empty()) {
      send_in_progress = false;
      return;
    }
    if(aborted.load(std::memory_order_relaxed)) {
      handle_error_on_strand(error::operation_aborted);
      return;
    }

    const auto &entry = send_queue.front();
    const bool has_bytes = entry.buffer->size() != 0;
    const bool ends_handler_phase = has_bytes || entry.final;
    auto &connection = *session->connection;
    const bool can_send = ends_handler_phase ? connection.start_send_timeout(has_bytes ? timeout_content : 0)
                                             : !connection.handler_timed_out();
    if(!can_send) {
      handle_error_on_strand(error::operation_aborted);
      return;
    }

    send_in_progress = true;
    auto buffer = entry.buffer->data();
    auto self = this->shared_from_this();

    asio::async_write(*session->connection->socket, buffer,
                      bind_executor(session->connection->write_strand,
                                    [self, has_bytes](const error_code &ec, std::size_t /*bytes_transferred*/) {
                                      if(has_bytes)
                                        self->session->connection->cancel_timeout();
                                      auto lock = self->session->connection->handler_runner->continue_lock();
                                      if(!lock) {
                                        // Server is shutting down. Drop pending sends. This also breaks the
                                        // Response -> send_queue -> callback -> Response reference cycle.
                                        self->send_queue.clear();
                                        self->send_in_progress = false;
                                        return;
                                      }

                                      // We're on write_strand, no mutex needed!
                                      if(const bool is_aborted = self->aborted.load(std::memory_order_relaxed) ||
                                                                (!has_bytes && self->session->connection->handler_timed_out());
                                         !ec && !is_aborted) {
                                        // 1. Take ownership of the callback
                                        auto callback = std::move(self->send_queue.front().callback);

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

  template <class socket_type>
  void ServerBase<socket_type>::Response::handle_error_on_strand(const error_code &ec) {
    // Call all remaining callbacks with error
    for(auto &entry : send_queue) {
      if(entry.callback) {
        entry.callback(ec);
      }
    }
    send_queue.clear();
    send_in_progress = false;
  }

  template <class socket_type>
  ServerBase<socket_type>::Response::Response(PassKey pk, std::shared_ptr<Session> session_, long timeout_content) noexcept
      : std::ostream(nullptr), session(std::move(session_)), timeout_content(timeout_content) {
    boost::ignore_unused(pk);
    rdbuf(streambuf.get());
  }

  template <class socket_type>
  std::size_t ServerBase<socket_type>::Response::size() const noexcept {
    return streambuf ? streambuf->size() : 0;
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::send(std::function<void(const error_code &)> callback) noexcept {
    if(!streambuf) {
      queue_send(nullptr, std::move(callback));
      return;
    }

    // Mark commitment before posting: another runner may send these bytes
    // before the calling handler returns or throws.
    if(streambuf->size() != 0)
      response_started = true;
    auto streambuf_to_send = std::exchange(streambuf, std::make_shared<asio::streambuf>());
    rdbuf(streambuf.get());
    queue_send(std::move(streambuf_to_send), std::move(callback));
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::send_final(std::function<void(const error_code &)> callback) noexcept {
    // The last handler-owned response pointer has been released. Detach the
    // stream without changing its exception state, then queue its final bytes.
    set_rdbuf(nullptr);
    queue_send(std::move(streambuf), std::move(callback), true);
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::queue_send(std::shared_ptr<asio::streambuf> buffer, std::function<void(const error_code &)> callback, bool final) noexcept {
    auto self = this->shared_from_this();

    // ALL access to send_queue happens on write_strand - no mutex needed!
    post(session->connection->write_strand, [self, buffer = std::move(buffer), callback = std::move(callback), final]() mutable {
      auto lock = self->session->connection->handler_runner->continue_lock();
      if(!lock)
        return;
      if(!buffer || self->aborted.load(std::memory_order_relaxed)) {
        if(callback)
          callback(error::operation_aborted);
        return;
      }
      self->send_queue.emplace_back(std::move(buffer), std::move(callback), final);

      if(!self->send_in_progress)
        self->send_next_on_strand();
    });
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(const char_type *ptr, const std::streamsize n) {
    std::ostream::write(ptr, n);
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(const StatusCode status_code, const CaseInsensitiveMultimap &header) {
    write_headers(status_code, header, 0);
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(const StatusCode status_code, string_view content, const CaseInsensitiveMultimap &header) {
    write_headers(status_code, header, content.size());
    if(allows_body(status_code) && !content.empty())
      *this << content;
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(const StatusCode status_code, std::istream &content, const CaseInsensitiveMultimap &header) {
    if(!allows_body(status_code)) {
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
    write_headers(status_code, header, size);
    if(size)
      *this << content.rdbuf();
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(const string_view content, const CaseInsensitiveMultimap &header) {
    write(StatusCode::success_ok, content, header);
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(std::istream &content, const CaseInsensitiveMultimap &header) {
    write(StatusCode::success_ok, content, header);
  }

  template <class socket_type>
  void ServerBase<socket_type>::Response::write(const CaseInsensitiveMultimap &header) {
    write(StatusCode::success_ok, header);
  }

  template <class socket_type>
  std::size_t ServerBase<socket_type>::Content::size() const noexcept {
    return streambuf ? streambuf->size() : 0;
  }

  template <class socket_type>
  std::string ServerBase<socket_type>::Content::string() const noexcept {
    if(!streambuf)
      return {};
    return {asio::buffers_begin(streambuf->data()), asio::buffers_end(streambuf->data())};
  }

  template <class socket_type>
  ServerBase<socket_type>::Content::Content(std::size_t max_size) noexcept
      : std::istream(nullptr), max_size(max_size) {
    rdbuf(&empty_buffer);
  }

  template <class socket_type>
  asio::streambuf &ServerBase<socket_type>::Content::body_buffer() {
    if(!streambuf) {
      streambuf.emplace(max_size);
      rdbuf(&*streambuf);
    }
    return *streambuf;
  }

  template <class socket_type>
  ServerBase<socket_type>::Request::Request(std::size_t max_request_streambuf_size, const std::shared_ptr<Connection> &connection_) noexcept
      : Request(PassKey{}, max_request_streambuf_size, connection_, std::make_unique<asio::streambuf>(max_request_streambuf_size)) {}

  template <class socket_type>
  ServerBase<socket_type>::Request::Request(PassKey, std::size_t max_request_streambuf_size, const std::shared_ptr<Connection> &connection_,
                                                   std::unique_ptr<asio::streambuf> &&previous_streambuf) noexcept
      : streambuf(std::move(previous_streambuf)), connection(connection_), content(max_request_streambuf_size) {
  }

  template <class socket_type>
  asio::ip::tcp::endpoint ServerBase<socket_type>::Request::remote_endpoint() const noexcept {
    try {
      if(auto connection = this->connection.lock())
        return connection->socket->lowest_layer().remote_endpoint();
    }
    catch(...) {
    }
    return {};
  }

  template <class socket_type>
  asio::ip::tcp::endpoint ServerBase<socket_type>::Request::local_endpoint() const noexcept {
    try {
      if(auto connection = this->connection.lock())
        return connection->socket->lowest_layer().local_endpoint();
    }
    catch(...) {
    }
    return {};
  }

  template <class socket_type>
  CaseInsensitiveMultimap ServerBase<socket_type>::Request::parse_query_string() const noexcept {
    return litehttp::QueryString::parse(query_string);
  }

  template <class socket_type>
  template <typename... Args>
  ServerBase<socket_type>::Connection::Connection(std::shared_ptr<ScopeRunner> handler_runner_, Args &&...args) noexcept
      : handler_runner(std::move(handler_runner_)), socket(new socket_type(std::forward<Args>(args)...)), write_strand(get_executor(socket->lowest_layer())) {}

  template <class socket_type>
  void ServerBase<socket_type>::Connection::close() noexcept {
    timeout.close(socket->lowest_layer());
  }

  template <class socket_type>
  void ServerBase<socket_type>::Connection::set_timeout(long seconds) noexcept {
    timeout.set(*this, seconds);
  }

  template <class socket_type>
  bool ServerBase<socket_type>::Connection::start_send_timeout(long seconds) noexcept {
    return timeout.set(*this, seconds);
  }

  template <class socket_type>
  void ServerBase<socket_type>::Connection::set_handler_timeout(long seconds) noexcept {
    timeout.set(*this, seconds, +[](Connection &connection) noexcept {
      // The timer mutex has been released. stop() takes the registry mutex first.
      if(auto registry = connection.registry.lock())
        registry->remove(&connection);
    });
  }

  template <class socket_type>
  bool ServerBase<socket_type>::Connection::handler_timed_out() noexcept {
    return timeout.is_terminal();
  }

  template <class socket_type>
  void ServerBase<socket_type>::Connection::cancel_timeout() noexcept {
    timeout.cancel();
  }

  template <class socket_type>
  ServerBase<socket_type>::Session::Session(std::size_t max_request_streambuf_size, std::shared_ptr<Connection> connection_) noexcept
      : Session(max_request_streambuf_size, std::move(connection_), std::make_unique<asio::streambuf>(max_request_streambuf_size)) {}

  template <class socket_type>
  ServerBase<socket_type>::Session::Session(std::size_t max_request_streambuf_size, std::shared_ptr<Connection> connection_, std::unique_ptr<asio::streambuf> &&previous_streambuf) noexcept
      : connection(std::move(connection_)),
        request(std::make_shared<Request>(typename Request::PassKey{}, max_request_streambuf_size, connection, std::move(previous_streambuf))) {}

  template <class socket_type>
  ServerBase<socket_type>::Config::Config(const unsigned short port) noexcept
      : port(port) {}

  template <class socket_type>
  void ServerBase<socket_type>::Connections::remove(Connection *connection) {
    std::scoped_lock lock(mutex);
    auto it = sockets.find(connection);
    if(it != sockets.end()) {
      active -= it->second;
      sockets.erase(it);
    }
  }

  template <class socket_type>
  void ServerBase<socket_type>::start(const std::function<void(unsigned short /*port*/)> &callback) {
    std::unique_lock<std::mutex> lock(start_stop_mutex);
    router.freeze();

    asio::ip::tcp::endpoint endpoint;
    if(!config.address.empty())
      endpoint = asio::ip::tcp::endpoint(litehttp::make_address(config.address), config.port);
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
    try {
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
    }
    catch(...) {
      error_code ignored;
      acceptor->close(ignored);
      throw;
    }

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

  template <class socket_type>
  void ServerBase<socket_type>::stop() noexcept {
    std::lock_guard<std::mutex> lock(start_stop_mutex);

    if(acceptor) {
      error_code ec;
      acceptor->close(ec);
      accept_retry_timer.reset();

      {
        std::scoped_lock lock2(connections->mutex);
        for(const auto &[connection, admitted] : connections->sockets)
          connection->close();
        connections->sockets.clear();
        connections->active = 0;
      }

      if(internal_io_service)
        io_service->stop();

      // Preserve the frozen routes for restart. stop() does not join workers;
      // clearing here could destroy handlers that are still executing.
    }
  }

  template <class socket_type>
  ServerBase<socket_type>::~ServerBase() noexcept {
    handler_runner->stop();
    stop();
  }

  template <class socket_type>
  ServerBase<socket_type>::ServerBase(unsigned short port) noexcept
      : config(port), connections(std::make_shared<Connections>()), handler_runner(std::make_shared<ScopeRunner>()) {}

  template <class socket_type>
  void ServerBase<socket_type>::after_bind() {}

  template <class socket_type>
  void ServerBase<socket_type>::accept_after_delay() {
    std::lock_guard guard(start_stop_mutex);
    if(!acceptor || !acceptor->is_open() || accept_retry_timer)
      return;

    accept_retry_timer = std::make_shared<asio::steady_timer>(*io_service, std::chrono::milliseconds(100));
    accept_retry_timer->async_wait([this, runner = handler_runner, timer = std::weak_ptr(accept_retry_timer)](const error_code &ec) {
      if(ec)
        return;
      auto lock = runner->continue_lock();
      if(!lock)
        return;

      std::lock_guard guard(start_stop_mutex);
      // A ready completion can still be queued when stop() cancels the retry.
      if(!accept_retry_timer || timer.lock() != accept_retry_timer)
        return;
      accept_retry_timer.reset();
      this->accept();
    });
  }

  template <class socket_type>
  template <typename... Args>
  std::shared_ptr<typename ServerBase<socket_type>::Connection> ServerBase<socket_type>::create_connection(Args &&...args) noexcept {
    auto connections = this->connections;
    auto connection = std::shared_ptr<Connection>(new Connection(handler_runner, std::forward<Args>(args)...), [connections](Connection *connection) {
      connections->remove(connection);
      delete connection;
    });
    connection->registry = connections;
    {
      std::scoped_lock lock(connections->mutex);
      connections->sockets.emplace(connection.get(), false);
    }
    return connection;
  }

  template <class socket_type>
  bool ServerBase<socket_type>::admit_connection(Connection *connection) {
    std::scoped_lock lock(connections->mutex);
    auto it = connections->sockets.find(connection);
    if(it == connections->sockets.end() || (config.max_connections != 0 && connections->active >= config.max_connections))
      return false;
    it->second = true;
    ++connections->active;
    return true;
  }

  template <class socket_type>
  std::shared_ptr<typename ServerBase<socket_type>::Session> ServerBase<socket_type>::make_session(const std::shared_ptr<Connection> &connection) {
    const auto wire_limit = std::max(config.max_header_size, config.max_request_streambuf_size);
    return std::make_shared<Session>(config.max_request_streambuf_size, connection, std::make_unique<asio::streambuf>(wire_limit));
  }

  template <class socket_type>
  void ServerBase<socket_type>::reject_request(const std::shared_ptr<Session> &session, StatusCode status, decltype(errc::protocol_error) error) {
    session->connection->cancel_timeout();
    auto response = std::make_shared<Response>(typename Response::PassKey(), session, config.timeout_content);
    response->write(status, {{"Connection", "close"}});
    response->send([connection = session->connection](const error_code &) {
      connection->close();
    });
    if(on_error)
      on_error(session->request, make_error_code::make_error_code(error));
  }

  template <class socket_type>
  template <typename StartRead>
  void ServerBase<socket_type>::read_body(const std::shared_ptr<Session> &session, bool expect_continue, StartRead start_read) {
    if(!expect_continue) {
      session->connection->set_timeout(config.timeout_content);
      start_read();
      return;
    }

    auto response = std::make_shared<Response>(typename Response::PassKey(), session, config.timeout_content);
    *response << "HTTP/1.1 100 Continue\r\n\r\n";
    response->send([this, session, start_read = std::move(start_read)](const error_code &ec) {
      if(ec) {
        if(on_error)
          on_error(session->request, ec);
        return;
      }
      session->connection->set_timeout(config.timeout_content);
      start_read();
    });
  }

  template <class socket_type>
  void ServerBase<socket_type>::read(const std::shared_ptr<Session> &session) {
    session->connection->set_timeout(config.timeout_request);
    asio::async_read_until(*session->connection->socket, detail::RequestHeaderBuffer(*session->request->streambuf, config.max_header_size),
                           detail::RequestHeaderEnd(), [this, session](const error_code &ec, std::size_t bytes_transferred) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;
      session->connection->cancel_timeout();
      session->request->header_read_time = std::chrono::system_clock::now();

      if(ec == error::not_found || (!ec && bytes_transferred > config.max_header_size)) {
        reject_request(session, StatusCode::client_error_request_header_fields_too_large, errc::message_size);
        return;
      }
      if(!ec) {
        // request->streambuf->size() is not necessarily the same as bytes_transferred, from Boost-docs:
        // "After a successful async_read_until operation, the streambuf may contain additional data beyond the delimiter"
        // The chosen solution is to extract lines from the stream directly when parsing the header. What is left of the
        // streambuf (maybe some bytes of the content) is appended to in the async_read-function below (for retrieving content).
        const std::size_t num_additional_bytes = session->request->streambuf->size() - bytes_transferred;

        std::istream istream(session->request->streambuf.get());
        auto &request = *session->request;
        const auto result = RequestMessage::parse_with_header_limit(istream, request.method, request.path, request.query_string,
                                                                    request.http_version, request.header, config.max_header_count);
        if(result == RequestMessage::ParseResult::too_many_headers) {
          reject_request(session, StatusCode::client_error_request_header_fields_too_large, errc::message_size);
          return;
        }
        if(result != RequestMessage::ParseResult::success) {
          reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          return;
        }
        if(request.http_version != "1.0" && request.http_version != "1.1") {
          reject_request(session, StatusCode::server_error_http_version_not_supported, errc::protocol_error);
          return;
        }
        const auto [host, host_end] = request.header.equal_range("Host");
        const bool missing_host = host == host_end;
        if((missing_host && request.http_version == "1.1") ||
           (!missing_host && (host->second.empty() || std::next(host) != host_end))) {
          reject_request(session, StatusCode::client_error_bad_request, errc::protocol_error);
          return;
        }

        bool expect_continue = false;
        if(request.http_version == "1.1") {
          const auto [first, last] = request.header.equal_range("Expect");
          for(auto it = first; it != last; ++it) {
            if(!detail::case_insensitive_equal(it->second, "100-continue")) {
              reject_request(session, StatusCode::client_error_expectation_failed, errc::protocol_error);
              return;
            }
            expect_continue = true;
          }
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
          if(content_length > request.content.max_size) {
            reject_request(session, StatusCode::client_error_payload_too_large, errc::message_size);
            return;
          }
          if(content_length == 0) {
            this->find_resource(session);
            return;
          }

          auto &target = request.content.body_buffer();
          detail::move_bytes(*session->request->streambuf, target,
                             std::min(content_length, num_additional_bytes));

          if(content_length > num_additional_bytes) {
            read_body(session, expect_continue, [this, session, remaining = content_length - num_additional_bytes] {
              asio::async_read(*session->connection->socket, session->request->content.body_buffer(), asio::transfer_exactly(remaining),
                               [this, session](const error_code &ec, std::size_t) {
                auto lock = session->connection->handler_runner->continue_lock();
                if(!lock)
                  return;
                if(!ec)
                  find_resource(session);
                else if(on_error)
                  on_error(session->request, ec);
              });
            });
          }
          else {
            this->find_resource(session);
          }
        }
        else if(transfer_encoding == HttpHeader::TransferEncoding::Chunked) {
          auto &source = *session->request->streambuf;
          auto chunk_size_streambuf = std::make_shared<asio::streambuf>(
              std::max(source.size(), std::min(config.max_request_streambuf_size, detail::max_chunk_line_size)));

          // Move leftover bytes
          detail::move_all_bytes(source, *chunk_size_streambuf);

          read_body(session, expect_continue, [this, session, chunk_size_streambuf] {
            read_chunked_transfer_encoded(session, chunk_size_streambuf);
          });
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

  template <class socket_type>
  void ServerBase<socket_type>::read_chunked_trailers(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &trailers, std::size_t consumed) {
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
      if(bytes_transferred > config.max_request_streambuf_size - consumed) {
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

  template <class socket_type>
  void ServerBase<socket_type>::read_chunked_transfer_encoded(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &chunk_size_streambuf) {
    asio::async_read_until(*session->connection->socket, *chunk_size_streambuf, '\n', [this, session, chunk_size_streambuf](const error_code &ec, std::size_t bytes_transferred) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;

      if(ec || bytes_transferred > std::min(config.max_request_streambuf_size, detail::max_chunk_line_size)) {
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
        auto trailers = std::make_shared<asio::streambuf>(std::max(source.size(), config.max_request_streambuf_size));
        detail::move_all_bytes(source, *trailers);
        read_chunked_trailers(session, trailers);
        return;
      }

      auto &content = session->request->content;
      if(chunk_size > content.max_size - content.size()) {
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

      auto &target = content.body_buffer();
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

  template <class socket_type>
  void ServerBase<socket_type>::find_resource(const std::shared_ptr<Session> &session) {
    session->connection->cancel_timeout();
    const auto &request = *session->request;
    if(on_upgrade && request.http_version == "1.1" && request.header.contains("Upgrade") &&
       detail::has_connection_option(request.header, "upgrade")) {
      connections->remove(session->connection.get());
      on_upgrade(session->connection->socket, session->request);
      return;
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

  template <class socket_type>
  std::shared_ptr<typename ServerBase<socket_type>::Response> ServerBase<socket_type>::make_response(const std::shared_ptr<Session> &session) {
    auto response = std::make_shared<Response>(typename Response::PassKey(), session, config.timeout_content);

    struct SendOnScopeExit {
      std::shared_ptr<Response> response;
      ServerBase *server{};

      ~SendOnScopeExit() {
        if(response && !response->aborted.load(std::memory_order_relaxed)) {
          auto cb = [server = this->server, response = this->response](const error_code &ec) {
            if(!ec) {
              const auto &request = *response->session->request;
              if(response->close_connection_after_response || response->response_requests_close ||
                 detail::has_connection_option(request.header, "close"))
                return;

              if(request.http_version >= "1.1" || detail::has_connection_option(request.header, "keep-alive")) {
                auto new_session = std::make_shared<Session>(server->config.max_request_streambuf_size, response->session->connection, std::move(response->session->request->streambuf));
                server->read(new_session);
              }
            }
            else if(server->on_error) {
              server->on_error(response->session->request, ec);
            }
          };
          response->send_final(std::move(cb));
        }
      }
    };

    auto sentinel = std::make_shared<SendOnScopeExit>();
    sentinel->response = response;
    sentinel->server = this;
    return std::shared_ptr<Response>(sentinel, response.get());
  }

  template <class socket_type>
  void ServerBase<socket_type>::write(const std::shared_ptr<Session> &session,
                                             const handler_type &resource_function) {
    auto response = make_response(session);

    session->connection->set_handler_timeout(config.timeout_handler);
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

} // namespace litehttp

#endif // LITEHTTPCPP_DETAIL_SERVER_BASE_IPP
