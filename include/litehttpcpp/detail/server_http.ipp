#ifndef LITEHTTPCPP_DETAIL_SERVER_HTTP_IPP
#define LITEHTTPCPP_DETAIL_SERVER_HTTP_IPP

#include <litehttpcpp/server_http.hpp>

namespace litehttp {
  LITEHTTPCPP_IMPL Server<HTTP>::Server() noexcept : ServerBase<HTTP>::ServerBase(80) {}

  LITEHTTPCPP_IMPL void Server<HTTP>::accept() {
    auto connection = create_connection(*io_service);

    acceptor->async_accept(*connection->socket, [this, connection](const error_code &ec) {
      auto lock = connection->handler_runner->continue_lock();
      if(!lock)
        return;

      const bool at_capacity = !ec && !admit_connection(connection.get());
      if(at_capacity)
        connection->close();

      // Start accepting a new connection (unless io_service has been stopped).
      // Back off briefly on real errors (EMFILE, ENFILE, ENOBUFS, ...) to avoid a busy loop.
      if(ec != error::operation_aborted) {
        if(!ec || ec == error::connection_aborted)
          this->accept();
        else
          this->accept_after_delay();
      }

      if(at_capacity)
        return;

      auto session = make_session(connection);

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
} // namespace litehttp

#endif // LITEHTTPCPP_DETAIL_SERVER_HTTP_IPP
