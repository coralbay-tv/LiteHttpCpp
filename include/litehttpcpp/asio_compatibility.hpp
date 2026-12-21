#ifndef LITEHTTPCPP_ASIO_COMPATIBILITY_HPP
#define LITEHTTPCPP_ASIO_COMPATIBILITY_HPP

#include <chrono>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#ifdef ASIO_STANDALONE
#include <asio.hpp>
#include <asio/steady_timer.hpp>
namespace litehttp {
  namespace error = asio::error;
  using error_code = std::error_code;
  using errc = std::errc;
  using system_error = std::system_error;
  namespace make_error_code = std;
} // namespace litehttp
#else
#include <boost/asio.hpp>
#include <boost/asio/steady_timer.hpp>
namespace litehttp {
  namespace asio = boost::asio;
  namespace error = asio::error;
  using error_code = boost::system::error_code;
  namespace errc = boost::system::errc;
  using system_error = boost::system::system_error;
  namespace make_error_code = boost::system::errc;
} // namespace litehttp
#endif

namespace litehttp {
#if (defined(ASIO_STANDALONE) && ASIO_VERSION >= 103300) || BOOST_ASIO_VERSION >= 103300
  using const_buffer = asio::const_buffer;
#else
  using const_buffer = asio::const_buffers_1;
#endif

#if (defined(ASIO_STANDALONE) && ASIO_VERSION >= 101300) || BOOST_ASIO_VERSION >= 101300
  using io_context = asio::io_context;
  using resolver_results = asio::ip::tcp::resolver::results_type;
  using async_connect_endpoint = asio::ip::tcp::endpoint;

#if (defined(ASIO_STANDALONE) && ASIO_VERSION >= 101800) || BOOST_ASIO_VERSION >= 101800
  using strand = asio::strand<asio::any_io_executor>;
#else
  using strand = asio::strand<asio::executor>;
#endif

  template <typename handler_type>
  void post(io_context &context, handler_type &&handler) {
    asio::post(context, std::forward<handler_type>(handler));
  }
  inline void restart(io_context &context) noexcept {
    context.restart();
  }
  // Asio's address parsers ultimately consume a null-terminated string.
  inline asio::ip::address make_address(std::string_view str) {
    return asio::ip::make_address(std::string(str));
  }
  template <typename socket_type, typename duration_type>
  std::unique_ptr<asio::steady_timer> make_steady_timer(socket_type &socket, std::chrono::duration<duration_type> duration) {
    return std::unique_ptr<asio::steady_timer>(new asio::steady_timer(socket.get_executor(), duration));
  }
  template <typename handler_type>
  void async_resolve(asio::ip::tcp::resolver &resolver, const std::pair<std::string, std::string> &host_port, handler_type &&handler) {
    resolver.async_resolve(host_port.first, host_port.second, std::forward<handler_type>(handler));
  }
  inline asio::executor_work_guard<io_context::executor_type> make_work_guard(io_context &context) {
    return asio::make_work_guard(context);
  }
  template <typename socket_type>
  asio::basic_socket<asio::ip::tcp>::executor_type get_executor(socket_type &socket) {
    return socket.get_executor();
  }
  template <typename execution_context, typename handler_type>
  asio::executor_binder<typename asio::decay<handler_type>::type, typename execution_context::executor_type> bind_executor(strand &strand, handler_type &&handler) {
    return asio::bind_executor(strand, std::forward<handler_type>(handler));
  }
#else
  using io_context = asio::io_service;
  using resolver_results = asio::ip::tcp::resolver::iterator;
  using async_connect_endpoint = asio::ip::tcp::resolver::iterator;
  using strand = asio::io_service::strand;

  template <typename handler_type>
  void post(io_context &context, handler_type &&handler) {
    context.post(std::forward<handler_type>(handler));
  }
  template <typename handler_type>
  void post(strand &strand, handler_type &&handler) {
    strand.post(std::forward<handler_type>(handler));
  }
  inline void restart(io_context &context) noexcept {
    context.reset();
  }
  inline asio::ip::address make_address(std::string_view str) {
    return asio::ip::address::from_string(std::string(str));
  }
  template <typename socket_type, typename duration_type>
  std::unique_ptr<asio::steady_timer> make_steady_timer(socket_type &socket, std::chrono::duration<duration_type> duration) {
    return std::unique_ptr<asio::steady_timer>(new asio::steady_timer(socket.get_io_service(), duration));
  }
  template <typename handler_type>
  void async_resolve(asio::ip::tcp::resolver &resolver, const std::pair<std::string, std::string> &host_port, handler_type &&handler) {
    resolver.async_resolve(asio::ip::tcp::resolver::query(host_port.first, host_port.second), std::forward<handler_type>(handler));
  }
  inline io_context::work make_work_guard(io_context &context) {
    return io_context::work(context);
  }
  template <typename socket_type>
  io_context &get_executor(socket_type &socket) {
    return socket.get_io_service();
  }
  template <typename handler_type>
  asio::detail::wrapped_handler<strand, handler_type, asio::detail::is_continuation_if_running> bind_executor(strand &strand, handler_type &&handler) {
    return strand.wrap(std::forward<handler_type>(handler));
  }
#endif

  namespace detail {
    class ConnectionTimeout {
      std::mutex mutex;
      std::optional<asio::steady_timer> timer;
      std::size_t generation = 0;
      bool terminal = false;

      void cancel_locked() noexcept {
        ++generation;
        if(timer) {
          try {
            timer->cancel();
          }
          catch(...) {
          }
        }
      }

      template <typename Socket>
      static void close_socket(Socket &socket) noexcept {
        error_code ec;
        socket.shutdown(asio::ip::tcp::socket::shutdown_both, ec);
        socket.cancel(ec);
      }

    public:
      template <typename Connection>
      bool set(Connection &connection, long seconds,
               void (*on_terminal_expiry)(Connection &) noexcept = nullptr) noexcept {
        std::scoped_lock lock(mutex);
        if(terminal)
          return false;
        ++generation;
        if(seconds == 0) {
          timer.reset();
          return true;
        }
        if(!timer)
          timer.emplace(get_executor(connection.socket->lowest_layer()));
        const auto delay = std::chrono::seconds(seconds);
#if (defined(ASIO_STANDALONE) && ASIO_VERSION >= 101300) || BOOST_ASIO_VERSION >= 101300
        timer->expires_after(delay);
#else
        timer->expires_from_now(delay);
#endif
        timer->async_wait([this, weak = connection.weak_from_this(), generation = generation, on_terminal_expiry](const error_code &ec) {
          if(ec)
            return;
          if(auto connection = weak.lock()) {
            {
              std::scoped_lock lock(mutex);
              // A successful completion may already have been queued when the timer was changed.
              if(this->generation != generation)
                return;
              terminal = on_terminal_expiry != nullptr;
              close_socket(connection->socket->lowest_layer());
            }
            if(on_terminal_expiry)
              on_terminal_expiry(*connection);
          }
        });
        return true;
      }

      bool is_terminal() noexcept {
        std::scoped_lock lock(mutex);
        return terminal;
      }

      void cancel() noexcept {
        std::scoped_lock lock(mutex);
        cancel_locked();
      }

      template <typename Socket>
      void close(Socket &socket) noexcept {
        std::scoped_lock lock(mutex);
        cancel_locked();
        close_socket(socket);
      }
    };

    // The caller supplies a count no greater than the bytes available in source.
    inline void move_bytes(asio::streambuf &source, asio::streambuf &target, std::size_t count) {
      if(count == 0)
        return;
      target.commit(asio::buffer_copy(target.prepare(count), source.data(), count));
      source.consume(count);
    }

    inline void move_all_bytes(asio::streambuf &source, asio::streambuf &target) {
      move_bytes(source, target, source.size());
    }

    // Limit chunk metadata independently of the body buffer, which may be unbounded.
    inline constexpr std::size_t max_chunk_line_size = 8192;

    inline error_code consume_chunk_terminator(asio::streambuf &buffer) {
      char ending[2];
      if(asio::buffer_copy(asio::buffer(ending), buffer.data()) != sizeof(ending) ||
         ending[0] != '\r' || ending[1] != '\n')
        return make_error_code::make_error_code(errc::protocol_error);
      buffer.consume(sizeof(ending));
      return {};
    }

    // Keep any following chunk bytes buffered. If CRLF is split across reads,
    // fetch only the missing bytes and validate both together.
    template <typename Socket, typename Handler>
    void read_chunk_terminator(Socket &socket, const std::shared_ptr<asio::streambuf> &buffer, Handler handler) {
      if(buffer->size() >= 2)
        handler(consume_chunk_terminator(*buffer));
      else
        asio::async_read(socket, *buffer, asio::transfer_exactly(2 - buffer->size()),
                         [buffer, handler = std::move(handler)](const error_code &ec, std::size_t) {
                           handler(ec ? ec : consume_chunk_terminator(*buffer));
                         });
    }
  }
} // namespace litehttp

#endif /* LITEHTTPCPP_ASIO_COMPATIBILITY_HPP */
