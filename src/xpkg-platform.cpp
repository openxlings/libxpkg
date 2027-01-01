module mcpplibs.xpkg.platform;

import mcpplibs.xpkg;
import mcpplibs.xpkg.format;
import std;

namespace mcpplibs::xpkg::platform {

namespace {
constexpr std::array<std::string_view, 4> kNames {"linux", "macosx", "windows", kOpenkal};
}

std::span<const std::string_view> names() { return kNames; }
bool known(std::string_view platform) { return std::ranges::contains(kNames, platform); }

std::string format_of(std::string_view platform, std::string_view arch) {
    return platform == kOpenkal ? std::string{format::kOk} : format::canonical(std::format("{}-{}", platform, arch));
}

std::vector<std::string> default_order() { return {std::string{kHost}, std::string{kOpenkal}}; }

std::vector<std::string> effective_order(std::span<const std::string> declared, std::string_view own,
                                         const std::function<bool(std::string_view)>& reachable) {
    const auto otherwise = default_order();
    std::vector<std::string> out;
    for (const auto& word : declared.empty() ? std::span<const std::string>{otherwise} : declared) {
        const auto name = word == kHost ? std::string{own} : word;
        if (!name.empty() && !std::ranges::contains(out, name) && reachable(name)) out.push_back(name);
    }
    return out;
}

std::expected<Choice, None> select(const PlatformMatrix& matrix, std::span<const std::string> order, std::string_view stated,
                                   const std::function<std::optional<std::string>(std::string_view)>& answer) {
    None none;
    const std::string one[] {std::string{stated}};
    for (const auto& name : stated.empty() ? order : std::span<const std::string>{one}) {
        if (!matrix.entries.contains(name)) continue;
        if (auto version = answer(name)) return Choice{name, std::move(*version)};
        none.listed = true;
    }
    for (const auto& [name, _] : matrix.entries)
        if (answer(name)) none.elsewhere.push_back(name);
    std::ranges::sort(none.elsewhere);
    return std::unexpected(std::move(none));
}

}  // namespace mcpplibs::xpkg::platform
