cmake_minimum_required(VERSION 3.20)

project(LiteHttpCpp LANGUAGES CXX)

option(USE_STANDALONE_ASIO "set ON to use standalone Asio instead of Boost.Asio" OFF)
if(CMAKE_SOURCE_DIR STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}")
    option(BUILD_TESTING "set ON to build library tests" ON)
else()
    option(BUILD_TESTING "set ON to build library tests" OFF)
endif()
option(BUILD_FUZZING "set ON to build library fuzzers" OFF)
option(USE_OPENSSL "set OFF to build without OpenSSL" ON)

set(LITEHTTPCPP_LIBRARY_TYPE "HEADER_ONLY" CACHE STRING "Library type: HEADER_ONLY, STATIC, or SHARED")
set_property(CACHE LITEHTTPCPP_LIBRARY_TYPE PROPERTY STRINGS HEADER_ONLY STATIC SHARED)
if(NOT LITEHTTPCPP_LIBRARY_TYPE MATCHES "^(HEADER_ONLY|STATIC|SHARED)$")
    message(FATAL_ERROR "LITEHTTPCPP_LIBRARY_TYPE must be HEADER_ONLY, STATIC, or SHARED")
endif()

set(CMAKE_CXX_EXTENSIONS OFF)
include(GNUInstallDirs)
if(LITEHTTPCPP_LIBRARY_TYPE STREQUAL "HEADER_ONLY")
    add_library(litehttpcpp INTERFACE)
    set(LITEHTTPCPP_USAGE INTERFACE)
else()
    add_library(litehttpcpp ${LITEHTTPCPP_LIBRARY_TYPE}
        src/utility.cpp
        src/status_code.cpp
        src/router.cpp
        src/client_http.cpp
        src/server_http.cpp)
    set(LITEHTTPCPP_USAGE PUBLIC)
    target_compile_definitions(litehttpcpp PUBLIC LITEHTTPCPP_COMPILED)
    target_compile_definitions(litehttpcpp PRIVATE LITEHTTPCPP_BUILDING_LIBRARY)
    if(LITEHTTPCPP_LIBRARY_TYPE STREQUAL "SHARED")
        target_compile_definitions(litehttpcpp PUBLIC LITEHTTPCPP_SHARED)
        set_target_properties(litehttpcpp PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
    endif()
endif()
set_target_properties(litehttpcpp PROPERTIES EXPORT_NAME LiteHttpCpp)
add_library(LiteHttpCpp::LiteHttpCpp ALIAS litehttpcpp)
target_compile_features(litehttpcpp ${LITEHTTPCPP_USAGE} cxx_std_23)

if(CMAKE_SOURCE_DIR STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}")
    target_include_directories(litehttpcpp ${LITEHTTPCPP_USAGE} $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
else()
    target_include_directories(litehttpcpp SYSTEM ${LITEHTTPCPP_USAGE} $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
endif()

find_package(Threads REQUIRED)
target_link_libraries(litehttpcpp ${LITEHTTPCPP_USAGE} Threads::Threads)

if(USE_STANDALONE_ASIO)
    target_compile_definitions(litehttpcpp ${LITEHTTPCPP_USAGE} ASIO_STANDALONE)
    # There is no canonical way to use Asio from CMake.
    # In particular, Asio does not support CMake natively.
    # However, Conan and Vcpkg do provide CMake support on their own.
    # Prefer the CMake target and fall back to finding asio.hpp.
    if(NOT TARGET asio::asio)
        find_package(asio)
    endif()
    if(TARGET asio::asio)
        target_link_libraries(litehttpcpp ${LITEHTTPCPP_USAGE} asio::asio)
    else()
        find_path(ASIO_PATH asio.hpp)
        if(NOT ASIO_PATH)
            message(FATAL_ERROR "Standalone Asio not found")
        endif()
        target_include_directories(litehttpcpp SYSTEM ${LITEHTTPCPP_USAGE} ${ASIO_PATH})
    endif()
else()
    # Use BoostConfig.cmake directly instead of the removed FindBoost module (CMP0167).
    # In Boost 1.89.0+, system is header-only, so we try to find it but make it optional
    find_package(Boost 1.53.0 CONFIG COMPONENTS system)
    if(NOT Boost_FOUND)
        # Fallback: try without system component for newer Boost versions where it's header-only
        find_package(Boost 1.53.0 CONFIG REQUIRED)
    endif()

    target_link_libraries(litehttpcpp ${LITEHTTPCPP_USAGE} Boost::boost)

    # Only link Boost::system if the target exists (for older Boost < 1.89)
    if(TARGET Boost::system)
        target_link_libraries(litehttpcpp ${LITEHTTPCPP_USAGE} Boost::system)
    endif()

endif()
if(WIN32)
    target_link_libraries(litehttpcpp ${LITEHTTPCPP_USAGE} ws2_32 wsock32)
endif()

if(APPLE)
    if(EXISTS /usr/local/opt/openssl)
        set(OPENSSL_ROOT_DIR /usr/local/opt/openssl)
    elseif(EXISTS /opt/homebrew/opt/openssl)
        set(OPENSSL_ROOT_DIR /opt/homebrew/opt/openssl)
    endif()
endif()
if(USE_OPENSSL)
    find_package(OpenSSL)
endif()
if(USE_OPENSSL AND OPENSSL_FOUND)
    if(NOT LITEHTTPCPP_LIBRARY_TYPE STREQUAL "HEADER_ONLY")
        target_sources(litehttpcpp PRIVATE src/crypto.cpp
                                           src/client_https.cpp
                                           src/server_https.cpp)
    endif()
    target_compile_definitions(litehttpcpp ${LITEHTTPCPP_USAGE} HAVE_OPENSSL)
    target_link_libraries(litehttpcpp ${LITEHTTPCPP_USAGE} OpenSSL::SSL OpenSSL::Crypto)
endif()

# If LiteHttpCpp is not a sub-project:
if(CMAKE_SOURCE_DIR STREQUAL "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT MSVC)
        add_compile_options(-Wall -Wextra -Wsign-conversion)
        if (CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            add_compile_options(-Wthread-safety)
        endif()
    else()
        add_compile_options(/W1)
    endif()

    # PropertyTree is header-only; file serving uses std::filesystem.
    find_package(Boost 1.53.0 CONFIG REQUIRED)
    add_executable(litehttpcpp_http_example http_examples.cpp)
    target_link_libraries(litehttpcpp_http_example LiteHttpCpp::LiteHttpCpp Boost::boost)
    if(USE_OPENSSL AND OPENSSL_FOUND)
        add_executable(litehttpcpp_https_example https_examples.cpp)
        target_link_libraries(litehttpcpp_https_example LiteHttpCpp::LiteHttpCpp Boost::boost)
    endif()

endif()

if(BUILD_TESTING OR BUILD_FUZZING)
    if(BUILD_TESTING)
        enable_testing()
    endif()
    add_subdirectory(tests)
endif()

include(CMakePackageConfigHelpers)
set(LITEHTTPCPP_WITH_OPENSSL OFF)
if(USE_OPENSSL AND OPENSSL_FOUND)
    set(LITEHTTPCPP_WITH_OPENSSL ON)
endif()
set(LITEHTTPCPP_WITH_ASIO_TARGET OFF)
if(USE_STANDALONE_ASIO AND TARGET asio::asio)
    set(LITEHTTPCPP_WITH_ASIO_TARGET ON)
endif()
configure_package_config_file(config/LiteHttpCppConfig.in
    ${CMAKE_CURRENT_BINARY_DIR}/LiteHttpCppConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LiteHttpCpp)
install(TARGETS litehttpcpp EXPORT LiteHttpCppTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(EXPORT LiteHttpCppTargets NAMESPACE LiteHttpCpp::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LiteHttpCpp)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/LiteHttpCppConfig.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/LiteHttpCpp)
install(DIRECTORY include/litehttpcpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/LiteHttpCpp)
