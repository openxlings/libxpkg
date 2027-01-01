module;

export module mcpplibs.xpkg.check;
import mcpplibs.xpkg;
import mcpplibs.xpkg.compat;
import mcpplibs.xpkg.loader;
import mcpplibs.xpkg.platform;
import mcpplibs.xpkg.lua_stdlib;
import mcpplibs.mwrap.lua;
import std;

using namespace mcpplibs::mwrap::lua::macros;
namespace fs  = std::filesystem;

// The format's checker (design 2026-11-27 §9.9): what is wrong with a recipe by
// the rules of the xpkg format, as findings. One implementation, used by every
// host (xlings' `index check`) and by the official index's CI; a rule that
// belongs to one index (its review requirements, its exceptions) stays there.
export namespace mcpplibs::xpkg {

struct Finding {
    std::string code;      // the rule, e.g. "arch-unstated"
    std::string severity;  // "error" | "warning" | "info"
    std::string message;   // what is wrong and what to write instead
    int line = 0;          // the recipe's line, 0 when the finding is about it as a whole
};

// The findings for one recipe file, in the order of the rules below. None is a
// recipe the format accepts.
//
//   load           error    the recipe does not load (its package table cannot be read)
//   spec-missing   warning  no `spec`: read as spec 1
//   spec-newer     error    a spec higher than this library reads
//   spec-old       info     spec 1 or 2; spec 3 is the current one
//   arch-unstated  error (3) / warning  an entry with an artifact on a platform with
//                           two host architectures (linux) that does not list them
//   archs-union    warning  package.archs is not the union of what the entries list
//   compat-name    error (3) / info     a name of the compatibility layer in the code
//   strip          error (3) / warning  a `strip` that is no component count, or one in a
//                           recipe of spec 1 or 2, where the host does not read it
//   build-hook     warning  build() in a recipe of spec 3, which defines installed,
//                           install, config and uninstall
//   dropped        warning  a field the loader dropped (extensions, host_facts, hook_access, runs, presents)
//   openkal-runner-dep  warning  the openkal table depends on what starts images, which the host brings where it is needed
//   runner-dep     error    a program's `runner` names a package the platform's deps do not
//                           (libxpkg 0.0.70): the install plan learns of it before config() runs
//   deps-min-client error   an entry with `deps` of its own, or one whose deps (its platform's or
//                           its own) are written as tables, without a `min_client` of at least
//                           kDepsMinClient: an older client reads neither (libxpkg 0.0.73)
//   deps-on-alias  error    `deps` on an alias: an alias is what its `ref` names
//   bind-on-build  error    `bind` on a build dependency: only runtime dependencies are bound
//   bind-unknown   error    a `bind` that is neither "bound" nor "follow"
//   constraint-without-at warning  a version constraint written without `@` (`xim:okrun>=0.7.1`),
//                           which is read as before; write `xim:okrun@>=0.7.1`
std::vector<Finding> check_recipe(const fs::path& recipe);

// The oldest client that reads an entry's `deps` and a dependency written as a table
// (libxpkg 0.0.73): what an entry using either states as its `min_client`.
inline constexpr std::string_view kDepsMinClient = "2026.12.14.1";

// The findings of every recipe under <index>/pkgs, keyed by the recipe's path,
// and of the index's own declarations (its index-compat.json) under the key "".
std::map<std::string, std::vector<Finding>> check_index(const fs::path& index);

// The hook interface as data: the interface manifest (manifest.lua), the one
// statement of what a hook can call. A host renders its reference from it and
// a tool reads its old-to-new table; neither keeps a copy of its own.
struct InterfaceName {
    std::string name;       // as a recipe writes it: "fs.move"
    std::string kind;       // "action" | "query" | "declaration" | "pure"
    std::string signature;  // "fs.move(src, dst [, { replace = true }])"
    std::string summary;    // what holds after it, or what it answers
    std::string since;      // the libxpkg version that added it; empty: before 0.0.68
    std::string platforms;  // what differs by platform; empty: nothing
};

struct InterfaceModule {
    std::string name;       // imported as xim.libxpkg.<name>
    std::string summary;
    std::vector<InterfaceName> names;
};

struct InterfaceManifest {
    std::vector<InterfaceModule> modules;
    // The part of standard Lua a recipe of spec "3" sees.
    std::vector<std::string> stdlib_globals;
    std::vector<std::string> stdlib_libraries;  // whole: string, table, ...
    std::vector<std::string> stdlib_os;         // os.<name>
    // The compatibility layer (spec 1 and 2): a name, and what a recipe of
    // spec "3" writes instead (empty: nothing is needed).
    std::vector<std::pair<std::string, std::string>> compat;
    // Names the host calls; no recipe's.
    std::vector<std::string> host;
};

// Read once; an empty manifest only if the library's own text does not load.
const InterfaceManifest& interface_manifest();

} // export namespace mcpplibs::xpkg

namespace mcpplibs::xpkg::check_detail {

// A package reference without its version condition: `xim:okrun>=0.7.1` -> `xim:okrun`.
std::string package_of(std::string_view ref) {
    const auto end = ref.find_first_of("@<>=^~ ");
    return std::string(ref.substr(0, end));
}

// Two package references name the same package: equal, or equal after the
// namespace when only one of them writes it (a bare name is the recipe's index).
bool same_package(std::string_view a, std::string_view b) {
    if (a == b) return true;
    const auto ca = a.find(':'), cb = b.find(':');
    if ((ca == std::string_view::npos) == (cb == std::string_view::npos)) return false;
    const auto na = ca == std::string_view::npos ? a : a.substr(ca + 1);
    const auto nb = cb == std::string_view::npos ? b : b.substr(cb + 1);
    return na == nb;
}

// The recipe's code: comments and strings blanked (mcpplibs.xpkg's recipe_code).
std::string code_only(std::string_view text) { return recipe_code(text); }

int line_of(std::string_view text, std::size_t at) {
    return 1 + static_cast<int>(std::count(text.begin(), text.begin() + static_cast<std::ptrdiff_t>(std::min(at, text.size())), '\n'));
}

// `have` is a client version at least `need` (dotted numbers, a missing part 0); empty is none.
bool at_least(std::string_view have, std::string_view need) {
    if (have.empty()) return false;
    const auto parts = [](std::string_view text) {
        std::vector<long> out;
        for (const auto part : std::views::split(text, '.')) {
            long n = 0;
            for (const char c : std::string_view(part.begin(), part.end())) {
                if (c < '0' || c > '9') break;
                n = n * 10 + (c - '0');
            }
            out.push_back(n);
        }
        return out;
    };
    auto a = parts(have), b = parts(need);
    a.resize(std::max(a.size(), b.size()));
    b.resize(a.size());
    return a >= b;
}

bool is_name_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

// The compatibility layer's names and what replaces each, from the interface
// manifest (manifest.lua's `compat`).
std::vector<std::pair<std::string, std::string>> compat_names() {
    static const auto names = [] {
        std::vector<std::pair<std::string, std::string>> out;
        lua_State* L = luaL_newstate();
        if (!L) return out;
        luaL_openlibs(L);
        if (luaL_loadstring(L, std::string(detail::manifest_lua).c_str()) == LUA_OK
                && lua_pcall(L, 0, 1, 0) == LUA_OK) {
            lua_getfield(L, -1, "compat");
            const auto count = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= count; ++i) {
                lua_rawgeti(L, -1, i);
                lua_rawgeti(L, -1, 1);
                std::string name = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
                lua_pop(L, 1);
                lua_rawgeti(L, -1, 2);
                std::string instead = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
                lua_pop(L, 2);
                // "import of an unknown module" and the like are not names.
                if (!name.empty() && name.find(' ') == std::string::npos) out.emplace_back(name, instead);
            }
        }
        lua_close(L);
        return out;
    }();
    return names;
}

// Each use of a compatibility name in `code`: a dotted name (os.mv, fs.mkdir_p)
// where it is followed by something other than more name; a bare global
// (is_host, format, path) where it is not a field of something else and,
// for `path`, where the recipe does not import the path module.
// The recipe defines `name` itself (`local format`, `local function try`,
// `function raise`): its uses are its own, not the layer's.
bool defines(std::string_view code, std::string_view name) {
    for (const auto* form : {"local ", "local function ", "function "}) {
        const auto needle = std::string(form) + std::string(name);
        for (auto at = code.find(needle); at != std::string_view::npos; at = code.find(needle, at + 1)) {
            const auto end = at + needle.size();
            if (end >= code.size() || !is_name_char(code[end])) return true;
        }
    }
    return false;
}

std::vector<Finding> compat_uses(std::string_view code, bool spec3, bool imports_path) {
    std::vector<Finding> out;
    for (const auto& [name, instead] : compat_names()) {
        if (name == "path" && imports_path) continue;
        if (name.find('.') == std::string::npos && defines(code, name)) continue;
        for (std::size_t at = code.find(name); at != std::string_view::npos; at = code.find(name, at + 1)) {
            const auto end = at + name.size();
            if (at > 0 && (is_name_char(code[at - 1]) || code[at - 1] == '.' || code[at - 1] == ':')) continue;
            if (end < code.size() && is_name_char(code[end])) continue;
            // A bare `path` is the global only where it is then indexed.
            if (name == "path" && (end >= code.size() || code[end] != '.')) continue;
            out.push_back({ .code = "compat-name",
                            .severity = spec3 ? "error" : "info",
                            .message = instead.empty()
                                ? std::format("{} is the compatibility layer's; a recipe of spec 3 has no replacement and does without it", name)
                                : std::format("{} is the compatibility layer's; a recipe of spec 3 writes {}", name, instead),
                            .line = line_of(code, at) });
        }
    }
    std::ranges::sort(out, {}, &Finding::line);
    return out;
}

// The line of the version entry `version` of `platform` in the recipe text, a
// best guess for a message: `["1.2.3"] =` after the platform's name.
int entry_line(std::string_view text, std::string_view platform, std::string_view version) {
    auto p = text.find(std::string(platform) + " =");
    if (p == std::string_view::npos) p = text.find(std::string(platform) + "=");
    const auto from = p == std::string_view::npos ? 0 : p;
    const auto at = text.find("[\"" + std::string(version) + "\"]", from);
    return at == std::string_view::npos ? 0 : line_of(text, at);
}

// The architecture an unstated entry of a platform is (§4.4, design
// 2026-11-27 §5.3): macOS arm64, and Windows x86_64, whose artifacts before
// Windows on ARM64 had a host are all x86_64's. Empty for linux, where an
// entry states its architectures.
std::string_view single_host_arch(std::string_view platform) {
    if (platform == "macosx") return "aarch64";
    if (platform == "windows") return "x86_64";
    return {};
}

} // namespace mcpplibs::xpkg::check_detail

namespace mcpplibs::xpkg {

std::vector<Finding> check_recipe(const fs::path& recipe) {
    using namespace check_detail;
    std::vector<Finding> out;
    std::string text;
    {
        std::ifstream in(recipe, std::ios::binary);
        if (!in) return { { .code = "load", .severity = "error", .message = recipe.string() + ": cannot be read" } };
        std::ostringstream ss;
        ss << in.rdbuf();
        text = std::move(ss).str();
    }
    auto loaded = load_package(recipe);
    if (!loaded) {
        out.push_back({ .code = "load", .severity = "error", .message = loaded.error() });
        // What the code uses is still worth saying when the cause is one of them.
        const bool spec3 = declared_spec(text) == "3";
        for (auto& f : compat_uses(code_only(text), spec3, text.find("xim.libxpkg.path") != std::string::npos))
            if (spec3) out.push_back(std::move(f));
        return out;
    }
    const auto& pkg = *loaded;
    const auto spec = spec_number(pkg.spec);
    const bool spec3 = spec && *spec == 3;
    if (pkg.spec.empty()) {
        out.push_back({ .code = "spec-missing", .severity = "warning",
                        .message = "no spec: read as spec 1; a new recipe writes spec = \"3\"" });
    } else if (!spec) {
        out.push_back({ .code = "spec-missing", .severity = "warning",
                        .message = std::format("spec \"{}\" names no spec: read as spec 1", pkg.spec) });
    } else if (*spec > kHighestSpec) {
        out.push_back({ .code = "spec-newer", .severity = "error",
                        .message = std::format("spec \"{}\" is newer than this checker reads (the highest is {})", pkg.spec, kHighestSpec) });
        return out;
    } else if (*spec < 3) {
        out.push_back({ .code = "spec-old", .severity = "info",
                        .message = std::format("spec \"{}\": spec 3 is the current one (no compatibility layer, the host lands the download)", pkg.spec) });
    }

    // Architectures: an entry with an artifact names the ones it ships, on a
    // platform with two host architectures (design §5.3; today Linux).
    std::set<std::string> listed;
    bool anyEnumerates = false;
    std::vector<std::string> platforms;
    for (const auto& [platform, _] : pkg.xpm.entries) platforms.push_back(platform);
    std::ranges::sort(platforms);
    for (const auto& platform : platforms) {
        const auto& versions = pkg.xpm.entries.at(platform);
        std::vector<std::string> keys;
        for (const auto& [version, _] : versions) keys.push_back(version);
        std::ranges::sort(keys);
        for (const auto& version : keys) {
            const auto& entry = versions.at(version);
            if (!entry.ref.empty()) continue;
            auto archs = entry_architectures(entry);
            // A platform with one host architecture (§4.4): an entry with an
            // artifact that names none ships that one.
            if (archs.empty() && !declares_no_download_source(pkg.xpm, &entry, platform))
                if (const auto one = single_host_arch(platform); !one.empty()) archs.insert(std::string(one));
            if (!archs.empty()) anyEnumerates = true;
            listed.insert(archs.begin(), archs.end());
            if (platform != "linux" || pkg.type == PackageType::Subos) continue;
            if (declares_no_download_source(pkg.xpm, &entry, platform)) continue;
            // A git repository is a source the hooks build, no machine's artifact (§4.4).
            if (entry.url.ends_with(".git")) continue;
            const auto evidence = classify_arch_evidence(pkg, &entry);
            if (evidence == ArchEvidence::Weak || evidence == ArchEvidence::None) {
                out.push_back({ .code = "arch-unstated", .severity = spec3 ? "error" : "warning",
                                .message = std::format(
                                    "xpm.{}[\"{}\"]: one artifact and no architecture named; list it for the ones it is "
                                    "(sha256 = {{ x86_64 = \"<hash>\" }}, the same hash under each architecture when it "
                                    "has no machine code)", platform, version),
                                .line = entry_line(text, platform, version) });
            }
        }
    }
    if (anyEnumerates) {
        std::set<std::string> declared;
        for (const auto& a : pkg.archs) declared.insert(normalize_arch(a));
        std::vector<std::string> missing, extra;
        std::ranges::set_difference(listed, declared, std::back_inserter(missing));
        std::ranges::set_difference(declared, listed, std::back_inserter(extra));
        if (!missing.empty() || !extra.empty()) {
            std::string what;
            auto join = [](const std::vector<std::string>& v) {
                std::string s;
                for (const auto& x : v) s += (s.empty() ? "" : ", ") + x;
                return s;
            };
            if (!missing.empty()) what += "entries list " + join(missing) + " and archs does not";
            if (!extra.empty()) what += std::string(what.empty() ? "" : "; ") + "archs lists " + join(extra) + " and no entry does";
            out.push_back({ .code = "archs-union", .severity = "warning",
                            .message = "package.archs is the union of what the entries list: " + what });
        }
    }

    // The names the code uses.
    const auto code = code_only(text);
    for (auto& f : compat_uses(code, spec3, text.find("xim.libxpkg.path") != std::string::npos))
        out.push_back(std::move(f));

    // strip, and what the loader dropped.
    bool stripStated = !pkg.xpm.platform_strip.empty();
    for (const auto& [_, versions] : pkg.xpm.entries)
        for (const auto& [__, entry] : versions)
            if (entry.strip >= 0) stripStated = true;
    for (const auto& w : pkg.warnings) {
        const bool isStrip = w.find(".strip:") != std::string::npos;
        out.push_back({ .code = isStrip ? "strip" : "dropped",
                        .severity = isStrip && spec3 ? "error" : "warning", .message = w });
    }
    if (stripStated && !spec3) {
        out.push_back({ .code = "strip", .severity = "warning",
                        .message = "strip is read for recipes of spec 3; a recipe of spec 1 or 2 is landed by its install hook" });
    }
    // runner-dep: every `runner = "<package>..."` in the code names a package of
    // the deps of each platform the recipe has entries for.
    for (std::size_t at = code.find("runner"); at != std::string::npos; at = code.find("runner", at + 1)) {
        if (at > 0 && is_name_char(code[at - 1])) continue;
        std::size_t k = at + 6;
        if (k < code.size() && is_name_char(code[k])) continue;
        while (k < code.size() && (code[k] == ' ' || code[k] == '\t')) ++k;
        if (k >= code.size() || code[k] != '=' || (k + 1 < code.size() && code[k + 1] == '=')) continue;
        ++k;
        while (k < text.size() && (text[k] == ' ' || text[k] == '\t')) ++k;
        if (k >= text.size() || (text[k] != '"' && text[k] != '\'')) continue;
        const char quote = text[k];
        const auto close = text.find(quote, k + 1);
        if (close == std::string::npos) continue;
        const auto runner = package_of(std::string_view(text).substr(k + 1, close - k - 1));
        if (runner.empty()) continue;
        std::vector<std::string> missing;
        const auto names = [&](const std::string& dep) { return same_package(package_of(dep), runner); };
        for (const auto& [platform, versions] : pkg.xpm.entries) {
            const auto it = pkg.xpm.runtime_deps.find(platform);
            const auto by = pkg.xpm.runner_deps.find(platform);
            // `deps.runner` (spec §4.8), of the platform or of each of its versions, or a runtime dependency; for images
            // the first alone, as a system may start them itself (§4.10).
            const bool stated = (by != pkg.xpm.runner_deps.end() && names(by->second)) ||
                std::ranges::all_of(versions, [&](const auto& one) { return !one.second.ref.empty() || names(one.second.runner_dep); });
            const bool has = stated || (platform != platform::kOpenkal && it != pkg.xpm.runtime_deps.end() && std::ranges::any_of(it->second, names));
            if (!has) missing.push_back(platform);
        }
        std::ranges::sort(missing);
        std::string platforms;
        for (const auto& m : missing) platforms += (platforms.empty() ? "" : ", ") + m;
        if (!missing.empty())
            out.push_back({ .code = "runner-dep", .severity = "error",
                            .message = "runner " + runner + " is not in the deps of " + platforms +
                                       ": state it there (deps = { runner = \"" + runner + "\" }), so the install plan has it before config() runs",
                            .line = line_of(code, at) });
    }
    if (const auto it = pkg.xpm.runtime_deps.find(std::string(platform::kOpenkal)); it != pkg.xpm.runtime_deps.end())
        for (const auto& dep : it->second)
            if (same_package(package_of(dep), "xim:okrun"))
                out.push_back({ .code = "openkal-runner-dep", .severity = "warning",
                                .message = "xpm.openkal depends on " + dep + " everywhere, also where the system starts images itself: "
                                           "state it as deps = { runner = \"" + dep + "\" }",
                                .line = entry_line(text, platform::kOpenkal, dep) });
    // Dependencies (0.0.73): entry `deps`, table items and their `bind`, constraints without `@`.
    {
        const auto without_at = [](const std::string& dep) {
            return dep.find('@') == std::string::npos && dep.find_first_of("<>=^~") != std::string::npos;
        };
        std::set<std::string> flagged;
        const auto check_list = [&](const std::vector<std::string>& list) {
            for (const auto& dep : list)
                if (without_at(dep) && flagged.insert(dep).second)
                    out.push_back({ .code = "constraint-without-at", .severity = "warning",
                                    .message = "the constraint of '" + dep + "' has no '@': write '" +
                                               dep.substr(0, dep.find_first_of("<>=^~")) + "@" +
                                               dep.substr(dep.find_first_of("<>=^~")) + "'" });
        };
        const auto check_binds = [&](const DepBinds& binds, const std::string& where) {
            for (const auto& [dep, word] : binds.build)
                out.push_back({ .code = "bind-on-build", .severity = "error",
                                .message = "'" + dep + "' in the build deps of " + where + " has a bind: only runtime dependencies are bound" });
            for (const auto* group : { &binds.runtime, &binds.build })
                for (const auto& [dep, word] : *group)
                    if (word != "bound" && word != "follow")
                        out.push_back({ .code = "bind-unknown", .severity = "error",
                                        .message = "bind = \"" + word + "\" on '" + dep + "' in " + where + " is neither \"bound\" nor \"follow\"" });
        };
        for (const auto& [platform, list] : pkg.xpm.runtime_deps) check_list(list);
        for (const auto& [platform, list] : pkg.xpm.build_deps) check_list(list);
        for (const auto& [platform, binds] : pkg.xpm.dep_binds) check_binds(binds, "xpm." + platform);
        for (const auto& [platform, versions] : pkg.xpm.entries) {
            const auto platformTables = [&] {
                const auto it = pkg.xpm.dep_binds.find(platform);
                return it != pkg.xpm.dep_binds.end() && (!it->second.runtime.empty() || !it->second.build.empty());
            }();
            for (const auto& [version, entry] : versions) {
                const std::string where = "xpm." + platform + "[\"" + version + "\"]";
                if (entry.deps_written && !entry.ref.empty())
                    out.push_back({ .code = "deps-on-alias", .severity = "error",
                                    .message = where + " is an alias and has deps: an alias is what its ref names" });
                check_list(entry.runtime_deps);
                check_list(entry.build_deps);
                check_binds(entry.dep_binds, where);
                const bool tables = platformTables || !entry.dep_binds.runtime.empty() || !entry.dep_binds.build.empty();
                if ((entry.deps_written || tables) && entry.ref.empty() && !at_least(entry.min_client, kDepsMinClient))
                    out.push_back({ .code = "deps-min-client", .severity = "error",
                                    .message = where + (entry.deps_written ? " has deps of its own" : " has dependencies written as tables") +
                                               " and no min_client of at least " + std::string(kDepsMinClient) +
                                               ": an older client reads neither, and installs the wrong closure" });
            }
        }
    }
    if (spec3) {
        for (std::size_t at = code.find("function build"); at != std::string::npos; at = code.find("function build", at + 1)) {
            const auto end = at + std::string_view("function build").size();
            if (end < code.size() && is_name_char(code[end])) continue;
            out.push_back({ .code = "build-hook", .severity = "warning",
                            .message = "build() is not a hook of spec 3 (installed, install, config, uninstall)",
                            .line = line_of(code, at) });
        }
    }
    return out;
}

const InterfaceManifest& interface_manifest() {
    static const InterfaceManifest manifest = [] {
        InterfaceManifest out;
        lua_State* L = luaL_newstate();
        if (!L) return out;
        luaL_openlibs(L);
        const auto str = [L](int at) -> std::string {
            return lua_type(L, at) == LUA_TSTRING ? lua_tostring(L, at) : "";
        };
        const auto field = [&](const char* key) {
            lua_getfield(L, -1, key);
            auto v = str(-1);
            lua_pop(L, 1);
            return v;
        };
        // The strings of the list at the top of the stack.
        const auto strings = [&] {
            std::vector<std::string> v;
            const auto n = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= n; ++i) {
                lua_rawgeti(L, -1, i);
                if (auto s = str(-1); !s.empty()) v.push_back(std::move(s));
                lua_pop(L, 1);
            }
            return v;
        };
        if (luaL_loadstring(L, std::string(detail::manifest_lua).c_str()) == LUA_OK
                && lua_pcall(L, 0, 1, 0) == LUA_OK) {
            lua_getfield(L, -1, "modules");
            const auto modules = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer m = 1; m <= modules; ++m) {
                lua_rawgeti(L, -1, m);
                InterfaceModule mod { .name = field("name"), .summary = field("summary") };
                lua_getfield(L, -1, "entries");
                const auto rows = static_cast<lua_Integer>(lua_rawlen(L, -1));
                for (lua_Integer r = 1; r <= rows; ++r) {
                    lua_rawgeti(L, -1, r);
                    InterfaceName row;
                    lua_rawgeti(L, -1, 1); row.name = mod.name + "." + str(-1); lua_pop(L, 1);
                    lua_rawgeti(L, -1, 2); row.kind = str(-1); lua_pop(L, 1);
                    lua_rawgeti(L, -1, 3); row.signature = str(-1); lua_pop(L, 1);
                    lua_rawgeti(L, -1, 4); row.summary = str(-1); lua_pop(L, 1);
                    row.since = field("since");
                    row.platforms = field("platforms");
                    mod.names.push_back(std::move(row));
                    lua_pop(L, 1);
                }
                lua_pop(L, 2);
                out.modules.push_back(std::move(mod));
            }
            lua_pop(L, 1);

            lua_getfield(L, -1, "stdlib");
            lua_getfield(L, -1, "globals");   out.stdlib_globals = strings();   lua_pop(L, 1);
            lua_getfield(L, -1, "libraries"); out.stdlib_libraries = strings(); lua_pop(L, 1);
            lua_getfield(L, -1, "os");        out.stdlib_os = strings();        lua_pop(L, 1);
            lua_pop(L, 1);

            lua_getfield(L, -1, "host");
            out.host = strings();
            lua_pop(L, 1);

            lua_getfield(L, -1, "compat");
            const auto count = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= count; ++i) {
                lua_rawgeti(L, -1, i);
                lua_rawgeti(L, -1, 1);
                auto name = str(-1);
                lua_pop(L, 1);
                lua_rawgeti(L, -1, 2);
                auto instead = str(-1);
                lua_pop(L, 2);
                if (!name.empty()) out.compat.emplace_back(std::move(name), std::move(instead));
            }
            lua_pop(L, 1);
        }
        lua_close(L);
        return out;
    }();
    return manifest;
}

std::map<std::string, std::vector<Finding>> check_index(const fs::path& index) {
    std::map<std::string, std::vector<Finding>> out;
    if (auto d = index_declarations(index); !d) {
        out[""].push_back({ .code = "load", .severity = "error", .message = d.error() });
    }
    std::error_code ec;
    std::vector<fs::path> recipes;
    for (fs::recursive_directory_iterator it(index / "pkgs", ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file() && it->path().extension() == ".lua") recipes.push_back(it->path());
    if (ec && !fs::exists(index / "pkgs"))
        out[""].push_back({ .code = "load", .severity = "error", .message = (index / "pkgs").string() + ": no recipes here" });
    std::ranges::sort(recipes);
    for (const auto& r : recipes) {
        auto findings = check_recipe(r);
        if (!findings.empty()) out[r.string()] = std::move(findings);
    }
    return out;
}

} // namespace mcpplibs::xpkg
