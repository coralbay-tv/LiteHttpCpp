#ifndef LITEHTTPCPP_DETAIL_STATUS_CODE_IPP
#define LITEHTTPCPP_DETAIL_STATUS_CODE_IPP

#include <litehttpcpp/status_code.hpp>

namespace litehttp {
  LITEHTTPCPP_IMPL StatusCode status_code(const std::string_view status_code_string) noexcept {
    if(status_code_string.size() < 3)
      return StatusCode::unknown;

    int number = 0;
    for(std::size_t i = 0; i < 3; ++i) {
      const auto digit = status_code_string[i];
      if(digit < '0' || digit > '9')
        return StatusCode::unknown;
      number = number * 10 + (digit - '0');
    }
    return static_cast<StatusCode>(number);
  }

  LITEHTTPCPP_IMPL std::string_view status_code(const StatusCode status_code_enum) noexcept {
    switch(status_code_enum) {
    case StatusCode::information_continue: return "100 Continue";
    case StatusCode::information_switching_protocols: return "101 Switching Protocols";
    case StatusCode::information_processing: return "102 Processing";
    case StatusCode::success_ok: return "200 OK";
    case StatusCode::success_created: return "201 Created";
    case StatusCode::success_accepted: return "202 Accepted";
    case StatusCode::success_non_authoritative_information: return "203 Non-Authoritative Information";
    case StatusCode::success_no_content: return "204 No Content";
    case StatusCode::success_reset_content: return "205 Reset Content";
    case StatusCode::success_partial_content: return "206 Partial Content";
    case StatusCode::success_multi_status: return "207 Multi-Status";
    case StatusCode::success_already_reported: return "208 Already Reported";
    case StatusCode::success_im_used: return "226 IM Used";
    case StatusCode::redirection_multiple_choices: return "300 Multiple Choices";
    case StatusCode::redirection_moved_permanently: return "301 Moved Permanently";
    case StatusCode::redirection_found: return "302 Found";
    case StatusCode::redirection_see_other: return "303 See Other";
    case StatusCode::redirection_not_modified: return "304 Not Modified";
    case StatusCode::redirection_use_proxy: return "305 Use Proxy";
    case StatusCode::redirection_switch_proxy: return "306 Switch Proxy";
    case StatusCode::redirection_temporary_redirect: return "307 Temporary Redirect";
    case StatusCode::redirection_permanent_redirect: return "308 Permanent Redirect";
    case StatusCode::client_error_bad_request: return "400 Bad Request";
    case StatusCode::client_error_unauthorized: return "401 Unauthorized";
    case StatusCode::client_error_payment_required: return "402 Payment Required";
    case StatusCode::client_error_forbidden: return "403 Forbidden";
    case StatusCode::client_error_not_found: return "404 Not Found";
    case StatusCode::client_error_method_not_allowed: return "405 Method Not Allowed";
    case StatusCode::client_error_not_acceptable: return "406 Not Acceptable";
    case StatusCode::client_error_proxy_authentication_required: return "407 Proxy Authentication Required";
    case StatusCode::client_error_request_timeout: return "408 Request Timeout";
    case StatusCode::client_error_conflict: return "409 Conflict";
    case StatusCode::client_error_gone: return "410 Gone";
    case StatusCode::client_error_length_required: return "411 Length Required";
    case StatusCode::client_error_precondition_failed: return "412 Precondition Failed";
    case StatusCode::client_error_payload_too_large: return "413 Payload Too Large";
    case StatusCode::client_error_uri_too_long: return "414 URI Too Long";
    case StatusCode::client_error_unsupported_media_type: return "415 Unsupported Media Type";
    case StatusCode::client_error_range_not_satisfiable: return "416 Range Not Satisfiable";
    case StatusCode::client_error_expectation_failed: return "417 Expectation Failed";
    case StatusCode::client_error_im_a_teapot: return "418 I'm a teapot";
    case StatusCode::client_error_misdirection_required: return "421 Misdirected Request";
    case StatusCode::client_error_unprocessable_entity: return "422 Unprocessable Entity";
    case StatusCode::client_error_locked: return "423 Locked";
    case StatusCode::client_error_failed_dependency: return "424 Failed Dependency";
    case StatusCode::client_error_upgrade_required: return "426 Upgrade Required";
    case StatusCode::client_error_precondition_required: return "428 Precondition Required";
    case StatusCode::client_error_too_many_requests: return "429 Too Many Requests";
    case StatusCode::client_error_request_header_fields_too_large: return "431 Request Header Fields Too Large";
    case StatusCode::client_error_unavailable_for_legal_reasons: return "451 Unavailable For Legal Reasons";
    case StatusCode::server_error_internal_server_error: return "500 Internal Server Error";
    case StatusCode::server_error_not_implemented: return "501 Not Implemented";
    case StatusCode::server_error_bad_gateway: return "502 Bad Gateway";
    case StatusCode::server_error_service_unavailable: return "503 Service Unavailable";
    case StatusCode::server_error_gateway_timeout: return "504 Gateway Timeout";
    case StatusCode::server_error_http_version_not_supported: return "505 HTTP Version Not Supported";
    case StatusCode::server_error_variant_also_negotiates: return "506 Variant Also Negotiates";
    case StatusCode::server_error_insufficient_storage: return "507 Insufficient Storage";
    case StatusCode::server_error_loop_detected: return "508 Loop Detected";
    case StatusCode::server_error_not_extended: return "510 Not Extended";
    case StatusCode::server_error_network_authentication_required: return "511 Network Authentication Required";
    default: return {};
    }
  }
} // namespace litehttp

#endif
