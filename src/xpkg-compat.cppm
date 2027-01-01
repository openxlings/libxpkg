module;

export module mcpplibs.xpkg.compat;
import mcpplibs.xpkg;
import std;

export namespace mcpplibs::xpkg {

enum class SourceKind {
    None,
    ExplicitUrl,
    XlingsRes,
    UrlTemplate,
};

struct ResourceContext {
    std::string name;
    std::string version;
    std::string platform;
    std::string arch;
    std::string ext;
};

struct ResolvedResource {
    SourceKind kind = SourceKind::None;
    std::string version;
    std::string url;
    std::string sha256;
    std::unordered_map<std::string, std::string> mirrors;
    // The packaging revision of the entry that supplies the payload: for a
    // `ref` alias, the revision of the entry the alias resolves to.
    int revision = 0;
    // That entry's `floor`: the oldest installed revision still usable.
    int floor = 0;
    // Components the host drops from each member's path when it lands the
    // download (spec "3"): the entry's `strip`, else its platform's, else 0.
    int strip = 0;
};

std::expected<ResolvedResource, std::string> resolve_resource(
    const PlatformMatrix& matrix,
    const ResourceContext& context);

// ---- What a version entry says about architecture ----
//
// The question a host asks before it downloads anything: does this entry name
// the architectures it ships? `package.archs` cannot answer it -- it is the
// union over every platform, so it both under- and over-states what one
// platform's entry carries (design 2026-11-27 §2.2, §5.3). The entry's own
// shape can:
//
//   Strong  the entry enumerates its architectures: a per-arch map, per-arch
//           checksums, or per-arch upstream aliases. A missing arch is a real
//           answer.
//   Open    the entry substitutes ${arch} into a URL, or is an XLINGS_RES
//           resource: arch-parametric, the set is not bounded here.
//   Weak    a single artifact, and `package.archs` is the only clue.
//   None    no claim at all.
//
// Defined here, beside the resolver that reads the same fields, so a host and
// the format's checker cannot disagree about which shape an entry has.
enum class ArchEvidence { None, Weak, Open, Strong };

// The `xpm[platform][version]` entry with `ref` aliases followed, or null
// when that platform or version has none (or an alias does not end).
const PlatformResource* find_entry(const PlatformMatrix& matrix,
                                   std::string_view platform,
                                   std::string_view version);

// The dependencies of a version (libxpkg 0.0.73): the entry's `deps` where it
// states them, by field, else the platform's (an `inherits` chain followed). A
// dependency is its text (`name[@constraint]`); `binds` has every runtime one,
// "bound" (the default) or "follow".
struct ResolvedDeps {
    std::vector<std::string> runtime;
    std::vector<std::string> build;
    std::unordered_map<std::string, std::string> binds;
    std::string runner;        // what starts its programs; empty: nothing stated (0.0.81)
    bool from_entry = false;   // the entry stated at least one field
};

ResolvedDeps resolve_deps(const PlatformMatrix& matrix, std::string_view platform, std::string_view version);

// The canonical architectures an entry enumerates; empty when it names none.
std::set<std::string> entry_architectures(const PlatformResource& entry);

// The entry's URL (or a mirror) substitutes ${arch} or ${arch_alias}.
bool is_arch_templated(const PlatformResource& entry);

ArchEvidence classify_arch_evidence(const Package& package,
                                    const PlatformResource* entry);

// The entry exists and states no download source at all for this platform:
// a package whose payload is made by its hooks (a host link, a stamp). The
// same condition under which resolve_resource ends on SourceKind::None, field
// for field. No entry is a different answer ("not described here") and is
// false.
bool declares_no_download_source(const PlatformMatrix& matrix,
                                 const PlatformResource* entry,
                                 std::string_view platform);

} // namespace mcpplibs::xpkg

namespace mcpplibs::xpkg {
namespace {

bool is_xlings_res(std::string_view value) {
    return value == "xlings-res" || value == "XLINGS_RES";
}

std::string replace_all(
    std::string value,
    std::string_view needle,
    std::string_view replacement) {
    std::size_t position = 0;
    while ((position = value.find(needle, position)) != std::string::npos) {
        value.replace(position, needle.size(), replacement);
        position += replacement.size();
    }
    return value;
}

std::string expand_template(
    std::string value,
    const ResourceContext& context,
    std::string_view version,
    std::string_view arch,
    std::string_view arch_alias) {
    auto ext = context.ext;
    if (ext.empty())
        ext = context.platform == "windows" ? "zip" : "tar.gz";
    value = replace_all(std::move(value), "${name}", context.name);
    value = replace_all(std::move(value), "${version}", version);
    value = replace_all(std::move(value), "${os}", context.platform);
    value = replace_all(std::move(value), "${arch}", arch);
    value = replace_all(std::move(value), "${arch_alias}", arch_alias);
    return replace_all(std::move(value), "${ext}", ext);
}

} // namespace

std::expected<ResolvedResource, std::string> resolve_resource(
    const PlatformMatrix& matrix,
    const ResourceContext& context) {
    auto platform_it = matrix.entries.find(context.platform);
    if (platform_it == matrix.entries.end())
        return std::unexpected("unsupported platform: " + context.platform);

    const auto& versions = platform_it->second;
    auto version_it = versions.find(context.version);
    if (version_it == versions.end())
        return std::unexpected("unknown version: " + context.version);

    std::unordered_set<std::string> visited;
    std::string resolved_version = context.version;
    const PlatformResource* resource = &version_it->second;
    while (!resource->ref.empty()) {
        if (!visited.insert(resolved_version).second)
            return std::unexpected("resource ref cycle at version: " + resolved_version);
        resolved_version = resource->ref;
        version_it = versions.find(resolved_version);
        if (version_it == versions.end())
            return std::unexpected("resource ref target not found: " + resolved_version);
        resource = &version_it->second;
    }

    const auto arch = normalize_arch(context.arch);
    const auto arch_it = resource->archs.find(arch);
    if (!resource->archs.empty() && arch_it == resource->archs.end())
        return std::unexpected(
            "no resource for arch '" + arch + "' in version "
            + resolved_version);
    if (!resource->sha256_by_arch.empty()
            && !resource->sha256_by_arch.contains(arch))
        return std::unexpected(
            "no checksum for arch '" + arch + "' in version "
            + resolved_version);
    const ArchResource* arch_resource =
        arch_it == resource->archs.end() ? nullptr : &arch_it->second;

    ResolvedResource result;
    result.version = resolved_version;
    result.revision = resource->revision;
    result.floor = resource->floor;
    if (resource->strip >= 0) result.strip = resource->strip;
    else if (auto it = matrix.platform_strip.find(context.platform); it != matrix.platform_strip.end())
        result.strip = it->second;
    if (arch_resource != nullptr) {
        result.url = arch_resource->url;
        result.sha256 = arch_resource->sha256;
        result.mirrors = arch_resource->mirrors;
    } else {
        result.url = resource->url;
        result.sha256 = resource->sha256;
        result.mirrors = resource->mirrors;
        if (auto hash = resource->sha256_by_arch.find(arch);
                hash != resource->sha256_by_arch.end())
            result.sha256 = hash->second;
    }

    auto arch_alias = arch;
    if (auto alias = resource->arch_alias.find(arch);
            alias != resource->arch_alias.end())
        arch_alias = alias->second;

    std::string source;
    std::unordered_map<std::string, std::string> source_mirrors;
    if (auto source_it = matrix.platform_sources.find(context.platform);
            source_it != matrix.platform_sources.end())
        source = source_it->second;
    else
        source = matrix.source;

    const bool has_platform_source =
        matrix.platform_sources.contains(context.platform);

    if (has_platform_source) {
        if (auto mirrors_it = matrix.platform_source_mirrors.find(context.platform);
                mirrors_it != matrix.platform_source_mirrors.end())
            source_mirrors = mirrors_it->second;
    } else {
        source_mirrors = matrix.source_mirrors;
    }

    if (result.mirrors.empty() && !source_mirrors.empty())
        result.mirrors = source_mirrors;

    if (result.url.empty() && (resource->is_res || is_xlings_res(source))) {
        result.kind = SourceKind::XlingsRes;
    } else if (is_xlings_res(result.url)) {
        result.kind = SourceKind::XlingsRes;
        result.url.clear();
    } else {
        if (result.url.empty())
            result.url = source;
        if (!result.url.empty()) {
            const bool templated = result.url.find("${") != std::string::npos;
            result.kind = templated ? SourceKind::UrlTemplate
                                    : SourceKind::ExplicitUrl;
            result.url = expand_template(
                std::move(result.url), context, resolved_version, arch, arch_alias);
        }
    }

    for (auto& [region, url] : result.mirrors)
        url = expand_template(
            std::move(url), context, resolved_version, arch, arch_alias);

    if (result.kind == SourceKind::None)
        return std::unexpected(
            "resource has neither url nor source for " + context.platform
            + "@" + resolved_version);
    return result;
}

const PlatformResource* find_entry(const PlatformMatrix& matrix,
                                   std::string_view platform,
                                   std::string_view version) {
    const auto entries = matrix.entries.find(std::string(platform));
    if (entries == matrix.entries.end()) return nullptr;
    std::string key(version);
    // `latest -> 1.2.3 -> ...`, bounded: a cyclic alias is "no entry".
    for (int hop = 0; hop < 8; ++hop) {
        const auto found = entries->second.find(key);
        if (found == entries->second.end()) return nullptr;
        if (found->second.ref.empty()) return &found->second;
        key = found->second.ref;
    }
    return nullptr;
}

ResolvedDeps resolve_deps(const PlatformMatrix& matrix, std::string_view platform, std::string_view version) {
    ResolvedDeps out;
    const std::string key(platform);
    if (const auto it = matrix.runtime_deps.find(key); it != matrix.runtime_deps.end()) out.runtime = it->second;
    if (const auto it = matrix.build_deps.find(key); it != matrix.build_deps.end()) out.build = it->second;
    if (const auto it = matrix.runner_deps.find(key); it != matrix.runner_deps.end()) out.runner = it->second;
    DepBinds binds;
    if (const auto it = matrix.dep_binds.find(key); it != matrix.dep_binds.end()) binds = it->second;
    if (const auto* entry = find_entry(matrix, platform, version)) {
        if (entry->runtime_deps_stated) {
            out.runtime = entry->runtime_deps;
            binds.runtime = entry->dep_binds.runtime;
            out.from_entry = true;
        }
        if (entry->build_deps_stated) {
            out.build = entry->build_deps;
            binds.build = entry->dep_binds.build;
            out.from_entry = true;
        }
        if (!entry->runner_dep.empty()) {
            out.runner = entry->runner_dep;
            out.from_entry = true;
        }
    }
    for (const auto& dep : out.runtime) {
        const auto bound = binds.runtime.find(dep);
        out.binds[dep] = bound != binds.runtime.end() && bound->second == "follow" ? "follow" : "bound";
    }
    return out;
}

std::set<std::string> entry_architectures(const PlatformResource& entry) {
    std::set<std::string> archs;
    for (const auto& [arch, _] : entry.archs) archs.insert(normalize_arch(arch));
    for (const auto& [arch, _] : entry.sha256_by_arch) archs.insert(normalize_arch(arch));
    for (const auto& [arch, _] : entry.arch_alias) archs.insert(normalize_arch(arch));
    return archs;
}

bool is_arch_templated(const PlatformResource& entry) {
    const auto templated = [](std::string_view url) {
        return url.find("${arch}") != std::string_view::npos
            || url.find("${arch_alias}") != std::string_view::npos;
    };
    if (templated(entry.url)) return true;
    for (const auto& [_, url] : entry.mirrors)
        if (templated(url)) return true;
    return false;
}

ArchEvidence classify_arch_evidence(const Package& package,
                                    const PlatformResource* entry) {
    if (entry != nullptr) {
        if (!entry_architectures(*entry).empty()) return ArchEvidence::Strong;
        // `res = true` is XLINGS_RES with per-arch checksums; without them
        // populated the resource is still arch-parametric.
        if (entry->is_res || is_arch_templated(*entry)) return ArchEvidence::Open;
    }
    return package.archs.empty() ? ArchEvidence::None : ArchEvidence::Weak;
}

bool declares_no_download_source(const PlatformMatrix& matrix,
                                 const PlatformResource* entry,
                                 std::string_view platform) {
    if (entry == nullptr) return false;
    // resolve_resource's order: an XLINGS_RES entry, an entry url, a per-arch
    // url, then the platform's source, then the matrix's.
    if (entry->is_res) return false;
    if (!entry->url.empty()) return false;
    for (const auto& [_, resource] : entry->archs)
        if (!resource.url.empty()) return false;
    if (auto it = matrix.platform_sources.find(std::string(platform));
            it != matrix.platform_sources.end())
        return it->second.empty();
    return matrix.source.empty();
}

} // namespace mcpplibs::xpkg
