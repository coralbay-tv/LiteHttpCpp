#ifndef LITEHTTPCPP_DETAIL_CLIENT_HTTP_IPP
#define LITEHTTPCPP_DETAIL_CLIENT_HTTP_IPP

#include <litehttpcpp/client_http.hpp>

namespace litehttp {
  LITEHTTPCPP_IMPL Client<HTTP>::Client(std::string_view server_port_path) noexcept : ClientBase<HTTP>::ClientBase(server_port_path, 80) {}

  LITEHTTPCPP_IMPL std::shared_ptr<Client<HTTP>::Connection> Client<HTTP>::create_connection() noexcept {
    return std::make_shared<Connection>(handler_runner, *io_service);
  }

  LITEHTTPCPP_IMPL void Client<HTTP>::connect(const std::shared_ptr<Session> &session) {
    if(!session->connection->socket->lowest_layer().is_open()) {
      auto resolver = std::make_shared<asio::ip::tcp::resolver>(*io_service);
      session->connection->set_timeout(config.timeout_connect);
      async_resolve(*resolver, *host_port, [this, session, resolver](const error_code &ec, resolver_results results) {
        session->connection->cancel_timeout();
        auto lock = session->connection->handler_runner->continue_lock();
        if(!lock)
          return;
        if(!ec) {
          session->connection->set_timeout(config.timeout_connect);
          asio::async_connect(*session->connection->socket, results, [this, session, resolver](const error_code &ec, async_connect_endpoint /*endpoint*/) {
            session->connection->cancel_timeout();
            auto lock = session->connection->handler_runner->continue_lock();
            if(!lock)
              return;
            if(!ec) {
              asio::ip::tcp::no_delay option(true);
              error_code ec;
              session->connection->socket->set_option(option, ec);
              this->write(session);
            }
            else
              session->callback(ec);
          });
        }
        else
          session->callback(ec);
      });
    }
    else
      write(session);
  }
} // namespace litehttp

#endif // LITEHTTPCPP_DETAIL_CLIENT_HTTP_IPP
