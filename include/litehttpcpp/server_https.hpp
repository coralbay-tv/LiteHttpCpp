#ifndef LITEHTTPCPP_SERVER_HTTPS_HPP
#define LITEHTTPCPP_SERVER_HTTPS_HPP

#include "config.hpp"
#include "server_http.hpp"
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
  class LITEHTTPCPP_API Server<HTTPS> : public ServerBase<HTTPS> {
    bool set_session_id_context = false;

  public:
    /**
     * Constructs a server object.
     *
     * @param certification_file Sends the given certification file to client.
     * @param private_key_file   Specifies the file containing the private key for certification_file.
     * @param verify_file        If non-empty, use this certificate authority file to perform verification of client's certificate and hostname according to RFC 2818.
     */
    Server(std::string_view certification_file, std::string_view private_key_file, std::string_view verify_file = {});

  protected:
    asio::ssl::context context;

    void after_bind() override;

    void accept() override;
  };
} // namespace litehttp

#ifndef LITEHTTPCPP_COMPILED
#include "detail/server_https.ipp"
#endif

#endif /* LITEHTTPCPP_SERVER_HTTPS_HPP */
