// Platforms (xpkg spec §4.10): the order an environment states, what of it starts here, and which table a package is
// taken from.
#include <gtest/gtest.h>

import std;
import mcpplibs.xpkg;
import mcpplibs.xpkg.format;
import mcpplibs.xpkg.platform;

using namespace mcpplibs::xpkg;
namespace pf = mcpplibs::xpkg::platform;

namespace {

using Names = std::vector<std::string>;

PlatformMatrix matrix(std::initializer_list<std::pair<const char*, Names>> tables) {
    PlatformMatrix m;
    for (const auto& [platform, versions] : tables)
        for (const auto& v : versions) m.entries[platform][v] = PlatformResource{};
    return m;
}

// The newest version of a platform's table, or the one asked for.
auto asked(const PlatformMatrix& m, std::string version = {}) {
    return [&m, version](std::string_view platform) -> std::optional<std::string> {
        const auto& table = m.entries.at(std::string{platform});
        if (!version.empty()) return table.contains(version) ? std::optional{version} : std::nullopt;
        std::set<std::string> all;
        for (const auto& [v, _] : table) all.insert(v);
        return all.empty() ? std::nullopt : std::optional{*all.rbegin()};
    };
}

bool any(std::string_view) { return true; }

} // namespace

TEST(PlatformTest, NothingStatedIsTheMachinesOwnThenImages) {
    EXPECT_EQ(pf::effective_order({}, "linux", any), (Names{"linux", "openkal"}));
    EXPECT_EQ(pf::effective_order({}, "windows", any), (Names{"windows", "openkal"}));
}

TEST(PlatformTest, OneDeclarationOnEachKindOfSystem) {
    const Names luban {"openkal", "host"};
    EXPECT_EQ(pf::effective_order(luban, "macosx", any), (Names{"openkal", "macosx"}));
    // A system that starts images alone: openkal is its own platform, and it needs no declaration.
    const auto images = [](std::string_view p) { return p == pf::kOpenkal; };
    EXPECT_EQ(pf::effective_order(luban, "openkal", images), (Names{"openkal"}));
    EXPECT_EQ(pf::effective_order({}, "openkal", images), (Names{"openkal"}));
    // A platform named outright is left out where nothing starts its programs, and each is there once.
    EXPECT_EQ(pf::effective_order(Names{"linux", "openkal", "host", "windows"}, "linux",
                                  [](std::string_view p) { return p != "windows"; }), (Names{"linux", "openkal"}));
    // No loader of images either: nothing is left, and the caller says so before it fetches anything.
    EXPECT_TRUE(pf::effective_order({}, "linux", [](std::string_view) { return false; }).empty());
}

TEST(PlatformTest, TheProgramsOfAPlatformAreOfOneFormat) {
    EXPECT_EQ(pf::format_of("openkal", "x86_64"), "ok");
    EXPECT_EQ(pf::format_of("linux", "aarch64"), "linux-arm64");
    EXPECT_EQ(pf::format_of("macosx", "arm64"), "macos-arm64");
    EXPECT_TRUE(pf::known("openkal") && pf::known("macosx"));
    EXPECT_FALSE(pf::known("host") || pf::known("macos") || pf::known("ubuntu"));
}

TEST(PlatformTest, TheFirstPlatformThatAnswersIsTaken) {
    const auto m = matrix({{"linux", {"1", "2", "3"}}, {"openkal", {"1", "2"}}});
    const Names images {"openkal", "linux"}, own {"linux", "openkal"};
    EXPECT_EQ(pf::select(m, images, {}, asked(m)), (pf::Choice{"openkal", "2"})) << "no version: the first platform's newest";
    EXPECT_EQ(pf::select(m, own, {}, asked(m)), (pf::Choice{"linux", "3"}));
    EXPECT_EQ(pf::select(m, images, {}, asked(m, "3")), (pf::Choice{"linux", "3"})) << "a version only a later one has";
    EXPECT_EQ(pf::select(m, images, {}, asked(m, "1")), (pf::Choice{"openkal", "1"}));
}

TEST(PlatformTest, AStatedPlatformIsTheOnlyOne) {
    const auto m = matrix({{"linux", {"1", "3"}}, {"openkal", {"1"}}});
    const Names order {"openkal", "linux"};
    EXPECT_EQ(pf::select(m, order, "linux", asked(m, "1")), (pf::Choice{"linux", "1"}));
    const auto none = pf::select(m, order, "openkal", asked(m, "3"));
    ASSERT_FALSE(none);
    EXPECT_TRUE(none.error().listed);
    EXPECT_EQ(none.error().elsewhere, (Names{"linux"})) << "where the version is, for the message";
}

TEST(PlatformTest, APackageForOtherSystemsIsRefusedWithWhatItHas) {
    const auto m = matrix({{"linux", {"1"}}, {"windows", {"1"}}});
    const auto none = pf::select(m, Names{"openkal"}, {}, asked(m));
    ASSERT_FALSE(none);
    EXPECT_FALSE(none.error().listed);
    EXPECT_EQ(none.error().elsewhere, (Names{"linux", "windows"}));
}
