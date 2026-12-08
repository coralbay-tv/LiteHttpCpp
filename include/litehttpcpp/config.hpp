#ifndef LITEHTTPCPP_CONFIG_HPP
#define LITEHTTPCPP_CONFIG_HPP

// CMake propagates these definitions for compiled-library consumers. Without
// them, including the source-tree headers continues to work without CMake.
#if defined(LITEHTTPCPP_COMPILED)
#define LITEHTTPCPP_IMPL
#if defined(LITEHTTPCPP_SHARED) && defined(_WIN32)
#if defined(LITEHTTPCPP_BUILDING_LIBRARY)
#define LITEHTTPCPP_API __declspec(dllexport)
#else
#define LITEHTTPCPP_API __declspec(dllimport)
#endif
#elif defined(LITEHTTPCPP_SHARED) && (defined(__GNUC__) || defined(__clang__))
#define LITEHTTPCPP_API __attribute__((visibility("default")))
#else
#define LITEHTTPCPP_API
#endif
#else
#define LITEHTTPCPP_IMPL inline
#define LITEHTTPCPP_API
#endif

#endif
