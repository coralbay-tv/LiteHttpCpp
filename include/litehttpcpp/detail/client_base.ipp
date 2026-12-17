#ifndef LITEHTTPCPP_DETAIL_CLIENT_BASE_IPP
#define LITEHTTPCPP_DETAIL_CLIENT_BASE_IPP

#include <algorithm>
#include <exception>
#include <future>
#include <ostream>
#include <string_view>
#include <thread>

namespace litehttp {
  namespace detail {
    void write_content_length_if_needed(std::ostream &stream, const CaseInsensitiveMultimap &header, auto length) {
      if(length > 0 && header.find("Content-Length") == header.end() &&
         HttpHeader::parse_transfer_encoding(header) != HttpHeader::TransferEncoding::Chunked)
        stream << "Content-Length: " << length << "\r\n";
    }
  } // namespace detail

  template <class socket_type>
  std::shared_ptr<typename ClientBase<socket_type>::Response> ClientBase<socket_type>::request(
      std::string_view method, std::string_view path, string_view content, const CaseInsensitiveMultimap &header) {
    return sync_request(method, path, content, header);
  }

  template <class socket_type>
  std::shared_ptr<typename ClientBase<socket_type>::Response> ClientBase<socket_type>::request(
      std::string_view method, std::string_view path, std::istream &content, const CaseInsensitiveMultimap &header) {
    return sync_request(method, path, content, header);
  }

  template <class socket_type>
  void ClientBase<socket_type>::request(
      std::string_view method, std::string_view path, string_view content, const CaseInsensitiveMultimap &header,
      std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback) {
    auto session = std::make_shared<Session>(config.max_response_streambuf_size, get_connection(), create_request_header(method, path, header), method);
    session->callback = make_session_callback(session, std::move(request_callback));

    std::ostream write_stream(session->request_streambuf.get());
    detail::write_content_length_if_needed(write_stream, header, content.size());
    write_stream << "\r\n";
    if(!content.empty())
      write_stream.write(content.data(), static_cast<std::streamsize>(content.size()));

    connect(session);
  }

  template <class socket_type>
  void ClientBase<socket_type>::request(
      std::string_view method, std::string_view path, string_view content,
      std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback) {
    request(method, path, content, CaseInsensitiveMultimap(), std::move(request_callback));
  }

  template <class socket_type>
  void ClientBase<socket_type>::request(
      std::string_view method, std::string_view path,
      std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback) {
    request(method, path, {}, CaseInsensitiveMultimap(), std::move(request_callback));
  }

  template <class socket_type>
  void ClientBase<socket_type>::request(std::string_view method, std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback) {
    request(method, "/", {}, CaseInsensitiveMultimap(), std::move(request_callback));
  }

  template <class socket_type>
  void ClientBase<socket_type>::request(
      std::string_view method, std::string_view path, std::istream &content, const CaseInsensitiveMultimap &header,
      std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback) {
    auto session = std::make_shared<Session>(config.max_response_streambuf_size, get_connection(), create_request_header(method, path, header), method);
    session->callback = make_session_callback(session, std::move(request_callback));

    content.seekg(0, std::ios::end);
    auto content_length = content.tellg();
    content.seekg(0, std::ios::beg);
    std::ostream write_stream(session->request_streambuf.get());
    detail::write_content_length_if_needed(write_stream, header, content_length);
    write_stream << "\r\n";
    if(content_length > 0)
      write_stream << content.rdbuf();

    connect(session);
  }

  template <class socket_type>
  void ClientBase<socket_type>::request(
      std::string_view method, std::string_view path, std::istream &content,
      std::function<void(std::shared_ptr<Response>, const error_code &)> &&request_callback) {
    request(method, path, content, CaseInsensitiveMultimap(), std::move(request_callback));
  }

  template <class socket_type>
  void ClientBase<socket_type>::stop() noexcept {
    std::scoped_lock lock(connections_mutex);
    for(auto it = connections.begin(); it != connections.end();) {
      (*it)->close();
      it = connections.erase(it);
    }
  }

  template <class socket_type>
  ClientBase<socket_type>::~ClientBase() noexcept {
    handler_runner->stop();
    stop();
    if(internal_io_service)
      io_service->stop();
  }

  template <class socket_type>
  std::function<void(const error_code &)> ClientBase<socket_type>::make_session_callback(
      const std::shared_ptr<Session> &session,
      std::function<void(std::shared_ptr<Response>, const error_code &)> &&callback) {
    std::weak_ptr<Session> session_weak(session); // To avoid keeping session alive longer than needed
    auto request_callback = std::make_shared<std::function<void(std::shared_ptr<Response>, const error_code &)>>(std::move(callback));
    return [this, session_weak, request_callback](const error_code &ec) {
      if(auto session = session_weak.lock()) {
        if(session->response->content.end)
          session->connection->cancel_timeout();
        {
          std::scoped_lock lock(this->connections_mutex);
          if(session->response->content.end)
            session->connection->in_use = false;

          // Remove unused connections, but keep one open for HTTP persistent connection:
          std::size_t unused_connections = 0;
          for(auto it = this->connections.begin(); it != this->connections.end();) {
            if(ec && session->connection == *it)
              it = this->connections.erase(it);
            else if((*it)->in_use)
              ++it;
            else {
              ++unused_connections;
              if(unused_connections > 1)
                it = this->connections.erase(it);
              else
                ++it;
            }
          }
        }

        if(*request_callback)
          (*request_callback)(session->response, ec);
      }
    };
  }

  template <class socket_type>
  ClientBase<socket_type>::ClientBase(std::string_view host_port, unsigned short default_port) noexcept
      : default_port(default_port), handler_runner(new ScopeRunner()) {
    auto parsed_host_port = parse_host_port(host_port, default_port);
    host = std::move(parsed_host_port.first);
    port = parsed_host_port.second;
  }

  template <class socket_type>
  template <typename ContentType>
  std::shared_ptr<typename ClientBase<socket_type>::Response> ClientBase<socket_type>::sync_request(
      std::string_view method, std::string_view path, ContentType &content, const CaseInsensitiveMultimap &header) {
    {
      std::scoped_lock lock(synchronous_request_mutex);
      if(!synchronous_request_called) {
        if(io_service) // Throw if io_service already set
          throw make_error_code::make_error_code(errc::operation_not_permitted);
        io_service = std::make_shared<io_context>();
        internal_io_service = true;
        auto io_service_ = io_service;
        std::thread thread([io_service_] {
          auto work = make_work_guard(*io_service_);
          io_service_->run();
        });
        thread.detach();
        synchronous_request_called = true;
      }
    }

    std::shared_ptr<Response> response;
    std::promise<std::shared_ptr<Response>> response_promise;
    auto stop_future_handlers = std::make_shared<bool>(false);
    request(method, path, content, header, [&response, &response_promise, stop_future_handlers](std::shared_ptr<Response> response_, error_code ec) {
      if(*stop_future_handlers)
        return;

      if(!response)
        response = response_;
      else if(!ec) {
        if(response_->streambuf.size() > response->streambuf.max_size() - response->streambuf.size()) {
          ec = make_error_code::make_error_code(errc::message_size);
          response->close();
        }
        else {
          // Move partial response_ content to response:
          detail::move_all_bytes(response_->streambuf, response->streambuf);
        }
      }

      if(ec) {
        response_promise.set_exception(std::make_exception_ptr(system_error(ec)));
        *stop_future_handlers = true;
      }
      else if(response_->content.end)
        response_promise.set_value(response);
    });

    return response_promise.get_future().get();
  }

  template <class socket_type>
  std::shared_ptr<typename ClientBase<socket_type>::Connection> ClientBase<socket_type>::get_connection() noexcept {
    std::shared_ptr<Connection> connection;
    std::scoped_lock lock(connections_mutex);

    if(!io_service) {
      io_service = std::make_shared<io_context>();
      internal_io_service = true;
    }

    for(auto it = connections.begin(); it != connections.end(); ++it) {
      if(!(*it)->in_use) {
        connection = *it;
        break;
      }
    }
    if(!connection) {
      connection = create_connection();
      connections.emplace(connection);
    }
    connection->attempt_reconnect = true;
    connection->in_use = true;

    if(!host_port) {
      if(config.proxy_server.empty())
        host_port.emplace(host, std::to_string(port));
      else {
        auto proxy_host_port = parse_host_port(config.proxy_server, 8080);
        host_port.emplace(std::move(proxy_host_port.first), std::to_string(proxy_host_port.second));
      }
    }

    return connection;
  }

  template <class socket_type>
  std::pair<std::string, unsigned short> ClientBase<socket_type>::parse_host_port(std::string_view host_port, unsigned short default_port) const noexcept {
    std::string host, port;
    host.reserve(host_port.size());
    bool parse_port = false;
    int square_count = 0; // To parse IPv6 addresses
    for(auto chr : host_port) {
      if(chr == '[')
        ++square_count;
      else if(chr == ']')
        --square_count;
      else if(square_count == 0 && chr == ':')
        parse_port = true;
      else if(!parse_port)
        host += chr;
      else
        port += chr;
    }

    if(port.empty())
      return {std::move(host), default_port};
    else {
      try {
        return {std::move(host), static_cast<unsigned short>(std::stoul(port))};
      }
      catch(...) {
        return {std::move(host), default_port};
      }
    }
  }

  template <class socket_type>
  std::unique_ptr<asio::streambuf> ClientBase<socket_type>::create_request_header(std::string_view method, std::string_view path, const CaseInsensitiveMultimap &header) const {
    std::unique_ptr<asio::streambuf> streambuf(new asio::streambuf());
    std::ostream write_stream(streambuf.get());
    const bool ipv6_host = host.find(':') != std::string::npos;
    const auto write_host = [&] {
      if(ipv6_host)
        write_stream << '[' << host << ']';
      else
        write_stream << host;
    };

    write_stream << method << ' ';
    if(!config.proxy_server.empty() && std::is_same<socket_type, asio::ip::tcp::socket>::value) {
      write_stream << "http://";
      write_host();
      write_stream << ':' << std::to_string(port);
    }
    write_stream << (path.empty() ? "/" : path) << " HTTP/1.1\r\nHost: ";
    write_host();
    if(port != default_port)
      write_stream << ':' << std::to_string(port);
    write_stream << "\r\n";
    for(auto &h : header)
      write_stream << h.first << ": " << h.second << "\r\n";
    return streambuf;
  }

  template <class socket_type>
  void ClientBase<socket_type>::write(const std::shared_ptr<Session> &session) {
    session->connection->set_timeout(config.timeout);
    asio::async_write(*session->connection->socket, session->request_streambuf->data(), [this, session](const error_code &ec, std::size_t /*bytes_transferred*/) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;
      if(!ec)
        this->read(session);
      else {
        if(session->connection->attempt_reconnect && ec != error::operation_aborted)
          reconnect(session, ec);
        else
          session->callback(ec);
      }
    });
  }

  template <class socket_type>
  bool ClientBase<socket_type>::response_closes_connection(const std::shared_ptr<Session> &session) const {
    return session->response->http_version < "1.1" || detail::has_connection_option(session->response->header, "close");
  }

  template <class socket_type>
  void ClientBase<socket_type>::fail_response(const std::shared_ptr<Session> &session, const error_code &ec) {
    session->response->streambuf.consume(session->response->streambuf.size());
    session->response->content.end = true;
    {
      std::scoped_lock lock(connections_mutex);
      connections.erase(session->connection);
    }
    session->connection->close();
    session->callback(ec);
  }

  template <class socket_type>
  void ClientBase<socket_type>::read(const std::shared_ptr<Session> &session) {
    asio::async_read_until(*session->connection->socket, session->response->streambuf, HeaderEndMatch(), [this, session](const error_code &ec, std::size_t bytes_transferred) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;

      if(!ec) {
        session->connection->attempt_reconnect = true;
        std::size_t num_additional_bytes = session->response->streambuf.size() - bytes_transferred;

        if(!ResponseMessage::parse(session->response->content, session->response->http_version, session->response->status_code, session->response->header)) {
          fail_response(session, make_error_code::make_error_code(errc::protocol_error));
          return;
        }

        const auto status = static_cast<unsigned>(litehttp::status_code(session->response->status_code));
        if(status >= 100 && status < 200 && status != 101) {
          // Keep read-ahead bytes: they may already contain the next response.
          // EOF after an interim response must fail rather than replay the request.
          session->connection->attempt_reconnect = false;
          session->response->content.clear();
          this->read(session);
          return;
        }

        if(session->method == "HEAD" || status == 204 || status == 304 || status == 101) {
          // These responses end at the empty line, regardless of framing headers.
          // There is no upgrade handoff API, so 101 retires the HTTP connection.
          bool retire = status == 101 || response_closes_connection(session) || session->response->streambuf.size() != 0;
          // Unexpected bytes after a bodyless response must not become its body
          // or contaminate a subsequent HTTP exchange.
          session->response->streambuf.consume(session->response->streambuf.size());
          if(retire) {
            std::scoped_lock lock(this->connections_mutex);
            this->connections.erase(session->connection);
            session->connection->close();
          }
          session->callback(ec);
          return;
        }

        const auto transfer_encoding = HttpHeader::parse_transfer_encoding(session->response->header);
        auto header_it = session->response->header.find("Content-Length");
        if(header_it != session->response->header.end()) {
          std::size_t content_length = 0;
          if(transfer_encoding != HttpHeader::TransferEncoding::None ||
             !HttpHeader::parse_content_length(session->response->header, content_length)) {
            fail_response(session, make_error_code::make_error_code(errc::protocol_error));
            return;
          }
          auto lengths = session->response->header.equal_range("Content-Length");
          lengths.first->second = std::to_string(content_length);
          ++lengths.first;
          session->response->header.erase(lengths.first, lengths.second);
          if(content_length > num_additional_bytes)
            this->read_content(session, content_length - num_additional_bytes);
          else
            session->callback(ec);
        }
        else if(transfer_encoding == HttpHeader::TransferEncoding::Chunked) {
          auto &source = session->response->streambuf;
          auto chunk_size_streambuf = std::make_shared<asio::streambuf>(
              std::max(source.size(), std::min(source.max_size(), detail::max_chunk_line_size)));

          // Move leftover bytes
          detail::move_all_bytes(source, *chunk_size_streambuf);

          this->read_chunked_transfer_encoded(session, chunk_size_streambuf);
        }
        else if(transfer_encoding != HttpHeader::TransferEncoding::None) {
          fail_response(session, make_error_code::make_error_code(errc::protocol_error));
          return;
        }
        else if(session->response->http_version < "1.1" || ((header_it = session->response->header.find("Connection")) != session->response->header.end() && header_it->second == "close"))
          read_content(session);
        else if(((header_it = session->response->header.find("Content-Type")) != session->response->header.end() && header_it->second == "text/event-stream")) {
          auto events_streambuf = std::make_shared<asio::streambuf>(this->config.max_response_streambuf_size);

          // Move leftover bytes
          detail::move_all_bytes(session->response->streambuf, *events_streambuf);

          session->callback(ec); // Connection to a Server-Sent Events resource is opened

          this->read_server_sent_event(session, events_streambuf);
        }
        else
          session->callback(ec);
      }
      else {
        if(session->connection->attempt_reconnect && ec != error::operation_aborted)
          reconnect(session, ec);
        else
          session->callback(ec);
      }
    });
  }

  template <class socket_type>
  void ClientBase<socket_type>::reconnect(const std::shared_ptr<Session> &session, const error_code &ec) {
    std::unique_lock lock(connections_mutex);
    auto it = connections.find(session->connection);
    if(it != connections.end()) {
      connections.erase(it);
      session->connection = create_connection();
      session->connection->attempt_reconnect = false;
      session->connection->in_use = true;
      session->response = std::shared_ptr<Response>(new Response(this->config.max_response_streambuf_size, session->connection));
      connections.emplace(session->connection);
      lock.unlock();
      this->connect(session);
    }
    else {
      lock.unlock();
      session->callback(ec);
    }
  }

  template <class socket_type>
  void ClientBase<socket_type>::read_content(const std::shared_ptr<Session> &session, std::size_t remaining_length) {
    asio::async_read(*session->connection->socket, session->response->streambuf, asio::transfer_exactly(remaining_length), [this, session, remaining_length](const error_code &ec, std::size_t bytes_transferred) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;

      if(!ec) {
        if(session->response->streambuf.size() == session->response->streambuf.max_size() && remaining_length > bytes_transferred) {
          session->response->content.end = false;
          session->callback(ec);
          session->response = std::shared_ptr<Response>(new Response(*session->response));
          this->read_content(session, remaining_length - bytes_transferred);
        }
        else
          session->callback(ec);
      }
      else
        session->callback(ec);
    });
  }

  template <class socket_type>
  error_code ClientBase<socket_type>::clean_error_code(const error_code &ec) {
    return ec == error::eof ? error_code() : ec;
  }

  template <class socket_type>
  void ClientBase<socket_type>::read_content(const std::shared_ptr<Session> &session) {
    asio::async_read(*session->connection->socket, session->response->streambuf, [this, session](const error_code &ec_, std::size_t /*bytes_transferred*/) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;

      auto ec = clean_error_code(ec_);

      if(!ec) {
        {
          std::scoped_lock lock2(this->connections_mutex);
          this->connections.erase(session->connection);
        }
        if(session->response->streambuf.size() == session->response->streambuf.max_size()) {
          session->response->content.end = false;
          session->callback(ec);
          session->response = std::shared_ptr<Response>(new Response(*session->response));
          this->read_content(session);
        }
        else
          session->callback(ec);
      }
      else
        session->callback(ec);
    });
  }

  template <class socket_type>
  void ClientBase<socket_type>::read_chunked_trailers(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &trailers, std::size_t consumed) {
    asio::async_read_until(*session->connection->socket, *trailers, "\r\n", [this, session, trailers, consumed](const error_code &ec, std::size_t bytes_transferred) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;
      if(ec) {
        fail_response(session, ec == error::not_found ? make_error_code::make_error_code(errc::message_size) : ec);
        return;
      }
      if(bytes_transferred > trailers->max_size() - consumed) {
        fail_response(session, make_error_code::make_error_code(errc::message_size));
        return;
      }
      std::istream stream(trailers.get());
      std::string line;
      std::getline(stream, line);
      if(line.empty() || line.back() != '\r' || line.size() + 1 != bytes_transferred) {
        fail_response(session, make_error_code::make_error_code(errc::protocol_error));
        return;
      }
      line.pop_back();
      if(line.empty()) {
        // The client does not pipeline requests. Unsolicited bytes after the
        // trailer terminator cannot belong to a subsequent valid response.
        if(trailers->size() != 0 || response_closes_connection(session)) {
          std::scoped_lock lock(connections_mutex);
          connections.erase(session->connection);
          session->connection->close();
        }
        session->callback(error_code());
      }
      else if(!HttpHeader::valid_trailer_field(line))
        fail_response(session, make_error_code::make_error_code(errc::protocol_error));
      else
        read_chunked_trailers(session, trailers, consumed + bytes_transferred);
    });
  }

  template <class socket_type>
  void ClientBase<socket_type>::read_chunked_transfer_encoded(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &chunk_size_streambuf) {
    asio::async_read_until(*session->connection->socket, *chunk_size_streambuf, '\n', [this, session, chunk_size_streambuf](const error_code &ec, std::size_t bytes_transferred) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;

      if(ec || bytes_transferred > detail::max_chunk_line_size) {
        fail_response(session, !ec || ec == error::not_found ? make_error_code::make_error_code(errc::message_size) : ec);
        return;
      }

      std::istream stream(chunk_size_streambuf.get());
      std::string line;
      std::getline(stream, line);
      const auto parsed_size = HttpHeader::parse_chunk_size(line);
      if(!parsed_size) {
        fail_response(session, make_error_code::make_error_code(errc::protocol_error));
        return;
      }

      const auto chunk_size = *parsed_size;
      auto &source = *chunk_size_streambuf;
      if(chunk_size == 0) {
        auto trailers = std::make_shared<asio::streambuf>(session->response->streambuf.max_size());
        detail::move_all_bytes(source, *trailers);
        read_chunked_trailers(session, trailers);
        return;
      }

      const auto &body = session->response->streambuf;
      if(chunk_size > body.max_size()) {
        fail_response(session, make_error_code::make_error_code(errc::message_size));
        return;
      }
      if(chunk_size > body.max_size() - body.size()) {
        session->response->content.end = false;
        session->callback(ec);
        session->response = std::shared_ptr<Response>(new Response(*session->response));
      }

      auto read_terminator = [this, session, chunk_size_streambuf] {
        detail::read_chunk_terminator(*session->connection->socket, chunk_size_streambuf, [this, session, chunk_size_streambuf](const error_code &ec) {
          auto lock = session->connection->handler_runner->continue_lock();
          if(!lock)
            return;
          if(!ec)
            read_chunked_transfer_encoded(session, chunk_size_streambuf);
          else
            fail_response(session, ec);
        });
      };

      auto &target = session->response->streambuf;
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
                           else
                             fail_response(session, ec);
                         });
    });
  }

  template <class socket_type>
  void ClientBase<socket_type>::read_server_sent_event(const std::shared_ptr<Session> &session, const std::shared_ptr<asio::streambuf> &events_streambuf) {
    asio::async_read_until(*session->connection->socket, *events_streambuf, HeaderEndMatch(), [this, session, events_streambuf](const error_code &ec, std::size_t /*bytes_transferred*/) {
      auto lock = session->connection->handler_runner->continue_lock();
      if(!lock)
        return;

      if(!ec) {
        session->response->content.end = false;
        std::istream istream(events_streambuf.get());
        std::ostream ostream(&session->response->streambuf);
        std::string line;
        while(std::getline(istream, line) && !line.empty() && !(line.back() == '\r' && line.size() == 1)) {
          ostream.write(line.data(), static_cast<std::streamsize>(line.size() - (line.back() == '\r' ? 1 : 0)));
          ostream.put('\n');
        }

        session->callback(ec);
        session->response = std::shared_ptr<Response>(new Response(*session->response));
        read_server_sent_event(session, events_streambuf);
      }
      else
        session->callback(ec);
    });
  }
} // namespace litehttp

#endif /* LITEHTTPCPP_DETAIL_CLIENT_BASE_IPP */
