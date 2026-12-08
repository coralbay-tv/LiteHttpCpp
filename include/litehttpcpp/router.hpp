#ifndef LITEHTTPCPP_ROUTER_HPP
#define LITEHTTPCPP_ROUTER_HPP

#include "config.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace litehttp {
  enum class Method : std::uint8_t { Get, Post, Put, Delete, Patch, Head, Options, Unknown };
  constexpr std::size_t method_count = 7; // Number of real methods (everything before Unknown)

  /// Exact, case-sensitive match as required by RFC 9110.
  inline Method parse_method(std::string_view m) noexcept {
    switch(m.size()) {
    case 3:
      if(m == "GET") return Method::Get;
      if(m == "PUT") return Method::Put;
      break;
    case 4:
      if(m == "POST") return Method::Post;
      if(m == "HEAD") return Method::Head;
      break;
    case 5:
      if(m == "PATCH") return Method::Patch;
      break;
    case 6:
      if(m == "DELETE") return Method::Delete;
      break;
    case 7:
      if(m == "OPTIONS") return Method::Options;
      break;
    }
    return Method::Unknown;
  }

  inline std::string_view method_name(const Method m) noexcept {
    switch(m) {
    case Method::Get: { return "GET"; }
    case Method::Post: { return "POST"; }
    case Method::Put: { return "PUT"; }
    case Method::Delete: { return "DELETE"; }
    case Method::Patch: { return "PATCH"; }
    case Method::Head: { return "HEAD"; }
    case Method::Options: { return "OPTIONS"; }
    default: { return {}; }
    }
  }

  /// Builds the value of an "Allow" header field from a method bitmask
  /// (as returned in Router::Result::allowed).
  LITEHTTPCPP_API std::string allow_header_value(std::uint8_t mask);

  namespace detail {
    // Normalize the pattern view and return an error literal, or nullptr.
    LITEHTTPCPP_API const char *validate_route_pattern(std::string_view &pattern, std::size_t max_depth, std::size_t max_params) noexcept;
  } // namespace detail

  template <class Handler>
  class Router;

  /// Route parameters captured by a matched request.
  ///
  /// Values are non-owning views into the request's path string (raw, NOT percent-decoded).
  /// They are valid for the lifetime of the Request object that holds the path.
  /// Names live inside the Router trie and are valid as long as the Router itself is alive.
  class RouteParams {
    template <class Handler>
    friend class Router;

  public:
    static constexpr std::size_t max_params = 8;

    [[nodiscard]] std::size_t size() const noexcept { return count; }
    [[nodiscard]] bool empty() const noexcept { return count == 0; }

    /// Positional access (0-indexed), in the order parameters appear in the pattern.
    std::string_view operator[](std::size_t index) const noexcept {
      return index < count ? values[index] : std::string_view();
    }

    /// Named access, e.g. get("id") for pattern "/users/:id".
    /// Returns an empty view if the name is not found.
    [[nodiscard]] std::string_view get(const std::string_view name) const noexcept {
      if(!names)
        return {};
      for(std::size_t i = 0; i < count && i < names->size(); ++i) {
        if((*names)[i] == name)
          return values[i];
      }
      return {};
    }

  private:
    std::array<std::string_view, max_params> values{};
    const std::vector<std::string> *names = nullptr;
    std::size_t count = 0;
  };

  /// Segment-trie HTTP router.
  ///
  /// Patterns:
  ///   "/health"          — static segment
  ///   "/users/:id"       — single-segment named parameter
  ///   "/static/*path"    — wildcard: captures the rest of the path (must be the last segment)
  ///
  /// Matching rules:
  ///   - Static segments beat parameters, which beat wildcards.
  ///     The trie backtracks, so "/a/b/c" and "/a/:x/d" coexist safely.
  ///   - One trailing slash is ignored ("/users/" == "/users"). Empty segments ("//") never match.
  ///   - Matching is on the raw (percent-encoded) path. "%2F" does not split segments.
  ///     Parameter and wildcard values are NOT decoded. If you serve files via a wildcard,
  ///     decode and validate the value yourself before touching the filesystem.
  ///   - Paths with more than max_depth segments never match.
  ///
  /// Thread safety:
  ///   - add() and mutation methods (erase, clear, unfreeze) are NOT thread-safe.
  ///   - Register all routes, then call freeze() before the server starts.
  ///   - match() and has_route() may be called concurrently from any number of threads
  ///     while the router is frozen; they never allocate and never throw.
  ///   - stop() preserves routes. Before unfreeze(), erase(), or clear(), wait for
  ///     all I/O workers and application work using handlers/params to finish.
  template <class Handler>
  class Router {
    struct Entry {
      Handler handler;
      std::vector<std::string> names; // parameter names in pattern order
    };

    struct Node {
      std::vector<std::pair<std::string, std::unique_ptr<Node>>> statics; // sorted lexicographically
      std::unique_ptr<Node> param;
      std::unique_ptr<Node> wildcard;
      std::array<std::optional<Entry>, method_count> entries;
      std::uint8_t mask = 0; // bitmask of registered methods at this node
    };

  public:
    static constexpr std::size_t max_depth = 32;

    struct Result {
      const Handler *handler = nullptr; // non-null when a route matched
      std::uint8_t allowed = 0;         // non-zero when path matched but not the method
    };

    // -------------------------------------------------------------------------
    // Registration (call before freeze(); throws if frozen)
    // -------------------------------------------------------------------------

    /// Register a handler for the given method and URL pattern.
    ///
    /// Throws std::invalid_argument for malformed patterns.
    /// Throws std::logic_error for duplicate registrations or if the router is frozen.
    void add(Method method, std::string_view pattern, Handler handler) {
      if(frozen_)
        throw std::logic_error("Router: add() called after freeze()");
      if(static_cast<std::size_t>(method) >= method_count)
        throw std::invalid_argument("Router: unknown method");
      if(auto error = validate_pattern(pattern))
        throw std::invalid_argument(error);

      Node *node = &root_;
      std::vector<std::string> names;
      std::size_t i = 1;
      while(i < pattern.size()) {
        auto end = pattern.find('/', i);
        if(end == std::string_view::npos)
          end = pattern.size();
        auto seg = pattern.substr(i, end - i);
        if(seg[0] == ':' || seg[0] == '*') {
          auto name = seg.substr(1);
          names.emplace_back(name);
          if(seg[0] == ':') {
            if(!node->param)
              node->param = std::make_unique<Node>();
            node = node->param.get();
          }
          else {
            if(!node->wildcard)
              node->wildcard = std::make_unique<Node>();
            node = node->wildcard.get();
          }
        }
        else {
          node = &static_child(*node, seg);
        }
        i = end + 1;
      }

      auto &slot = node->entries[static_cast<std::size_t>(method)];
      if(slot)
        throw std::logic_error("Router: duplicate route " + std::string(method_name(method)) + " " + std::string(pattern));
      slot = Entry{std::move(handler), std::move(names)};
      node->mask |= static_cast<std::uint8_t>(1u << static_cast<std::size_t>(method));
    }

    void get(std::string_view pattern, Handler h) { add(Method::Get, pattern, std::move(h)); }
    void post(std::string_view pattern, Handler h) { add(Method::Post, pattern, std::move(h)); }
    void put(std::string_view pattern, Handler h) { add(Method::Put, pattern, std::move(h)); }
    void del(std::string_view pattern, Handler h) { add(Method::Delete, pattern, std::move(h)); }
    void patch(std::string_view pattern, Handler h) { add(Method::Patch, pattern, std::move(h)); }
    void head(std::string_view pattern, Handler h) { add(Method::Head, pattern, std::move(h)); }
    void options(std::string_view pattern, Handler h) { add(Method::Options, pattern, std::move(h)); }

    // -------------------------------------------------------------------------
    // Lifecycle
    // -------------------------------------------------------------------------

    /// Lock the trie against mutations. Must be called before the server starts
    /// accepting requests. After this, match() may be called from any thread.
    void freeze() noexcept { frozen_ = true; }

    bool frozen() const noexcept { return frozen_; }

    /// Permit mutations again. Call after the server has stopped and all
    /// worker threads have joined (single-threaded context).
    /// Throws std::logic_error if the router is not frozen.
    void unfreeze() {
      if(!frozen_)
        throw std::logic_error("Router: unfreeze() called on an already unfrozen router");
      frozen_ = false;
    }

    // -------------------------------------------------------------------------
    // Mutation (only permitted while !frozen())
    // -------------------------------------------------------------------------

    /// Remove the handler for a specific method and pattern.
    /// Throws std::logic_error if frozen or if the route does not exist.
    void erase(Method method, std::string_view pattern) {
      if(frozen_)
        throw std::logic_error("Router: erase() called while router is frozen");
      if(static_cast<std::size_t>(method) >= method_count)
        throw std::invalid_argument("Router: unknown method");
      if(const auto error = validate_pattern(pattern))
        throw std::invalid_argument(error);

      Node *node = find_node(pattern);
      if(!node)
        throw std::logic_error("Router: erase() — route not found");
      auto &slot = node->entries[static_cast<std::size_t>(method)];
      if(!slot)
        throw std::logic_error("Router: erase() — route not found");
      slot.reset();
      node->mask &= ~static_cast<std::uint8_t>(1u << static_cast<std::size_t>(method));
    }

    /// Remove all handlers for every method on a pattern.
    /// Throws std::logic_error if frozen.
    void erase(std::string_view pattern) {
      if(frozen_)
        throw std::logic_error("Router: erase() called while router is frozen");
      if(const auto error = validate_pattern(pattern))
        throw std::invalid_argument(error);

      Node *node = find_node(pattern);
      if(!node)
        throw std::logic_error("Router: erase() — pattern not found");
      for(auto &slot : node->entries)
        slot.reset();
      node->mask = 0;
    }

    /// Remove all routes and reset the trie to an empty state.
    /// Throws std::logic_error if frozen.
    void clear() {
      if(frozen_)
        throw std::logic_error("Router: clear() called while router is frozen");
      root_ = Node{};
    }

    // -------------------------------------------------------------------------
    // Lookup
    // -------------------------------------------------------------------------

    /// Dispatch a request path against the trie.
    ///
    /// On success (result.handler != nullptr), params is filled in with captured values.
    /// result.allowed is non-zero when the path structure matched but the method did not.
    ///
    /// path must be the path component only (no query string).
    /// This function never allocates and never throws (safe to call from multiple threads
    /// when frozen).
    Result match(Method method, std::string_view path, RouteParams &params) const noexcept {
      Result result;
      params.count = 0;
      params.names = nullptr;
      if(static_cast<std::size_t>(method) >= method_count || path.empty() || path[0] != '/')
        return result;
      if(path.size() > 1 && path.back() == '/' && path[path.size() - 2] != '/')
        path.remove_suffix(1);

      Context ctx{static_cast<std::size_t>(method), path, params, result};
      walk(root_, 1, 0, ctx);
      return result;
    }

    /// Return true if any handler is registered for the given method and pattern.
    /// Useful for unit tests that want to verify route registration without starting a server.
    [[nodiscard]] bool has_route(Method method, std::string_view pattern) const {
      if(static_cast<std::size_t>(method) >= method_count || validate_pattern(pattern))
        return false;

      const Node *node = find_node(pattern);
      if(!node)
        return false;
      const auto &slot = node->entries[static_cast<std::size_t>(method)];
      return slot.has_value();
    }

  private:
    // Normalize and validate without allocating, including for has_route().
    // Return an error literal so mutating APIs can report invalid arguments.
    static const char *validate_pattern(std::string_view &pattern) noexcept {
      return detail::validate_route_pattern(pattern, max_depth, RouteParams::max_params);
    }

    struct Context {
      std::size_t method{};
      std::string_view path;
      RouteParams &params;
      Result &result;
    };

    // Find the matching segment or its insertion position in the sorted children.
    static auto find_static(auto &statics, std::string_view segment) noexcept {
      return std::lower_bound(statics.begin(), statics.end(), segment,
                              [](const auto &entry, std::string_view key) {
                                return std::string_view(entry.first) < key;
                              });
    }

    // Locate or insert a static child node for the given segment key.
    static Node &static_child(Node &node, std::string_view seg) {
      auto it = find_static(node.statics, seg);
      if(it == node.statics.end() || std::string_view(it->first) != seg)
        it = node.statics.emplace(it, std::string(seg), std::make_unique<Node>());
      // Node is heap-allocated, so the reference survives later insertions into statics.
      return *it->second;
    }

    // Walk the registered pattern shape for both lookup and erasure.
    template <class Self>
    auto find_node(this Self &self, std::string_view pattern) noexcept -> decltype(&self.root_) {
      auto *node = &self.root_;
      std::size_t i = 1;
      while(node && i < pattern.size()) {
        auto end = pattern.find('/', i);
        if(end == std::string_view::npos)
          end = pattern.size();
        const auto seg = pattern.substr(i, end - i);
        if(seg.empty())
          return nullptr;

        if(seg.front() == ':')
          node = node->param.get();
        else if(seg.front() == '*')
          node = node->wildcard.get();
        else {
          const auto it = find_static(node->statics, seg);
          if(it == node->statics.end() || std::string_view(it->first) != seg)
            return nullptr;
          node = it->second.get();
        }
        i = end + 1;
      }
      return node;
    }

    // Static/parameter traversal validates one segment at a time. Validate a
    // wildcard's remaining segments too, without rescanning ordinary routes.
    static bool valid_wildcard_path(const std::string_view path, std::size_t i, std::size_t depth) noexcept {
      while(i < path.size()) {
        auto end = path.find('/', i);
        if(end == std::string_view::npos)
          end = path.size();
        if(end == i || ++depth > max_depth)
          return false;
        i = end + 1;
      }
      // A remaining trailing slash here means the input ended with "//";
      // match() already removed a single, ordinary trailing slash.
      return path.back() != '/';
    }

    bool finish(const Node &node, Context &ctx) const noexcept {
      ctx.result.allowed |= node.mask;
      const auto &slot = node.entries[ctx.method];
      if(!slot)
        return false;
      ctx.result.handler = &slot->handler;
      ctx.params.names = &slot->names;
      return true;
    }

    bool walk(const Node &node, std::size_t i, const std::size_t depth, Context &ctx) const noexcept {
      if(i >= ctx.path.size()) // all segments consumed
        return finish(node, ctx);
      if(depth >= max_depth)
        return false;

      auto end = ctx.path.find('/', i);
      if(end == std::string_view::npos)
        end = ctx.path.size();
      auto seg = ctx.path.substr(i, end - i);
      if(seg.empty())
        return false;
      auto next = end + 1;

      // 1. Static children (binary search, highest priority)
      if(const auto it = find_static(node.statics, seg);
         it != node.statics.end() && std::string_view(it->first) == seg && walk(*it->second, next, depth + 1, ctx))
        return true;

      // 2. Parameter child (single segment)
      if(node.param && ctx.params.count < RouteParams::max_params) {
        ctx.params.values[ctx.params.count++] = seg;
        if(walk(*node.param, next, depth + 1, ctx))
          return true;
        --ctx.params.count;
      }

      // 3. Wildcard child (swallows everything that remains)
      if(node.wildcard && ctx.params.count < RouteParams::max_params && valid_wildcard_path(ctx.path, i, depth)) {
        ctx.params.values[ctx.params.count++] = ctx.path.substr(i);
        if(finish(*node.wildcard, ctx))
          return true;
        --ctx.params.count;
      }

      return false;
    }

    Node root_;
    bool frozen_ = false;
  };
} // namespace litehttp

#ifndef LITEHTTPCPP_COMPILED
#include "detail/router.ipp"
#endif

#endif /* LITEHTTPCPP_ROUTER_HPP */
