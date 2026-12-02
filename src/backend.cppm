// gitany.backend — the primary interface: re-exports the model and the
// four adapters, plus the registry-driven factory. The dependency graph is a
// tree: model <- partitions <- primary (see backend.model.cppm).

export module gitany.backend;

export import gitany.backend.model;
export import :github;
export import :gitcode;
export import :gitee;
export import :gitlab;

export namespace gitany::backend {

// a platform read from a file (design §4.5) registers here, after the
// built-ins. `desc` is kept alive by whatever owns the strings it names (the
// parsed file); `make` builds the adapter for an API base the way `make`
// below builds a built-in's.
struct Extension {
    std::shared_ptr<const BackendDesc>                             desc;
    std::function<std::unique_ptr<Backend>(std::string_view base)> make;
};

namespace detail {
inline std::vector<Extension>&  extensions() { static std::vector<Extension> v; return v; }
inline std::vector<BackendDesc>& table() { static std::vector<BackendDesc> v; return v; }
inline void refresh() { // built-ins first, then every extension's desc (a copy: the strings stay where they are)
    auto& t = table();
    t.clear();
    for (const auto& b : builtins()) t.push_back(b);
    for (const auto& e : extensions()) t.push_back(*e.desc);
}
} // namespace detail

// Every platform: the built-ins, then the registered files, in that order.
// Loaded before any parallel work; read-only afterwards.
inline std::span<const BackendDesc> registry() {
    if (detail::table().empty()) detail::refresh();
    return detail::table();
}
inline std::span<const Extension> extensions() { return detail::extensions(); }
// false when the id is a built-in's or already registered: a file never
// overrides a platform, under either rule.
inline bool register_extension(Extension e) {
    if (!e.desc || !e.make) return false;
    for (const auto& r : registry())
        if (r.id == e.desc->id) return false;
    detail::extensions().push_back(std::move(e));
    detail::refresh();
    return true;
}
// For tests: forget every registered file.
inline void clear_extensions() {
    detail::extensions().clear();
    detail::refresh();
}
inline bool builtin(std::string_view id) {
    for (const auto& r : builtins())
        if (r.id == id) return true;
    return false;
}
inline const BackendDesc* find(std::string_view id) {
    for (const auto& r : registry())
        if (r.id == id) return &r;
    return nullptr;
}

// `host` overrides the platform's own host — a self-managed instance, or the
// loopback fake the e2e tests run. "gitlab.example.com" keeps https; a full
// origin such as "http://127.0.0.1:8080" is used as written (plain HTTP). The
// API path stays the platform's, because the path is the platform's shape, and the
// host is the only thing an account may change (design §6.1 `host`).
std::unique_ptr<Backend> make(std::string_view id, std::string_view host = {}) {
    const auto* desc = find(id);
    if (!desc) return nullptr;
    std::string base;
    if (host.empty()) base = std::string(desc->api_base);
    else {
        const std::string h(host);
        base = (h.starts_with("http://") || h.starts_with("https://")) ? h : "https://" + h;
        base += desc->api_path;
    }
    for (const auto& e : detail::extensions())
        if (e.desc->id == id) return e.make(base);
    if (id == "github") return github::make(base);
    if (id == "gitcode") return gitcode::make(base);
    if (id == "gitee") return gitee::make(base);
    return gitlab::make(base);
}

} // namespace gitany::backend
