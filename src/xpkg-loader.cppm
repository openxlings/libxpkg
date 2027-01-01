module;

export module mcpplibs.xpkg.loader;
import mcpplibs.xpkg;
import mcpplibs.xpkg.shell;
import mcpplibs.xpkg.lua_stdlib;
import mcpplibs.mwrap.lua;
import std;

using namespace mcpplibs::mwrap::lua::macros;
namespace fs  = std::filesystem;

export namespace mcpplibs::xpkg {

// Where a package index's build script writes its console output, when the
// caller wants it rather than the process's stdout.
//
// pkgindex-build.lua reports progress as a self-refreshing terminal line
// ("\r[i/n] ns::file\033[K"). Written to fd 1 it reaches a file or a pipe as
// carriage returns and escape sequences, and only the caller knows where its
// output goes. With a BuildOutput set, the script's `io.write` and `print` hand
// their text here, unchanged and in order; the caller decides what a line is
// and how to show it. Without one, nothing changes.
using BuildOutput = std::function<void(std::string_view)>;

struct LoaderContext {
    std::string platform;
    std::string arch;
    // The index whose libs a recipe in no index with libs of its own imports
    // at its top level (a recipe given by path, a host's local overlay): the
    // host's answer, as the executor's ReadTarget::pkgindex_dir. A recipe's
    // own index comes first.
    std::string pkgindex_dir;
};

struct MetadataInvocation {
    fs::path package;
    LoaderContext context;
};
using MetadataBoundary = std::function<std::expected<Package, std::string>(const MetadataInvocation&)>;
using IndexBuildBoundary = std::function<std::expected<void, std::string>(const fs::path&, const BuildOutput&)>;

struct LoaderBoundaries {
    MetadataBoundary metadata;
    IndexBuildBoundary index_build;
};

// What an index says about itself in its index-compat.json that the loader
// acts on (design 2026-11-27 §9.8).
struct IndexDeclarations {
    fs::path root;
    // `"recipes": { "template": "template.lua" }`: a file of the index run
    // after every recipe of pkgs/, in the recipe's environment, as if it were
    // written at its end. The files on disk are not changed, and the index's
    // pkgindex-build.lua (which appended it to each one) is not run. Empty
    // when the index declares none.
    fs::path recipe_template;
};

// The declarations of the index at `root`. No index-compat.json, or none of
// these declarations in it, is an empty result; one that cannot be read, or a
// template that is not a file of the index, is an error that names it.
std::expected<IndexDeclarations, std::string> index_declarations(const fs::path& root);

// The declarations of the index a recipe file is in (<root>/pkgs/<letter>/<file>.lua);
// an empty result for a recipe that is in no index.
std::expected<IndexDeclarations, std::string> recipe_index_declarations(const fs::path& recipe);

// The text a recipe is: its file, followed by its index's template when the
// index declares one. What a host keeps of a recipe for later (the copy it
// removes the package with) is this text.
std::expected<std::string, std::string> recipe_text(const fs::path& recipe);


} // export namespace mcpplibs::xpkg

namespace mcpplibs::xpkg::loader_detail {

std::expected<PackageIndex, std::string>
build_index_impl(const fs::path& repo_dir, const std::string& defaultNamespace,
                 const BuildOutput& buildOutput, const LoaderContext& context,
                 const LoaderBoundaries* boundaries);


// Register loader sandbox: no-op import() + defensive stubs for the
// compatibility layer's names (compat.lua), so that reading the `package`
// table of a recipe of spec "1" or "2" runs none of its hooks and needs none
// of the executor's modules.
void register_loader_sandbox(
    lua_State* L,
    std::string_view platform,
    std::string_view arch) {
    lua_pushstring(L, std::string(platform).c_str());
    lua_setglobal(L, "__xpkg_platform__");
    lua_pushstring(L, std::string(arch).c_str());
    lua_setglobal(L, "__xpkg_arch__");
    luaL_dostring(L,
        // no-op import: returns a deep proxy and binds it to the global of the
        // module's last name, as the executor's import does
        // The proxy returns '' for string operations and nested proxies for
        // chained access like platform.get_config_info().rundir
        "do "
        "  local function make_proxy() "
        "    local p = setmetatable({}, { "
        "      __index = function(_, k) "
        "        return make_proxy() "
        "      end, "
        "      __call = function() return make_proxy() end, "
        "      __tostring = function() return '' end, "
        "      __concat = function(a, b) return tostring(a) .. tostring(b) end "
        "    }) "
        "    return p "
        "  end "
        "  import = function(name, ...) "
        "    local proxy = make_proxy() "
        "    if type(name) == 'string' then "
        "      local short = name:match('[^.]+$') or name "
        "      rawset(_G, short, proxy) "
        "    end "
        "    return proxy "
        "  end "
        "end\n"

        // non-standard global stubs
        "function is_host(...) "
        "  for i = 1, select('#', ...) do "
        "    if select(i, ...) == __xpkg_platform__ then return true end "
        "  end "
        "  return false "
        "end\n"
        "function is_arch(...) "
        "  for i = 1, select('#', ...) do "
        "    if select(i, ...) == __xpkg_arch__ then return true end "
        "  end "
        "  return false "
        "end\n"
        "is_plat = is_host\n"
        "_RUNTIME = { platform = __xpkg_platform__, arch = __xpkg_arch__ }\n"
        "format = string.format\n"

        // os extensions (safe defaults)
        "os.host      = function() return __xpkg_platform__ ~= '' and __xpkg_platform__ or 'unknown' end\n"
        "os.arch      = function() return __xpkg_arch__ ~= '' and __xpkg_arch__ or 'unknown' end\n"
        "os.isfile    = os.isfile or function() return false end\n"
        "os.isdir     = os.isdir or function() return false end\n"
        "os.scriptdir = os.scriptdir or function() return '.' end\n"
        "os.dirs      = os.dirs or function() return {} end\n"
        "os.files     = os.files or function() return {} end\n"
        "os.exists    = os.exists or function() return false end\n"
        "os.tryrm     = os.tryrm or function() end\n"
        "os.trymv     = os.trymv or function() end\n"
        "os.iorun     = os.iorun or function() return nil end\n"
        "os.cd        = os.cd or function() end\n"
        "os.mkdir     = os.mkdir or function() end\n"
        "os.sleep     = os.sleep or function() end\n"

        // path module stub (robust to nil args from other stubs)
        "path = path or {}\n"
        "path.join      = path.join or function(...) "
        "  local parts = {} "
        "  for i = 1, select('#', ...) do "
        "    local v = select(i, ...) "
        "    if v ~= nil then parts[#parts+1] = tostring(v) end "
        "  end "
        "  return table.concat(parts, '/') "
        "end\n"
        "path.filename  = path.filename or function(p) return type(p)=='string' and (p:match('[^/\\\\]+$') or p) or '' end\n"
        "path.directory = path.directory or function(p) return type(p)=='string' and (p:match('(.*)[/\\\\]') or '.') or '.' end\n"
        "path.basename  = path.basename or function(p) return type(p)=='string' and (p:match('[^/\\\\]+$') or p) or '' end\n"

        // io extensions
        "io.readfile  = io.readfile or function() return '' end\n"
        "io.writefile = io.writefile or function() end\n"

        // try/catch stub
        "try = try or function(block) pcall(block[1]) end\n"

        // cprint stub
        "cprint = cprint or print\n"

        // string extensions
        "string.replace = string.replace or function(s, old, new) return s:gsub(old, new) end\n"
        "string.split   = string.split or function(s, sep) "
        "  local r = {} "
        "  for m in (s .. sep):gmatch('(.-)' .. sep) do r[#r+1] = m end "
        "  return r "
        "end\n"

        // raise stub
        "raise = raise or function() end\n"

        // noop module-level stubs (return '' so path.join etc. get strings, not nil)
        "runtime = setmetatable({}, { __index = function() return function() return '' end end })\n"
        "system  = setmetatable({}, { __index = function() return function() return '' end end })\n"
        "libxpkg = setmetatable({}, { __index = function() return setmetatable({}, { __index = function() return function() return '' end end }) end })\n"
    );
}

std::unordered_map<std::string, std::string> get_str_map(lua_State* L, int idx, const char* key) {
    std::unordered_map<std::string, std::string> result;
    lua_getfield(L, idx, key);
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_type(L, -2) == LUA_TSTRING && lua_type(L, -1) == LUA_TSTRING)
                result[lua_tostring(L, -2)] = lua_tostring(L, -1);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    return result;
}

bool is_list(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    const bool list = lua_type(L, -1) == LUA_TTABLE && lua_rawlen(L, -1) > 0;
    lua_pop(L, 1);
    return list;
}

std::string get_str(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    std::string r;
    if (lua_type(L, -1) == LUA_TSTRING)
        r = lua_tostring(L, -1);
    lua_pop(L, 1);
    return r;
}

bool get_bool(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    bool r = lua_toboolean(L, -1);
    lua_pop(L, 1);
    return r;
}

// A non-negative integer field, or 0. Lenient like the readers above: a
// malformed value reads as absent. The index's own CI rejects it.
int get_nonneg_int(lua_State* L, int idx, const char* key) {
    lua_getfield(L, idx, key);
    int r = 0;
    if (lua_isinteger(L, -1)) {
        auto v = lua_tointeger(L, -1);
        if (v >= 0 && v <= std::numeric_limits<int>::max())
            r = static_cast<int>(v);
    }
    lua_pop(L, 1);
    return r;
}

// `strip`: a whole number of path components, 0..64. -1 when absent; -2 when
// present and not such a number (the caller words the warning).
int get_strip(lua_State* L, int idx) {
    lua_getfield(L, idx, "strip");
    int r = -1;
    if (lua_isinteger(L, -1)) {
        const auto v = lua_tointeger(L, -1);
        r = (v >= 0 && v <= 64) ? static_cast<int>(v) : -2;
    } else if (lua_type(L, -1) != LUA_TNIL) {
        r = -2;
    }
    lua_pop(L, 1);
    return r;
}

std::vector<std::string> get_str_array(lua_State* L, int idx, const char* key) {
    std::vector<std::string> result;
    lua_getfield(L, idx, key);
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_pushnil(L);
        while (lua_next(L, -2)) {
            if (lua_type(L, -1) == LUA_TSTRING)
                result.push_back(lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    return result;
}

// ---- extensions: namespaced data the loader keeps as JSON text ----
//
// `extensions = { luban = { tier = 2, title = { en = "labwc" } } }` is read by
// the program each first-level key names; libxpkg and xlings keep it and hand
// it on unchanged (xpkg V2 spec, "extensions"). The loader turns the Lua table
// into canonical JSON text: object keys sorted, a table whose keys are exactly
// 1..n an array, an empty table an array. A value JSON cannot carry (a
// function, userdata, a non-finite number, a non-string key outside an array)
// is dropped with a warning; a table nested deeper than kExtensionsMaxDepth is
// dropped the same way (a table that holds itself ends there). The whole
// `extensions` is dropped, with a warning, when its text is over
// kExtensionsMaxBytes -- never cut, so half of it is never read as all of it.
inline constexpr std::size_t kExtensionsMaxBytes = 4096;
inline constexpr int kExtensionsMaxDepth = 16;

void json_quote(std::string& out, std::string_view s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) out += std::format("\\u{:04x}", static_cast<unsigned>(c));
                else out += static_cast<char>(c);
        }
    }
    out += '"';
}

std::string lua_string_at(lua_State* L, int idx) {
    std::size_t len = 0;
    const char* p = lua_tolstring(L, idx, &len);
    return p ? std::string(p, static_cast<std::size_t>(len)) : std::string{};
}

// Appends the value at `idx` as JSON; false (and a warning) when it is dropped.
bool lua_to_json(lua_State* L, int idx, std::string& out, const std::string& where,
                 std::vector<std::string>& warnings, int depth) {
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx)) {
        case LUA_TSTRING:
            json_quote(out, lua_string_at(L, idx));
            return true;
        case LUA_TBOOLEAN:
            out += lua_toboolean(L, idx) ? "true" : "false";
            return true;
        case LUA_TNUMBER: {
            if (lua_isinteger(L, idx)) {
                out += std::to_string(lua_tointeger(L, idx));
                return true;
            }
            const double v = lua_tonumber(L, idx);
            if (!std::isfinite(v)) {
                warnings.push_back(where + ": a number that is not finite, dropped");
                return false;
            }
            out += std::format("{}", v);
            return true;
        }
        case LUA_TTABLE: break;
        default:
            warnings.push_back(where + ": a value of a type JSON cannot carry, dropped");
            return false;
    }
    if (depth >= kExtensionsMaxDepth) {
        warnings.push_back(where + ": nested deeper than " + std::to_string(kExtensionsMaxDepth) + ", dropped");
        return false;
    }
    // Count the keys; the table is an array when they are exactly 1..n.
    std::size_t keys = 0;
    bool allStrings = true;
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        ++keys;
        if (lua_type(L, -2) != LUA_TSTRING) allStrings = false;
        lua_pop(L, 1);
    }
    const auto n = static_cast<std::size_t>(lua_rawlen(L, idx));
    if (keys == 0 || (n == keys && !allStrings)) {
        out += '[';
        bool first = true;
        for (std::size_t i = 1; i <= n; ++i) {
            lua_rawgeti(L, idx, static_cast<lua_Integer>(i));
            std::string item;
            if (lua_to_json(L, -1, item, where + "[" + std::to_string(i) + "]", warnings, depth + 1)) {
                if (!first) out += ',';
                out += item;
                first = false;
            }
            lua_pop(L, 1);
        }
        out += ']';
        return true;
    }
    std::vector<std::string> names;
    lua_pushnil(L);
    while (lua_next(L, idx)) {
        if (lua_type(L, -2) == LUA_TSTRING) names.push_back(lua_string_at(L, -2));
        else warnings.push_back(where + ": a key that is not a string, dropped");
        lua_pop(L, 1);
    }
    std::ranges::sort(names);
    out += '{';
    bool first = true;
    for (const auto& name : names) {
        lua_pushstring(L, name.c_str());
        lua_rawget(L, idx);
        std::string item;
        if (lua_to_json(L, -1, item, where + "." + name, warnings, depth + 1)) {
            if (!first) out += ',';
            json_quote(out, name);
            out += ':';
            out += item;
            first = false;
        }
        lua_pop(L, 1);
    }
    out += '}';
    return true;
}

// The package's `extensions` as JSON text of an object, or "" when it has none.
std::string get_extensions(lua_State* L, int idx, std::vector<std::string>& warnings) {
    lua_getfield(L, idx, "extensions");
    std::string out;
    const int type = lua_type(L, -1);
    if (type == LUA_TTABLE) {
        std::vector<std::string> notes;
        std::string text;
        lua_to_json(L, -1, text, "extensions", notes, 0);
        if (text.size() > kExtensionsMaxBytes) {
            warnings.push_back(std::format("extensions: {} bytes, over the {} limit, dropped",
                                           text.size(), kExtensionsMaxBytes));
        } else if (text.starts_with('[') && text != "[]") {
            warnings.push_back("extensions: a list, not a table of namespaces, dropped");
        } else {
            for (auto& note : notes) warnings.push_back(std::move(note));
            out = text == "[]" ? std::string{} : std::move(text);
        }
    } else if (type != LUA_TNIL) {
        warnings.push_back("extensions: not a table, dropped");
    }
    lua_pop(L, 1);
    return out;
}

// ---- host_facts: the host files a package's configuration depends on ----
//
// `host_facts = { linux = { "/sys/module/nvidia/version" } }`: per platform,
// the absolute paths of host files whose contents config() reads. The shape
// is xpm's (platform names as keys). A path that is not absolute in either
// spelling (`/...`, `C:\...`, `C:/...`, `\\server\...`) is dropped with a
// warning, as is a value of the wrong type: a fact the client cannot locate
// is not a fact it can check.
bool is_absolute_host_path(std::string_view p) {
    if (p.starts_with('/')) return true;
    if (p.starts_with("\\\\")) return true;
    return p.size() >= 3 && std::isalpha(static_cast<unsigned char>(p[0])) &&
           p[1] == ':' && (p[2] == '\\' || p[2] == '/');
}

std::unordered_map<std::string, std::vector<std::string>>
get_host_facts(lua_State* L, int idx, std::vector<std::string>& warnings) {
    std::unordered_map<std::string, std::vector<std::string>> facts;
    lua_getfield(L, idx, "host_facts");
    const int type = lua_type(L, -1);
    if (type != LUA_TTABLE) {
        if (type != LUA_TNIL) warnings.push_back("host_facts: not a table, dropped");
        lua_pop(L, 1);
        return facts;
    }
    if (lua_rawlen(L, -1) > 0) {
        warnings.push_back("host_facts: a list, not a table of platforms, dropped");
        lua_pop(L, 1);
        return facts;
    }
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            warnings.push_back("host_facts: a key that is not a platform name, dropped");
            lua_pop(L, 1);
            continue;
        }
        const std::string platform = lua_tostring(L, -2);
        const std::string where = "host_facts." + platform;
        if (lua_type(L, -1) != LUA_TTABLE) {
            warnings.push_back(where + ": not a list of paths, dropped");
            lua_pop(L, 1);
            continue;
        }
        auto& paths = facts[platform];
        const auto count = static_cast<lua_Integer>(lua_rawlen(L, -1));
        for (lua_Integer i = 1; i <= count; ++i) {
            lua_rawgeti(L, -1, i);
            const std::string at = where + "[" + std::to_string(i) + "]";
            if (lua_type(L, -1) != LUA_TSTRING) {
                warnings.push_back(at + ": not a string, dropped");
            } else if (std::string path = lua_tostring(L, -1); !is_absolute_host_path(path)) {
                warnings.push_back(at + ": not an absolute path, dropped");
            } else if (std::ranges::find(paths, path) == paths.end()) {
                paths.push_back(std::move(path));
            }
            lua_pop(L, 1);
        }
        if (paths.empty()) facts.erase(platform);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return facts;
}

// ---- hook_access: what a package's hooks need beyond their own places (libxpkg 0.0.80) ----
//
// `hook_access = { "user" }`. Of two words; another one is dropped with a
// warning, and the hooks are then held as if it were not there.
std::vector<std::string> get_hook_access(lua_State* L, int idx, std::vector<std::string>& warnings) {
    std::vector<std::string> access;
    lua_getfield(L, idx, "hook_access");
    if (const int type = lua_type(L, -1); type != LUA_TTABLE) {
        if (type != LUA_TNIL) warnings.push_back("hook_access: not a list, dropped");
        lua_pop(L, 1);
        return access;
    }
    const auto count = static_cast<lua_Integer>(lua_rawlen(L, -1));
    for (lua_Integer i = 1; i <= count; ++i) {
        lua_rawgeti(L, -1, i);
        const std::string word = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "";
        if (word != "user" && word != "system")
            warnings.push_back("hook_access[" + std::to_string(i) + "]: neither \"user\" nor \"system\", dropped");
        else if (std::ranges::find(access, word) == access.end())
            access.push_back(word);
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return access;
}

// ---- runs, presents: commands a package declares (libxpkg 0.0.70) ----
//
// `runs = { <format> = { program = "<a program of the package>", command = { ... } } }`
// and `presents = { <name> = { ... } }`. A format is a lower-case name (`ok`,
// `jar`, `linux-x86_64`); `native` is the host's own and is never declared. A
// word of `command` may hold only the placeholders of its table. What does not
// fit is dropped with a warning: a command the host cannot read whole is not one
// it may run.
bool is_format_name(std::string_view s) {
    if (s.empty() || !(s[0] >= 'a' && s[0] <= 'z')) return false;
    return std::ranges::all_of(s, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    });
}

bool placeholders_allowed(std::string_view word, std::span<const std::string_view> allowed) {
    for (std::size_t at = word.find("${"); at != std::string_view::npos; at = word.find("${", at + 2)) {
        const auto end = word.find('}', at);
        if (end == std::string_view::npos) return false;
        const auto name = word.substr(at, end - at + 1);
        if (std::ranges::find(allowed, name) == allowed.end()) return false;
    }
    return true;
}

std::map<std::string, CommandTemplate>
get_command_templates(lua_State* L, int idx, const char* field,
                      std::span<const std::string_view> allowed,
                      const std::vector<std::string>& programs,
                      std::vector<std::string>& warnings) {
    std::map<std::string, CommandTemplate> out;
    const std::string table = field;
    lua_getfield(L, idx, field);
    const int type = lua_type(L, -1);
    if (type != LUA_TTABLE) {
        if (type != LUA_TNIL) warnings.push_back(table + ": not a table, dropped");
        lua_pop(L, 1);
        return out;
    }
    lua_pushnil(L);
    while (lua_next(L, -2)) {
        if (lua_type(L, -2) != LUA_TSTRING) {
            warnings.push_back(table + ": a key that is not a name, dropped");
            lua_pop(L, 1);
            continue;
        }
        const std::string key = lua_tostring(L, -2);
        const std::string where = table + "." + key;
        if (!is_format_name(key) || (table == "runs" && key == "native")) {
            warnings.push_back(where + ": not a name this table takes, dropped");
            lua_pop(L, 1);
            continue;
        }
        if (lua_type(L, -1) != LUA_TTABLE) {
            warnings.push_back(where + ": not a table { program, command }, dropped");
            lua_pop(L, 1);
            continue;
        }
        CommandTemplate t;
        lua_getfield(L, -1, "program");
        if (lua_type(L, -1) == LUA_TSTRING) t.program = lua_tostring(L, -1);
        lua_pop(L, 1);
        bool ok = !t.program.empty() && std::ranges::find(programs, t.program) != programs.end();
        if (!ok) warnings.push_back(where + ".program: not one of package.programs, dropped");
        lua_getfield(L, -1, "command");
        if (ok && lua_type(L, -1) == LUA_TTABLE) {
            const auto count = static_cast<lua_Integer>(lua_rawlen(L, -1));
            for (lua_Integer i = 1; i <= count; ++i) {
                lua_rawgeti(L, -1, i);
                if (lua_type(L, -1) != LUA_TSTRING) ok = false;
                else t.command.emplace_back(lua_tostring(L, -1));
                lua_pop(L, 1);
            }
            if (!ok) warnings.push_back(where + ".command: a word that is not a string, dropped");
            else if (t.command.empty()) { ok = false; warnings.push_back(where + ".command: empty, dropped"); }
            else if (!std::ranges::all_of(t.command, [&](const std::string& w) { return placeholders_allowed(w, allowed); })) {
                ok = false;
                warnings.push_back(where + ".command: a placeholder this table does not give, dropped");
            }
        } else if (ok) {
            ok = false;
            warnings.push_back(where + ".command: not a list of words, dropped");
        }
        lua_pop(L, 1);
        if (ok) out.emplace(key, std::move(t));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    return out;
}

PackageType parse_type(const std::string& s) {
    if (s == "script")   return PackageType::Script;
    if (s == "template") return PackageType::Template;
    if (s == "config")   return PackageType::Config;
    if (s == "subos")    return PackageType::Subos;
    return PackageType::Package;
}

PackageStatus parse_status(const std::string& s) {
    if (s == "stable")     return PackageStatus::Stable;
    if (s == "deprecated") return PackageStatus::Deprecated;
    return PackageStatus::Dev;
}

// What a `deps` table states (libxpkg 0.0.73): the runtime and build lists, and how the
// items written as tables are bound. The shapes are the platform's and the entry's alike:
//   deps = { "a", "b" }                            both lists (the legacy form)
//   deps = { runtime = {...}, build = {...} }      split; a list not written is not stated
//   deps = { "a", build = {...} }                  split, the array part runtime
//   deps = { runner = "<name>[@<constraint>]" }    beside any of these, or alone: what starts the programs (0.0.81)
// An item is a string, or a table `{ "<name>[@<constraint>]", bind = "bound" | "follow" }`.
struct DepsRead {
    bool runtime_stated = false;
    bool build_stated = false;
    std::vector<std::string> runtime;
    std::vector<std::string> build;
    DepBinds binds;
    std::string runner;
};

DepsRead read_deps(lua_State* L, int deps_idx) {
    DepsRead out;
    out.runner = get_str(L, deps_idx, "runner");
    // The items of the list at `idx`; table items add their word to `binds`.
    const auto items = [&](int idx, std::unordered_map<std::string, std::string>& binds) {
        std::vector<std::string> list;
        if (lua_type(L, idx) != LUA_TTABLE) return list;
        const int len = static_cast<int>(lua_rawlen(L, idx));
        for (int i = 1; i <= len; ++i) {
            lua_rawgeti(L, idx, i);
            if (lua_type(L, -1) == LUA_TSTRING) {
                list.push_back(lua_tostring(L, -1));
            } else if (lua_type(L, -1) == LUA_TTABLE) {
                lua_rawgeti(L, -1, 1);
                if (lua_type(L, -1) == LUA_TSTRING) {
                    std::string text = lua_tostring(L, -1);
                    lua_getfield(L, -2, "bind");
                    binds[text] = lua_type(L, -1) == LUA_TSTRING ? lua_tostring(L, -1) : "bound";
                    lua_pop(L, 1);
                    list.push_back(std::move(text));
                }
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
        }
        return list;
    };
    const int len = static_cast<int>(lua_rawlen(L, deps_idx));
    lua_getfield(L, deps_idx, "runtime");
    const bool has_runtime = lua_type(L, -1) == LUA_TTABLE;
    auto runtime = items(lua_gettop(L), out.binds.runtime);
    lua_pop(L, 1);
    lua_getfield(L, deps_idx, "build");
    const bool has_build = lua_type(L, -1) == LUA_TTABLE;
    auto build = items(lua_gettop(L), out.binds.build);
    lua_pop(L, 1);
    if (!has_runtime && !has_build) {
        if (len == 0 && !out.runner.empty()) return out;   // the runner alone: the lists are not stated
        // Array only: the legacy fan-out, every item in both.
        auto both = items(deps_idx, out.binds.runtime);
        out.runtime = both;
        out.build = std::move(both);
        out.runtime_stated = out.build_stated = true;
        return out;
    }
    // A list beside `build = {...}` can only be the runtime deps, written positionally.
    if (len > 0)
        for (auto& dep : items(deps_idx, out.binds.runtime))
            if (std::ranges::find(runtime, dep) == runtime.end()) runtime.push_back(std::move(dep));
    out.runtime_stated = has_runtime || len > 0;
    out.build_stated = has_build;
    out.runtime = std::move(runtime);
    out.build = std::move(build);
    return out;
}

// A platform that inherits another holds what it does not declare itself:
// the versions it lacks, and its deps, exports and source when it has none.
// The chain is followed (ubuntu -> debian -> linux); a cycle or an unknown
// platform ends it. Done once, here, so every reader of `entries` sees the
// platform the client looks up as complete.
void resolve_inheritance(PlatformMatrix& xpm) {
    for (auto& [platform, first] : xpm.inherits) {
        std::unordered_set<std::string> seen{platform};
        for (auto parent = first; !parent.empty() && seen.insert(parent).second;) {
            // Copied before inserting: an insertion may rehash the map.
            if (auto from = xpm.entries.find(parent); from != xpm.entries.end()) {
                auto versions = from->second;
                auto& own = xpm.entries[platform];
                for (auto& [version, resource] : versions)
                    own.try_emplace(version, std::move(resource));
            }
            auto inherit = [&](auto& field) {
                if (auto from = field.find(parent);
                        from != field.end() && !field.contains(platform)) {
                    auto value = from->second;
                    field.emplace(platform, std::move(value));
                }
            };
            inherit(xpm.deps);
            inherit(xpm.runtime_deps);
            inherit(xpm.build_deps);
            inherit(xpm.runner_deps);
            inherit(xpm.dep_binds);
            inherit(xpm.exports);
            inherit(xpm.platform_sources);
            inherit(xpm.platform_source_mirrors);
            inherit(xpm.platform_strip);
            auto next = xpm.inherits.find(parent);
            parent = next == xpm.inherits.end() ? std::string{} : next->second;
        }
    }
}

// Parse xpm platform matrix from the package table at idx; what it drops is
// added to `warnings`.
PlatformMatrix parse_xpm(lua_State* L, int pkg_idx, std::vector<std::string>& warnings) {
    PlatformMatrix xpm;
    lua_getfield(L, pkg_idx, "xpm");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        return xpm;
    }

    // Iterate platforms
    int xpm_idx = lua_gettop(L);

    // `source` is additive metadata: it supplies a default resource origin
    // without changing the existing platform/version matrix.
    xpm.source = get_str(L, xpm_idx, "source");
    if (xpm.source.empty()) {
        xpm.source_mirrors = get_str_map(L, xpm_idx, "source");
        if (auto it = xpm.source_mirrors.find("GLOBAL");
                it != xpm.source_mirrors.end())
            xpm.source = it->second;
        else if (!xpm.source_mirrors.empty())
            xpm.source = xpm.source_mirrors.begin()->second;
    }

    lua_pushnil(L);
    while (lua_next(L, xpm_idx)) {
        // key = platform name (at -2), value = version table (at -1)
        std::string platform;
        if (lua_type(L, -2) == LUA_TSTRING)
            platform = lua_tostring(L, -2);

        if (!platform.empty() && platform != "source"
                && lua_type(L, -1) == LUA_TTABLE) {
            int plat_idx = lua_gettop(L);

            if (const int strip = get_strip(L, plat_idx); strip >= 0) {
                xpm.platform_strip[platform] = strip;
            } else if (strip == -2) {
                warnings.push_back("xpm." + platform + ".strip: not a whole number of path components (0 to 64), ignored");
            }

            auto platform_source = get_str(L, plat_idx, "source");
            if (!platform_source.empty()) {
                xpm.platform_sources[platform] = std::move(platform_source);
            } else {
                auto mirrors = get_str_map(L, plat_idx, "source");
                if (!mirrors.empty()) {
                    if (auto it = mirrors.find("GLOBAL"); it != mirrors.end())
                        xpm.platform_sources[platform] = it->second;
                    else
                        xpm.platform_sources[platform] = mirrors.begin()->second;
                    xpm.platform_source_mirrors[platform] = std::move(mirrors);
                }
            }

            // Parse deps (read_deps: the shapes, and the items written as tables).
            // `xpm.deps[platform]` is the union (runtime ∪ build), so legacy
            // consumers reading `deps` keep working.
            lua_getfield(L, plat_idx, "deps");
            if (lua_type(L, -1) == LUA_TTABLE) {
                auto read = read_deps(L, lua_gettop(L));
                if (!read.runner.empty()) xpm.runner_deps[platform] = read.runner;
                xpm.runtime_deps[platform] = read.runtime;
                xpm.build_deps[platform]   = read.build;
                std::vector<std::string> uni = read.runtime;
                for (auto& d : read.build)
                    if (std::ranges::find(uni, d) == uni.end()) uni.push_back(d);
                xpm.deps[platform] = std::move(uni);
                if (!read.binds.runtime.empty() || !read.binds.build.empty())
                    xpm.dep_binds[platform] = std::move(read.binds);
            }
            lua_pop(L, 1);  // pop deps field

            // The strings of the list at `idx` (the exports block's directories).
            auto parse_string_array = [&](int idx) -> std::vector<std::string> {
                std::vector<std::string> out;
                if (lua_type(L, idx) != LUA_TTABLE) return out;
                int len = static_cast<int>(lua_rawlen(L, idx));
                for (int i = 1; i <= len; ++i) {
                    lua_rawgeti(L, idx, i);
                    if (lua_type(L, -1) == LUA_TSTRING)
                        out.push_back(lua_tostring(L, -1));
                    lua_pop(L, 1);
                }
                return out;
            };

            // Inheritance: `inherits = "linux"`, or the V1 spelling
            // `macosx = { ref = "linux" }` (xpackage V1 spec, "platform
            // reference"). A platform-level `ref` names a platform, never a
            // version; before 0.0.64 it became a version named "ref" whose
            // url was "linux" (luban-fonts on macOS and Windows, 2026-10-16).
            lua_getfield(L, plat_idx, "inherits");
            if (lua_type(L, -1) == LUA_TSTRING) {
                xpm.inherits[platform] = lua_tostring(L, -1);
            }
            lua_pop(L, 1);  // pop inherits field
            if (!xpm.inherits.contains(platform)) {
                lua_getfield(L, plat_idx, "ref");
                if (lua_type(L, -1) == LUA_TSTRING)
                    xpm.inherits[platform] = lua_tostring(L, -1);
                lua_pop(L, 1);  // pop ref field
            }

            // Parse exports block. Schema (all sub-fields optional):
            //   exports = {
            //       runtime = {
            //           loader  = "lib64/ld-linux-x86-64.so.2",  -- libc only
            //           libdirs = { "lib64", "lib" },            -- non-default only;
            //                                                    -- {} exports none
            //           abi     = "linux-x86_64-glibc",          -- multi-libc only
            //           host_libdirs = { "lib" },                -- served by name
            //       },
            //   }
            // Absence of `exports` (or any sub-field) means "use the default
            // convention" — no export declared, predicate falls through.
            lua_getfield(L, plat_idx, "exports");
            if (lua_type(L, -1) == LUA_TTABLE) {
                int exports_idx = lua_gettop(L);
                ExportsBlock block;

                lua_getfield(L, exports_idx, "runtime");
                if (lua_type(L, -1) == LUA_TTABLE) {
                    int rt_idx = lua_gettop(L);
                    lua_getfield(L, rt_idx, "loader");
                    if (lua_type(L, -1) == LUA_TSTRING)
                        block.runtime.loader = lua_tostring(L, -1);
                    lua_pop(L, 1);

                    lua_getfield(L, rt_idx, "libdirs");
                    if (lua_type(L, -1) == LUA_TTABLE) {
                        block.runtime.libdirs = parse_string_array(lua_gettop(L));
                        block.runtime.libdirs_declared = true;
                    }
                    lua_pop(L, 1);

                    lua_getfield(L, rt_idx, "abi");
                    if (lua_type(L, -1) == LUA_TSTRING)
                        block.runtime.abi = lua_tostring(L, -1);
                    lua_pop(L, 1);

                    lua_getfield(L, rt_idx, "host_libdirs");
                    if (lua_type(L, -1) == LUA_TTABLE)
                        block.runtime.host_libdirs = parse_string_array(lua_gettop(L));
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);  // pop runtime sub-table

                xpm.exports[platform] = std::move(block);
            }
            lua_pop(L, 1);  // pop exports field

            // Iterate version entries
            lua_pushnil(L);
            while (lua_next(L, plat_idx)) {
                // key = version string (at -2), value = resource (at -1)
                std::string version;
                if (lua_type(L, -2) == LUA_TSTRING)
                    version = lua_tostring(L, -2);

                // Skip non-version keys. `exports` is a platform-level table
                // (parsed above) that would otherwise leak in as a bogus
                // version entry; `deps`/`inherits` likewise.
                if (!version.empty() && version != "deps"
                        && version != "inherits" && version != "ref"
                        && version != "exports" && version != "source"
                        && version != "strip") {
                    PlatformResource res;
                    if (lua_type(L, -1) == LUA_TTABLE) {
                        int res_idx = lua_gettop(L);
                        res.url    = get_str(L, res_idx, "url");
                        if (is_list(L, res_idx, "url"))
                            warnings.push_back("xpm." + platform + "." + version
                                + ".url: a list, not an address or one for each region ({ GLOBAL = .., CN = .. }), dropped");
                        if (res.url.empty()) {
                            res.mirrors = get_str_map(L, res_idx, "url");
                            if (auto it = res.mirrors.find("GLOBAL"); it != res.mirrors.end())
                                res.url = it->second;
                            else if (!res.mirrors.empty())
                                res.url = res.mirrors.begin()->second;
                        }
                        res.sha256 = get_str(L, res_idx, "sha256");
                        res.ref    = get_str(L, res_idx, "ref");
                        // `["1.3.11"] = { ref = "1.3.11" }` names no other
                        // version: the entry is itself, with what is beside
                        // the ref (here nothing -- its hooks make the
                        // payload). Read as an alias it was a ref cycle,
                        // which clients before spec 3 skipped with a warn.
                        if (res.ref == version) res.ref.clear();
                        res.revision = get_nonneg_int(L, res_idx, "revision");
                        res.floor = std::min(get_nonneg_int(L, res_idx, "floor"), res.revision);
                        res.min_client = get_str(L, res_idx, "min_client");
                        // `deps` on the entry (0.0.73): by field it replaces the platform's.
                        lua_getfield(L, res_idx, "deps");
                        if (lua_type(L, -1) == LUA_TTABLE) {
                            auto read = read_deps(L, lua_gettop(L));
                            res.deps_written = true;
                            res.runtime_deps_stated = read.runtime_stated;
                            res.build_deps_stated = read.build_stated;
                            res.runtime_deps = std::move(read.runtime);
                            res.build_deps = std::move(read.build);
                            res.dep_binds = std::move(read.binds);
                            res.runner_dep = std::move(read.runner);
                        }
                        lua_pop(L, 1);
                        res.strip = get_strip(L, res_idx);
                        if (res.strip == -2) {
                            res.strip = -1;
                            warnings.push_back("xpm." + platform + "." + version
                                + ".strip: not a whole number of path components (0 to 64), ignored");
                        }

                        // ---- V2 multi-arch shapes ----
                        // Scheme C / res: `sha256` is a per-arch TABLE rather
                        // than a string (get_str returned "" for a table).
                        res.sha256_by_arch = get_str_map(L, res_idx, "sha256");
                        // Re-key the per-arch sha256 map to canonical arch names.
                        if (!res.sha256_by_arch.empty()) {
                            std::unordered_map<std::string, std::string> canon;
                            for (auto& [k, v] : res.sha256_by_arch)
                                canon[normalize_arch(k)] = v;
                            res.sha256_by_arch = std::move(canon);
                        }
                        // Optional ${arch_alias} mapping (canonical -> upstream token).
                        {
                            auto alias = get_str_map(L, res_idx, "arch_alias");
                            for (auto& [k, v] : alias)
                                res.arch_alias[normalize_arch(k)] = v;
                        }
                        res.is_res = get_bool(L, res_idx, "res");

                        // Scheme B: per-arch resource map. Detected when the
                        // entry carries no single-arch url/ref/sha256 and no
                        // template/res markers, but has arch-named subtables.
                        if (res.url.empty() && res.ref.empty() && res.sha256.empty()
                                && res.sha256_by_arch.empty() && !res.is_res) {
                            lua_pushnil(L);
                            while (lua_next(L, res_idx)) {
                                if (lua_type(L, -2) == LUA_TSTRING
                                        && lua_type(L, -1) == LUA_TTABLE) {
                                    std::string canon = normalize_arch(lua_tostring(L, -2));
                                    if (find_arch(canon) != nullptr) {
                                        int arch_idx = lua_gettop(L);
                                        ArchResource ar;
                                        ar.url = get_str(L, arch_idx, "url");
                                        if (ar.url.empty()) {
                                            ar.mirrors = get_str_map(L, arch_idx, "url");
                                            if (auto it = ar.mirrors.find("GLOBAL");
                                                    it != ar.mirrors.end())
                                                ar.url = it->second;
                                            else if (!ar.mirrors.empty())
                                                ar.url = ar.mirrors.begin()->second;
                                        }
                                        ar.sha256 = get_str(L, arch_idx, "sha256");
                                        res.archs[canon] = std::move(ar);
                                    }
                                }
                                lua_pop(L, 1);  // pop value, keep key for next()
                            }
                        }
                    } else if (lua_type(L, -1) == LUA_TSTRING) {
                        // e.g. "XLINGS_RES" — treat as url placeholder
                        res.url = lua_tostring(L, -1);
                    }
                    xpm.entries[platform][version] = std::move(res);
                }
                lua_pop(L, 1);  // pop value, keep key for next()
            }
        }
        lua_pop(L, 1);  // pop platform value, keep platform key for next()
    }

    lua_pop(L, 1);  // pop xpm table
    resolve_inheritance(xpm);
    return xpm;
}

// Register a build sandbox: provides real filesystem operations needed by
// pkgindex-build.lua scripts (os.scriptdir, os.files, os.cd, os.execv,
// io.readfile, io.writefile, path.join, path.basename, cprint).
void register_build_sandbox(lua_State* L, const fs::path& script_dir) {
    // Set os.scriptdir to return the actual script directory
    lua_pushstring(L, script_dir.string().c_str());
    lua_setglobal(L, "__xpkg_scriptdir__");
    luaL_dostring(L,
        "os.scriptdir = function() return __xpkg_scriptdir__ end\n"
    );

    // Real path module
    luaL_dostring(L,
        "path = path or {}\n"
        "path.join = function(...)\n"
        "  local parts = {}\n"
        "  for i = 1, select('#', ...) do\n"
        "    local v = select(i, ...)\n"
        "    if v ~= nil then parts[#parts+1] = tostring(v) end\n"
        "  end\n"
        "  return table.concat(parts, '/')\n"
        "end\n"
        "path.filename = function(p) return type(p)=='string' and (p:match('[^/\\\\]+$') or p) or '' end\n"
        "path.directory = function(p) return type(p)=='string' and (p:match('(.*)[/\\\\]') or '.') or '.' end\n"
        "path.basename = function(p)\n"
        "  if type(p) ~= 'string' then return '' end\n"
        "  local name = p:match('[^/\\\\]+$') or p\n"
        "  return name:match('(.+)%.[^.]+$') or name\n"
        "end\n"
    );

    // Register C++ implementations of os.files / os.isdir on the os table
    lua_getglobal(L, "os");

    // os.execute: the one way a command line reaches the shell (libxpkg#52),
    // in place of the C library's system().
    lua_pushlightuserdata(L, nullptr);
    lua_pushcclosure(L, shell::lua_execute, 1);
    lua_setfield(L, -2, "execute");

    // os.files(pattern) -> table of file paths (recursive)
    // Implemented in C++ via std::filesystem — fully cross-platform.
    lua_pushcfunction(L, [](lua_State* L) -> int {
        const char* pat = lua_tostring(L, 1);
        lua_newtable(L);
        if (!pat) return 1;

        std::string pattern(pat);
        // Extract base directory (everything before last '/' or '\')
        std::string dirStr = ".";
        auto slash = pattern.rfind('/');
        auto bslash = pattern.rfind('\\');
        if (slash == std::string::npos) slash = bslash;
        else if (bslash != std::string::npos && bslash > slash) slash = bslash;
        if (slash != std::string::npos) dirStr = pattern.substr(0, slash);

        // Extract extension filter (e.g. "*.lua" -> ".lua")
        std::string extFilter;
        auto dot = pattern.rfind('.');
        if (dot != std::string::npos && (slash == std::string::npos || dot > slash)) {
            extFilter = pattern.substr(dot);  // includes the dot
        }

        std::error_code ec;
        fs::path base(dirStr);
        if (!fs::is_directory(base, ec)) return 1;

        int idx = 1;
        for (auto& entry : fs::recursive_directory_iterator(
                base, fs::directory_options::skip_permission_denied, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            auto& p = entry.path();
            if (!extFilter.empty() && p.extension().string() != extFilter) continue;
            // Use generic_string() for consistent '/' separators across platforms
            lua_pushstring(L, p.generic_string().c_str());
            lua_rawseti(L, -2, idx++);
        }
        return 1;
    });
    lua_setfield(L, -2, "files");

    // os.isdir(path) -> bool
    lua_pushcfunction(L, [](lua_State* L) -> int {
        const char* p = lua_tostring(L, 1);
        if (!p) { lua_pushboolean(L, 0); return 1; }
        std::error_code ec;
        lua_pushboolean(L, fs::is_directory(fs::path(p), ec) ? 1 : 0);
        return 1;
    });
    lua_setfield(L, -2, "isdir");

    lua_pop(L, 1);  // pop os table

    // os.cd and os.execv are no-ops in the build sandbox.
    // Git reset (clean + checkout) is handled by C++ in run_pkgindex_build()
    // BEFORE the Lua script runs, so the script only needs to do file I/O.
    luaL_dostring(L,
        "os.cd = function(dir) end\n"
        "os.execv = function(cmd, args) end\n"
    );

    // Real io.readfile / io.writefile
    luaL_dostring(L,
        "io.readfile = function(filepath)\n"
        "  local f = io.open(filepath, 'r')\n"
        "  if not f then return '' end\n"
        "  local content = f:read('*a')\n"
        "  f:close()\n"
        "  return content\n"
        "end\n"
        "io.writefile = function(filepath, content)\n"
        "  local f = io.open(filepath, 'w')\n"
        "  if not f then return end\n"
        "  f:write(content)\n"
        "  f:close()\n"
        "end\n"
    );

    // cprint stub (just print)
    luaL_dostring(L,
        "cprint = function(...)\n"
        "  local args = {...}\n"
        "  local fmt = args[1] or ''\n"
        "  -- strip color markers ${...}\n"
        "  fmt = fmt:gsub('%${.-}', '')\n"
        "  if #args > 1 then\n"
        "    print(string.format(fmt, table.unpack(args, 2)))\n"
        "  else\n"
        "    print(fmt)\n"
        "  end\n"
        "end\n"
    );

    // string.endswith
    luaL_dostring(L,
        "function string:endswith(suffix)\n"
        "  return suffix == '' or self:sub(-#suffix) == suffix\n"
        "end\n"
    );
}

// Run pkgindex-build.lua's install() function to generate complete package files.
// Returns true if a build script was found and executed successfully.
// io.write / print that forward to a BuildOutput held as the closure's upvalue.
// The BuildOutput outlives the Lua state (run_pkgindex_build owns both).
int build_output_write_(lua_State* L) {
    auto* out = static_cast<const BuildOutput*>(
        lua_touserdata(L, lua_upvalueindex(1)));
    const int n = lua_gettop(L);
    for (int i = 1; i <= n; ++i) {
        std::size_t len = 0;
        const char* text = luaL_tolstring(L, i, &len);
        if (out && text) (*out)(std::string_view(text, static_cast<std::size_t>(len)));
        lua_pop(L, 1);
    }
    return 0;
}

int build_output_print_(lua_State* L) {
    auto* out = static_cast<const BuildOutput*>(
        lua_touserdata(L, lua_upvalueindex(1)));
    const int n = lua_gettop(L);
    std::string line;
    for (int i = 1; i <= n; ++i) {
        std::size_t len = 0;
        const char* text = luaL_tolstring(L, i, &len);
        if (i > 1) line += '\t';
        if (text) line.append(text, static_cast<std::size_t>(len));
        lua_pop(L, 1);
    }
    line += '\n';
    if (out) (*out)(line);
    return 0;
}

// ---- An index's declarations (index-compat.json) ----

std::string slurp(const fs::path& file, bool& ok) {
    std::ifstream in(file, std::ios::binary);
    ok = static_cast<bool>(in);
    std::ostringstream ss;
    if (ok) ss << in.rdbuf();
    return std::move(ss).str();
}

// recipes.template of an index-compat.json's text, read with the json module
// of the stdlib: the name, "" when absent, or an error.
std::expected<std::string, std::string> template_name(const std::string& text) {
    lua_State* L = luaL_newstate();
    if (!L) return std::unexpected("failed to create lua state");
    luaL_openlibs(L);
    std::expected<std::string, std::string> result = std::string{};
    if (luaL_loadstring(L, std::string(detail::json_lua).c_str()) != LUA_OK
            || lua_pcall(L, 0, 1, 0) != LUA_OK) {
        result = std::unexpected(std::string("the json module: ") + lua_tostring(L, -1));
    } else {
        lua_getfield(L, -1, "decode");
        lua_pushlstring(L, text.data(), text.size());
        if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
            result = std::unexpected(std::string("not JSON: ") + (lua_tostring(L, -1) ? lua_tostring(L, -1) : "?"));
        } else if (lua_type(L, -1) == LUA_TTABLE) {
            lua_getfield(L, -1, "recipes");
            if (lua_type(L, -1) == LUA_TTABLE) {
                lua_getfield(L, -1, "template");
                if (lua_type(L, -1) == LUA_TSTRING) result = std::string(lua_tostring(L, -1));
                else if (lua_type(L, -1) != LUA_TNIL) result = std::unexpected("recipes.template is not a string");
            } else if (lua_type(L, -1) != LUA_TNIL) {
                result = std::unexpected("recipes is not an object");
            }
        }
    }
    lua_close(L);
    return result;
}

std::expected<IndexDeclarations, std::string> read_declarations(const fs::path& root) {
    IndexDeclarations d{ .root = root };
    const auto file = root / "index-compat.json";
    std::error_code ec;
    if (!fs::exists(file, ec)) return d;
    bool ok = false;
    const auto text = slurp(file, ok);
    if (!ok) return std::unexpected(file.string() + ": cannot be read");
    auto name = template_name(text);
    if (!name) return std::unexpected(file.string() + ": " + name.error());
    if (name->empty()) return d;
    const fs::path relative(*name);
    // A file of the index, named from its root.
    bool escapes = relative.is_absolute();
    for (const auto& part : relative) if (part == "..") escapes = true;
    if (escapes) return std::unexpected(file.string() + ": recipes.template names " + *name + ", which is not a file of the index");
    if (!fs::is_regular_file(root / relative, ec))
        return std::unexpected(file.string() + ": recipes.template names " + *name + ", which does not exist");
    d.recipe_template = root / relative;
    return d;
}

// Parsed once per content: an index build reads it for every recipe. The key
// is the file's text, not its time -- two writes within one tick of the
// clock have the same time.
std::expected<IndexDeclarations, std::string> cached_declarations(const fs::path& root) {
    static std::mutex mutex;
    static std::map<fs::path, std::pair<std::string, std::expected<IndexDeclarations, std::string>>> cache;
    const auto file = root / "index-compat.json";
    bool ok = false;
    std::string text = slurp(file, ok);
    if (!ok) text = "\x01(absent)";   // no file at all: never equal to a file's text
    std::scoped_lock lock(mutex);
    if (auto it = cache.find(root); it != cache.end() && it->second.first == text) {
        // A template the cache named may have gone since.
        const auto& d = it->second.second;
        std::error_code ec;
        if (!d || d->recipe_template.empty() || fs::is_regular_file(d->recipe_template, ec)) return d;
    }
    auto read = read_declarations(root);
    cache.insert_or_assign(root, std::pair{ std::move(text), read });
    return read;
}

// The index a recipe file is in, or nothing: <root>/pkgs/<letter>/<file>.lua.
std::optional<fs::path> index_of(const fs::path& recipe) {
    const auto pkgs = recipe.parent_path().parent_path();
    if (pkgs.filename() != "pkgs") return std::nullopt;
    return pkgs.parent_path();
}

// The template to run after `recipe`, or an empty path.
std::expected<fs::path, std::string> template_for(const fs::path& recipe) {
    const auto root = index_of(recipe);
    if (!root) return fs::path{};
    auto d = cached_declarations(*root);
    if (!d) return std::unexpected(d.error());
    return d->recipe_template;
}

// ---- The top level of a recipe of spec "3", where its package table is read ----
//
// The loader reads every recipe with stubs for the compatibility layer's
// names (register_loader_sandbox), so a recipe's top level never fails here.
// For a recipe of spec "3" that is not enough: its top level runs in the
// environment it is installed with (spec3.lua), where those names do not exist
// and a module function that is not pure may not be called. So it runs once
// more, in that environment, with the modules as stubs that raise when called
// -- path, json and base64 are the real ones -- and index libs read as they are
// imported. What fails there is a load error of the recipe: the same answer
// search, an index build and an install get.
std::optional<std::string> check_spec3_top_level(const fs::path& pkg_path, const fs::path& recipe_template,
                                                  const fs::path& host_index) {
    lua_State* L = luaL_newstate();
    if (!L) return "failed to create lua state";
    luaL_openlibs(L);
    std::optional<std::string> problem;
    auto run = [&](std::string_view source, const char* what, int results) -> bool {
        if (luaL_loadstring(L, std::string(source).c_str()) != LUA_OK
                || lua_pcall(L, 0, results, 0) != LUA_OK) {
            problem = std::string(what) + ": " + (lua_tostring(L, -1) ? lua_tostring(L, -1) : "error");
            return false;
        }
        return true;
    };
    lua_newtable(L);
    lua_setglobal(L, "_LIBXPKG_MODULES");
    struct Pure { const char* name; std::string_view source; };
    const Pure pure[] = {
        {"path", detail::path_lua}, {"json", detail::json_lua}, {"base64", detail::base64_lua},
    };
    for (const auto& m : pure) {
        if (!run(m.source, m.name, 1)) break;
        lua_getglobal(L, "_LIBXPKG_MODULES");
        lua_insert(L, -2);
        lua_setfield(L, -2, m.name);
        lua_pop(L, 1);
    }
    if (!problem && run(detail::manifest_lua, "the interface manifest", 1)) {
        lua_setglobal(L, "_LIBXPKG_MANIFEST");
        run(R"__LUA__(
            for _, m in ipairs(_LIBXPKG_MANIFEST.modules) do
                if not _LIBXPKG_MODULES[m.name] then
                    local stub = {}
                    for _, row in ipairs(m.entries) do
                        local qualified = m.name .. "." .. row[1]
                        stub[row[1]] = function()
                            error(qualified .. ' is called at the top level of a recipe of spec "3"; '
                                .. "the top level holds the package table, imports and function "
                                .. "definitions -- call it from a hook", 2)
                        end
                    end
                    _LIBXPKG_MODULES[m.name] = stub
                end
            end
        )__LUA__", "the module stubs", 0);
    }
    if (!problem) run(detail::spec3_lua, "the spec 3 environment", 0);
    if (!problem) {
        // Index libs are read from the recipe's index (pkgs/<letter>/<file>),
        // three levels up the absolute path (a relative one has no parent there);
        // a recipe in no index with libs reads the host's (host_index), as the
        // executor's top level does.
        std::error_code ec;
        const auto absolute = fs::absolute(pkg_path, ec).lexically_normal();
        auto index = (ec ? pkg_path : absolute).parent_path().parent_path().parent_path();
        ec.clear();
        if (!fs::is_directory(index / "libs", ec)) {
            index = host_index;
            ec.clear();
        }
        if (!index.empty() && fs::is_directory(index / "libs", ec)) {
            lua_pushstring(L, index.string().c_str());
            lua_setglobal(L, "_PKGINDEX_DIR");
        }
        lua_getglobal(L, "_LIBXPKG_SPEC3_ENV");
        if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
            problem = lua_tostring(L, -1);
        } else if (luaL_loadfilex(L, pkg_path.string().c_str(), "t") != LUA_OK) {
            problem = lua_tostring(L, -1);
        } else {
            lua_pushvalue(L, -2);
            lua_setupvalue(L, -2, 1);  // the chunk's _ENV
            if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
                problem = lua_tostring(L, -1);
            } else if (!recipe_template.empty()) {
                // The index's template, in the same environment (§9.8).
                if (luaL_loadfilex(L, recipe_template.string().c_str(), "t") != LUA_OK) {
                    problem = lua_tostring(L, -1);
                } else {
                    lua_pushvalue(L, -2);
                    lua_setupvalue(L, -2, 1);
                    if (lua_pcall(L, 0, 0, 0) != LUA_OK) problem = lua_tostring(L, -1);
                }
            }
        }
    }
    lua_close(L);
    return problem;
}

// An index that declares its recipe template is read with it (template_for),
// so its build script -- which appended the template to every file -- does
// not run. Files an earlier build rewrote are restored, as before each build.
void restore_pkgs(const fs::path& repo_dir) {
    if (fs::exists(repo_dir / ".git")) {
        shell::run("git -C \"" + repo_dir.string() + "\" checkout -- pkgs/",
                   { shell::Sink::Inherit, shell::Sink::Null });
    }
}

bool run_pkgindex_build(const fs::path& repo_dir, const BuildOutput& output) {
    auto build_script = repo_dir / "pkgindex-build.lua";
    if (!fs::exists(build_script)) return false;
    if (auto d = cached_declarations(repo_dir); d && !d->recipe_template.empty()) {
        restore_pkgs(repo_dir);
        return false;
    }

    // Reset pkgs dir via git to ensure clean state before the build script
    // modifies files. Use git -C to avoid changing working directory.
    if (fs::exists(repo_dir / ".git")) {
        shell::run("git -C \"" + repo_dir.string() + "\" checkout -- pkgs/",
                   { shell::Sink::Inherit, shell::Sink::Null });
    }

    lua_State* L = luaL_newstate();
    if (!L) return false;
    luaL_openlibs(L);

    // Register build sandbox with real filesystem operations
    register_build_sandbox(L, repo_dir);

    if (output) {
        auto* sink = const_cast<BuildOutput*>(&output);
        lua_getglobal(L, "io");
        lua_pushlightuserdata(L, sink);
        lua_pushcclosure(L, build_output_write_, 1);
        lua_setfield(L, -2, "write");
        lua_pop(L, 1);
        lua_pushlightuserdata(L, sink);
        lua_pushcclosure(L, build_output_print_, 1);
        lua_setglobal(L, "print");
    }

    // Execute the build script
    if (luaL_dofile(L, build_script.string().c_str()) != LUA_OK) {
        std::string err = lua_tostring(L, -1);
        lua_close(L);
        return false;
    }

    // Call install() function
    lua_getglobal(L, "install");
    if (lua_type(L, -1) != LUA_TFUNCTION) {
        lua_close(L);
        return false;
    }

    int rc = lua_pcall(L, 0, 1, 0);
    bool ok = (rc == LUA_OK);
    lua_close(L);
    return ok;
}

} // namespace mcpplibs::xpkg::loader_detail

export namespace mcpplibs::xpkg {


std::expected<Package, std::string>
load_package(const fs::path& pkg_path, const LoaderContext& context) {
    if (!fs::exists(pkg_path))
        return std::unexpected("file not found: " + pkg_path.string());

    lua_State* L = luaL_newstate();
    if (!L) return std::unexpected("failed to create lua state");
    luaL_openlibs(L);

    // Register loader sandbox: stubs for the compatibility layer's names
    loader_detail::register_loader_sandbox(
        L, context.platform, normalize_arch(context.arch));

    auto recipe_template = loader_detail::template_for(pkg_path);
    if (!recipe_template) {
        lua_close(L);
        return std::unexpected(recipe_template.error());
    }
    if (luaL_dofile(L, pkg_path.string().c_str()) != LUA_OK
            || (!recipe_template->empty() && luaL_dofile(L, recipe_template->string().c_str()) != LUA_OK)) {
        std::string err = lua_tostring(L, -1);
        lua_close(L);
        return std::unexpected("lua error: " + err);
    }

    lua_getglobal(L, "package");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_close(L);
        return std::unexpected("'package' global not found in " + pkg_path.string());
    }

    int pkg_idx = lua_gettop(L);
    Package p;
    p.spec        = loader_detail::get_str(L, pkg_idx, "spec");
    p.name        = loader_detail::get_str(L, pkg_idx, "name");
    p.description = loader_detail::get_str(L, pkg_idx, "description");
    p.type        = loader_detail::parse_type(
                        loader_detail::get_str(L, pkg_idx, "type"));
    p.status      = loader_detail::parse_status(
                        loader_detail::get_str(L, pkg_idx, "status"));
    p.namespace_  = loader_detail::get_str(L, pkg_idx, "namespace");
    p.homepage    = loader_detail::get_str(L, pkg_idx, "homepage");
    p.repo        = loader_detail::get_str(L, pkg_idx, "repo");
    p.docs        = loader_detail::get_str(L, pkg_idx, "docs");
    p.xvm_enable  = loader_detail::get_bool(L, pkg_idx, "xvm_enable");
    p.authors     = loader_detail::get_str_array(L, pkg_idx, "authors");
    p.maintainers = loader_detail::get_str_array(L, pkg_idx, "maintainers");
    p.licenses    = loader_detail::get_str_array(L, pkg_idx, "licenses");
    p.categories  = loader_detail::get_str_array(L, pkg_idx, "categories");
    p.keywords    = loader_detail::get_str_array(L, pkg_idx, "keywords");
    p.archs       = loader_detail::get_str_array(L, pkg_idx, "archs");
    p.programs    = loader_detail::get_str_array(L, pkg_idx, "programs");
    p.xpm         = loader_detail::parse_xpm(L, pkg_idx, p.warnings);
    p.extensions  = loader_detail::get_extensions(L, pkg_idx, p.warnings);
    p.host_facts  = loader_detail::get_host_facts(L, pkg_idx, p.warnings);
    p.hook_access = loader_detail::get_hook_access(L, pkg_idx, p.warnings);
    {
        static constexpr std::string_view kRuns[] = { "${program}", "${file}", "${argv0}" };
        static constexpr std::string_view kPresents[] = { "${program}", "${scope}" };
        p.runs     = loader_detail::get_command_templates(L, pkg_idx, "runs", kRuns, p.programs, p.warnings);
        p.presents = loader_detail::get_command_templates(L, pkg_idx, "presents", kPresents, p.programs, p.warnings);
    }

    lua_close(L);
    // An executor reads spec from the text, before the recipe runs
    // (declared_spec): a package table whose spec is not the string its text
    // declares would be run in an environment its metadata does not name.
    {
        std::ifstream in(pkg_path, std::ios::binary);
        std::ostringstream text;
        text << in.rdbuf();
        const auto declared = declared_spec(text.str()).value_or("");
        if (declared != p.spec) {
            return std::unexpected(std::format(
                "{}: package.spec is \"{}\", and its text declares {}: spec is read from the text "
                "before the recipe runs -- write it as a string in the package table (spec = \"{}\")",
                pkg_path.string(), p.spec, declared.empty() ? std::string("none") : "\"" + declared + "\"",
                p.spec));
        }
    }
    if (const auto spec = spec_number(p.spec); spec && *spec == 3) {
        if (auto problem = loader_detail::check_spec3_top_level(pkg_path, *recipe_template, context.pkgindex_dir))
            return std::unexpected("lua error: " + *problem);
    }
    return p;
}

std::expected<IndexDeclarations, std::string> index_declarations(const fs::path& root) {
    return loader_detail::cached_declarations(root);
}

std::expected<IndexDeclarations, std::string> recipe_index_declarations(const fs::path& recipe) {
    const auto root = loader_detail::index_of(recipe);
    if (!root) return IndexDeclarations{};
    return loader_detail::cached_declarations(*root);
}

std::expected<std::string, std::string> recipe_text(const fs::path& recipe) {
    bool ok = false;
    auto text = loader_detail::slurp(recipe, ok);
    if (!ok) return std::unexpected(recipe.string() + ": cannot be read");
    auto recipe_template = loader_detail::template_for(recipe);
    if (!recipe_template) return std::unexpected(recipe_template.error());
    if (!recipe_template->empty()) {
        auto tail = loader_detail::slurp(*recipe_template, ok);
        if (!ok) return std::unexpected(recipe_template->string() + ": cannot be read");
        if (!text.empty() && text.back() != '\n') text += '\n';
        text += tail;
    }
    return text;
}

std::expected<Package, std::string>
load_package(const fs::path& pkg_path) {
    return load_package(pkg_path, {});
}

// External metadata execution never evaluates the recipe in the calling process.
// An empty/failing boundary is refused, never a request to use the local loader.
std::expected<Package, std::string>
load_package(const fs::path& pkg_path, const LoaderContext& context, MetadataBoundary boundary);

std::expected<PackageIndex, std::string>
build_index(const fs::path& repo_dir, const std::string& defaultNamespace,
            const BuildOutput& buildOutput) {
    return loader_detail::build_index_impl(repo_dir, defaultNamespace, buildOutput, {}, nullptr);
}

// The same builder, each recipe read with the host's context: the platform
// and architecture its top level is told, and the index whose libs a recipe
// in an index without libs imports (a host's local overlay).
std::expected<PackageIndex, std::string>
build_index(const fs::path& repo_dir, const std::string& defaultNamespace,
            const LoaderContext& context, const BuildOutput& buildOutput) {
    return loader_detail::build_index_impl(repo_dir, defaultNamespace, buildOutput, context, nullptr);
}

// Both executable paths (metadata and pkgindex-build.lua) cross the supplied
// boundaries. Unlike the legacy builder, a boundary failure fails the build.
std::expected<PackageIndex, std::string>
build_index(const fs::path& repo_dir, const std::string& defaultNamespace,
            const LoaderContext& context, const LoaderBoundaries& boundaries,
            const BuildOutput& buildOutput = {});

std::expected<PackageIndex, std::string>
build_index(const fs::path& repo_dir, const std::string& defaultNamespace = "") {
    return build_index(repo_dir, defaultNamespace, BuildOutput{});
}

std::expected<IndexRepos, std::string>
load_index_repos(const fs::path&) {
    return std::unexpected("load_index_repos: not yet implemented");
}

} // export namespace mcpplibs::xpkg
