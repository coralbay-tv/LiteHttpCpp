if(NOT MSVC AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options(-Wno-thread-safety)
endif()

if(BUILD_TESTING)
    option(LITEHTTPCPP_SKIP_ALLOCATION_CHECKS "Run allocation probes without counting allocations" OFF)

    include(GoogleTest)
    find_package(GTest CONFIG QUIET)
    if(NOT GTest_FOUND)
        include(FetchContent)
        if(POLICY CMP0135)
            cmake_policy(SET CMP0135 NEW)
        endif()
        FetchContent_Declare(googletest
            URL https://github.com/google/googletest/archive/refs/tags/v1.15.2.tar.gz
            URL_HASH SHA256=7b42b4d6ed48810c5362c265a17faebe90dc2373c885e5216439d37927f02926)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
        set(BUILD_GMOCK OFF)
        FetchContent_MakeAvailable(googletest)
    endif()

    function(litehttpcpp_add_gtest target)
        cmake_parse_arguments(ARG "" "TIMEOUT" "SOURCES;COMPILE_OPTIONS;COMPILE_DEFINITIONS;LINK_LIBRARIES" ${ARGN})
        add_executable(${target} ${ARG_SOURCES})
        target_link_libraries(${target} PRIVATE LiteHttpCpp::LiteHttpCpp GTest::gtest_main ${ARG_LINK_LIBRARIES})
        target_compile_options(${target} PRIVATE ${ARG_COMPILE_OPTIONS})
        target_compile_definitions(${target} PRIVATE ${ARG_COMPILE_DEFINITIONS})
        if(LITEHTTPCPP_SKIP_ALLOCATION_CHECKS)
            target_compile_definitions(${target} PRIVATE LITEHTTPCPP_SKIP_ALLOCATION_CHECKS)
        endif()
        if(ARG_TIMEOUT)
            set(test_properties PROPERTIES TIMEOUT ${ARG_TIMEOUT})
        endif()
        gtest_discover_tests(${target} DISCOVERY_TIMEOUT 30 ${test_properties})
    endfunction()

    litehttpcpp_add_gtest(litehttpcpp_status_code_test SOURCES status_code_test.cpp)
    litehttpcpp_add_gtest(litehttpcpp_router_test SOURCES router_test.cpp)
    litehttpcpp_add_gtest(litehttpcpp_library_mode_test SOURCES library_mode_test.cpp library_mode_peer.cpp)
    if(USE_OPENSSL AND OPENSSL_FOUND)
        litehttpcpp_add_gtest(litehttpcpp_crypto_test SOURCES crypto_test.cpp)
    endif()
    if(NOT MSVC)
        # ScopeRunner's count is private and checked by this white-box suite.
        litehttpcpp_add_gtest(litehttpcpp_scope_runner_test
            SOURCES scope_runner_test.cpp COMPILE_OPTIONS -fno-access-control TIMEOUT 10)
        litehttpcpp_add_gtest(litehttpcpp_parse_test
            SOURCES parse_test.cpp COMPILE_OPTIONS -fno-access-control)
        litehttpcpp_add_gtest(litehttpcpp_header_allocation_test
            SOURCES header_allocation_test.cpp COMPILE_OPTIONS -fno-access-control)
        litehttpcpp_add_gtest(litehttpcpp_host_port_cache_test SOURCES host_port_cache_test.cpp)
        litehttpcpp_add_gtest(litehttpcpp_io_test SOURCES io_test.cpp COMPILE_OPTIONS -fno-access-control TIMEOUT 60)
    endif()

    litehttpcpp_add_gtest(litehttpcpp_server_response_test SOURCES server_response_test.cpp TIMEOUT 30)
    litehttpcpp_add_gtest(litehttpcpp_server_routing_test SOURCES server_routing_test.cpp TIMEOUT 30)
    litehttpcpp_add_gtest(litehttpcpp_client_response_test SOURCES client_response_test.cpp TIMEOUT 60)
    litehttpcpp_add_gtest(litehttpcpp_request_framing_test SOURCES request_framing_test.cpp TIMEOUT 60)
    litehttpcpp_add_gtest(litehttpcpp_timer_allocation_test SOURCES timer_allocation_test.cpp TIMEOUT 10)
endif()

if(BUILD_FUZZING)
    if(NOT MSVC)
        add_compile_options(-fno-access-control)
    endif()

    add_executable(litehttpcpp_fuzz_percent_decode fuzzers/percent_decode.cpp)
    target_compile_options(litehttpcpp_fuzz_percent_decode PRIVATE -fsanitize=address,fuzzer)
    target_link_libraries(litehttpcpp_fuzz_percent_decode LiteHttpCpp::LiteHttpCpp -fsanitize=address,fuzzer)

    add_executable(litehttpcpp_fuzz_query_string_parse fuzzers/query_string_parse.cpp)
    target_compile_options(litehttpcpp_fuzz_query_string_parse PRIVATE -fsanitize=address,fuzzer)
    target_link_libraries(litehttpcpp_fuzz_query_string_parse LiteHttpCpp::LiteHttpCpp -fsanitize=address,fuzzer)

    add_executable(litehttpcpp_fuzz_http_header_parse fuzzers/http_header_parse.cpp)
    target_compile_options(litehttpcpp_fuzz_http_header_parse PRIVATE -fsanitize=address,fuzzer)
    target_link_libraries(litehttpcpp_fuzz_http_header_parse LiteHttpCpp::LiteHttpCpp -fsanitize=address,fuzzer)

    add_executable(litehttpcpp_fuzz_http_header_field_value_semicolon_separated_attributes_parse fuzzers/http_header_field_value_semicolon_separated_attributes_parse.cpp)
    target_compile_options(litehttpcpp_fuzz_http_header_field_value_semicolon_separated_attributes_parse PRIVATE -fsanitize=address,fuzzer)
    target_link_libraries(litehttpcpp_fuzz_http_header_field_value_semicolon_separated_attributes_parse LiteHttpCpp::LiteHttpCpp -fsanitize=address,fuzzer)

    add_executable(litehttpcpp_fuzz_request_message_parse fuzzers/request_message_parse.cpp)
    target_compile_options(litehttpcpp_fuzz_request_message_parse PRIVATE -fsanitize=address,fuzzer)
    target_link_libraries(litehttpcpp_fuzz_request_message_parse LiteHttpCpp::LiteHttpCpp -fsanitize=address,fuzzer)

    add_executable(litehttpcpp_fuzz_response_message_parse fuzzers/response_message_parse.cpp)
    target_compile_options(litehttpcpp_fuzz_response_message_parse PRIVATE -fsanitize=address,fuzzer)
    target_link_libraries(litehttpcpp_fuzz_response_message_parse LiteHttpCpp::LiteHttpCpp -fsanitize=address,fuzzer)
endif()
