#ifndef LITEHTTPCPP_CLIENT_HTTPS_HPP
#define LITEHTTPCPP_CLIENT_HTTPS_HPP

#include "config.hpp"
#include "client_http.hpp"
#include <memory>
#include <string_view>

#ifdef ASIO_STANDALONE
#include <asio/ssl/context.hpp>
#include <asio/ssl/stream.hpp>
#else
#include <boost/asio/ssl/context.hpp>
#include <boost/asio/ssl/stream.hpp>
#endif

namespace litehttp {
  using HTTPS = asio::ssl::stream<asio::ip::tcp::socket>;

  template <>
  class LITEHTTPCPP_API Client<HTTPS> : public ClientBase<HTTPS> {
  public:
    /**
     * Constructs a client object.
     *
     * @param server_port_path   Server resource given by host[:port][/path]
     * @param verify_certificate Set to true (default) to verify the server's certificate and hostname according to RFC 2818.
     * @param certification_file If non-empty, sends the given certification file to server. Requires private_key_file.
     * @param private_key_file   If non-empty, specifies the file containing the private key for certification_file. Requires certification_file.
     * @param verify_file        If non-empty, use this certificate authority file to perform verification.
     */
    Client(std::string_view server_port_path, bool verify_certificate = true, std::string_view certification_file = {},
           std::string_view private_key_file = {}, std::string_view verify_file = {});

  protected:
    asio::ssl::context context;

    /// Ignore for end of file and SSL_R_SHORT_READ error codes
    error_code clean_error_code(const error_code &ec) override;

    std::shared_ptr<Connection> create_connection() noexcept override;

    void connect(const std::shared_ptr<Session> &session) override;

    void handshake(const std::shared_ptr<Session> &session);
  };
} // namespace litehttp

#ifndef LITEHTTPCPP_COMPILED
#include "detail/client_https.ipp"
#endif

#endif /* LITEHTTPCPP_CLIENT_HTTPS_HPP */
