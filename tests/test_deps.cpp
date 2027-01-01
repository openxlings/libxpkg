// A version's dependencies (libxpkg 0.0.73): `deps` on an entry replaces the platform's by
// field, a dependency may be a table that binds it, and the checker guards both by
// `min_client`. The cases state the rules of docs/spec/xpkg.md §4.8 and §4.9.
#include <gtest/gtest.h>
#include <cstdlib>

import std;
import mcpplibs.xpkg;
import mcpplibs.xpkg.loader;
import mcpplibs.xpkg.compat;
import mcpplibs.xpkg.check;

using namespace mcpplibs::xpkg;
namespace fs = std::filesystem;

namespace {

struct Dir {
    fs::path root = fs::temp_directory_path() / ("xpkg-deps-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    Dir() { fs::create_directories(root / "pkgs" / "p"); }
    ~Dir() { std::error_code ec; fs::remove_all(root, ec); }
    fs::path recipe(std::string_view xpm) const {
        auto file = root / "pkgs" / "p" / "probe.lua";
        std::ofstream(file, std::ios::binary) << "package = { spec = \"3\", name = \"probe\", description = \"d\", type = \"package\",\n"
            "  archs = { \"x86_64\", \"aarch64\" }, xpm = { " << xpm << " } }\n"
            "import(\"xim.libxpkg.pkginfo\")\nfunction install() return true end\n";
        return file;
    }
    Package load(std::string_view xpm) const {
        auto loaded = load_package(recipe(xpm), LoaderContext{.platform = "linux", .arch = "x86_64"});
        EXPECT_TRUE(loaded.has_value()) << (loaded ? "" : loaded.error());
        return loaded ? *loaded : Package{};
    }
};

constexpr std::string_view kEntry = R"(url = "https://example.com/p-1.tar.gz", sha256 = { x86_64 = "aa", aarch64 = "bb" })";

std::string entry(std::string_view extra) { return std::string("{ ") + std::string(kEntry) + ", " + std::string(extra) + " }"; }

const Finding* find(const std::vector<Finding>& findings, std::string_view code) {
    for (const auto& f : findings) if (f.code == code) return &f;
    return nullptr;
}

}  // namespace

// The platform's deps answer for an entry that states none, and an alias answers as its target.
TEST(DepsTest, ThePlatformsDepsAnswerForAnEntryThatStatesNone) {
    Dir d;
    const auto pkg = d.load("linux = { deps = { runtime = { \"a\", \"b@>=1 <4\" }, build = { \"c\" } }, strip = 1,\n"
                            "  [\"latest\"] = { ref = \"1.0.0\" }, [\"1.0.0\"] = " + entry("") + " }");
    for (const auto* version : {"1.0.0", "latest"}) {
        const auto deps = resolve_deps(pkg.xpm, "linux", version);
        EXPECT_EQ(deps.runtime, (std::vector<std::string>{"a", "b@>=1 <4"})) << version;
        EXPECT_EQ(deps.build, (std::vector<std::string>{"c"})) << version;
        EXPECT_FALSE(deps.from_entry);
        EXPECT_EQ(deps.binds.at("a"), "bound");
    }
}

// A field an entry states replaces the platform's whole; one it does not state stays the platform's.
TEST(DepsTest, AnEntrysDepsReplaceThePlatformsByField) {
    Dir d;
    const auto pkg = d.load("linux = { deps = { runtime = { \"a\", \"b\" }, build = { \"c\" } }, strip = 1,\n"
                            "  [\"1.0.0\"] = " + entry("") + ",\n"
                            "  [\"2.0.0\"] = " + entry("deps = { runtime = { \"z@^2\" } }") + ",\n"
                            "  [\"3.0.0\"] = " + entry("deps = { build = {} }") + ",\n"
                            "  [\"4.0.0\"] = " + entry("deps = { \"q\" }") + ",\n"
                            "  [\"5.0.0\"] = " + entry("deps = { \"r\", build = { \"s\" } }") + " }");
    auto at = [&](std::string_view v) { return resolve_deps(pkg.xpm, "linux", v); };
    EXPECT_EQ(at("2.0.0").runtime, (std::vector<std::string>{"z@^2"}));
    EXPECT_EQ(at("2.0.0").build, (std::vector<std::string>{"c"})) << "build not stated: the platform's";
    EXPECT_TRUE(at("2.0.0").from_entry);
    EXPECT_EQ(at("3.0.0").runtime, (std::vector<std::string>{"a", "b"}));
    EXPECT_TRUE(at("3.0.0").build.empty()) << "an empty field is stated, and replaces";
    EXPECT_EQ(at("4.0.0").runtime, (std::vector<std::string>{"q"})) << "the array form is both fields";
    EXPECT_EQ(at("4.0.0").build, (std::vector<std::string>{"q"}));
    EXPECT_EQ(at("5.0.0").runtime, (std::vector<std::string>{"r"}));
    EXPECT_EQ(at("5.0.0").build, (std::vector<std::string>{"s"}));
    EXPECT_EQ(at("1.0.0").runtime, (std::vector<std::string>{"a", "b"}));
}

TEST(DepsTest, ATableItemIsADependencyAndBindsIt) {
    Dir d;
    const auto pkg = d.load("linux = { strip = 1, deps = { runtime = { \"plain\", { \"x@>=1 <4\", bind = \"follow\" }, { \"y\" } } },\n"
                            "  [\"1.0.0\"] = " + entry("") + ",\n"
                            "  [\"2.0.0\"] = " + entry("deps = { runtime = { { \"w@^1\", bind = \"follow\" }, \"v\" } }") + " }");
    const auto platform = resolve_deps(pkg.xpm, "linux", "1.0.0");
    EXPECT_EQ(platform.runtime, (std::vector<std::string>{"plain", "x@>=1 <4", "y"}));
    EXPECT_EQ(platform.binds.at("plain"), "bound");
    EXPECT_EQ(platform.binds.at("x@>=1 <4"), "follow");
    EXPECT_EQ(platform.binds.at("y"), "bound") << "a table item with no bind is bound";
    const auto own = resolve_deps(pkg.xpm, "linux", "2.0.0");
    EXPECT_EQ(own.runtime, (std::vector<std::string>{"w@^1", "v"}));
    EXPECT_EQ(own.binds.at("w@^1"), "follow");
    EXPECT_EQ(own.binds.at("v"), "bound");
    EXPECT_EQ(pkg.xpm.deps.at("linux").size(), 3u) << "the legacy union reads a table item as its text";
}

// What a platform that inherits has: its parent's entries, with their deps, and its parent's binds.
TEST(DepsTest, AnInheritingPlatformHasTheDepsAndBindsOfItsParent) {
    Dir d;
    const auto pkg = d.load("linux = { strip = 1, deps = { runtime = { { \"x\", bind = \"follow\" } } }, [\"1.0.0\"] = " + entry("") + " },\n"
                            "ubuntu = { inherits = \"linux\" }");
    const auto deps = resolve_deps(pkg.xpm, "ubuntu", "1.0.0");
    EXPECT_EQ(deps.runtime, (std::vector<std::string>{"x"}));
    EXPECT_EQ(deps.binds.at("x"), "follow");
}

TEST(DepsCheckTest, AnEntrysDepsOrTablesNeedAMinClientThatReadsThem) {
    Dir d;
    const auto errors = [&](std::string_view xpm) {
        return check_recipe(d.recipe(xpm));
    };
    // deps of its own, no min_client
    auto f = errors("linux = { strip = 1, [\"1.0.0\"] = " + entry("deps = { runtime = { \"a\" } }") + " }");
    ASSERT_NE(find(f, "deps-min-client"), nullptr);
    EXPECT_EQ(find(f, "deps-min-client")->severity, "error");
    // an older client
    f = errors("linux = { strip = 1, [\"1.0.0\"] = " + entry("min_client = \"2026.12.5.3\", deps = { runtime = { \"a\" } }") + " }");
    EXPECT_NE(find(f, "deps-min-client"), nullptr);
    // the client that has the feature, and a newer one
    for (const auto* client : {"2026.12.14.1", "2026.12.15.1", "2027.1.1.1"}) {
        f = errors("linux = { strip = 1, [\"1.0.0\"] = " + entry(std::string("min_client = \"") + client + "\", deps = { runtime = { \"a\" } }") + " }");
        EXPECT_EQ(find(f, "deps-min-client"), nullptr) << client;
    }
    // a table item on the platform: every entry that uses it
    f = errors("linux = { strip = 1, deps = { runtime = { { \"a\", bind = \"follow\" } } }, [\"1.0.0\"] = " + entry("") + ",\n"
               "[\"2.0.0\"] = " + entry("min_client = \"2026.12.14.1\"") + " }");
    ASSERT_NE(find(f, "deps-min-client"), nullptr);
    EXPECT_NE(find(f, "deps-min-client")->message.find("1.0.0"), std::string::npos) << "the entry without min_client is named";
    EXPECT_EQ(std::ranges::count_if(f, [](const Finding& x) { return x.code == "deps-min-client"; }), 1);
    // plain strings on a platform, as before: nothing
    f = errors("linux = { strip = 1, deps = { runtime = { \"a\" }, build = { \"b\" } }, [\"1.0.0\"] = " + entry("") + " }");
    EXPECT_EQ(find(f, "deps-min-client"), nullptr);
}

TEST(DepsCheckTest, BindIsRuntimeOnlyAndOneOfTwoWords) {
    Dir d;
    auto f = check_recipe(d.recipe("linux = { strip = 1, deps = { build = { { \"a\", bind = \"follow\" } } }, [\"1.0.0\"] = " + entry("min_client = \"2026.12.14.1\"") + " }"));
    ASSERT_NE(find(f, "bind-on-build"), nullptr);
    EXPECT_EQ(find(f, "bind-on-build")->severity, "error");
    f = check_recipe(d.recipe("linux = { strip = 1, deps = { runtime = { { \"a\", bind = \"sticky\" } } }, [\"1.0.0\"] = " + entry("min_client = \"2026.12.14.1\"") + " }"));
    ASSERT_NE(find(f, "bind-unknown"), nullptr);
    EXPECT_NE(find(f, "bind-unknown")->message.find("sticky"), std::string::npos);
    f = check_recipe(d.recipe("linux = { strip = 1, deps = { runtime = { { \"a\", bind = \"follow\" }, { \"b\", bind = \"bound\" } } }, [\"1.0.0\"] = " + entry("min_client = \"2026.12.14.1\"") + " }"));
    EXPECT_EQ(find(f, "bind-unknown"), nullptr);
    EXPECT_EQ(find(f, "bind-on-build"), nullptr);
    // the legacy array fans out to both lists; a bind there is the runtime copy's
    f = check_recipe(d.recipe("linux = { strip = 1, deps = { { \"a\", bind = \"follow\" } }, [\"1.0.0\"] = " + entry("min_client = \"2026.12.14.1\"") + " }"));
    EXPECT_EQ(find(f, "bind-on-build"), nullptr);
}

TEST(DepsCheckTest, AnAliasHasNoDepsAndAConstraintWantsItsAt) {
    Dir d;
    auto f = check_recipe(d.recipe("linux = { strip = 1, [\"latest\"] = { ref = \"1.0.0\", deps = { runtime = { \"a\" } } }, [\"1.0.0\"] = " + entry("") + " }"));
    ASSERT_NE(find(f, "deps-on-alias"), nullptr);
    EXPECT_EQ(find(f, "deps-on-alias")->severity, "error");
    f = check_recipe(d.recipe("linux = { strip = 1, deps = { runtime = { \"xim:okrun>=0.7.1\", \"b@>=1 <4\", \"c\" } }, [\"1.0.0\"] = " + entry("") + " }"));
    ASSERT_NE(find(f, "constraint-without-at"), nullptr);
    EXPECT_EQ(find(f, "constraint-without-at")->severity, "warning");
    EXPECT_NE(find(f, "constraint-without-at")->message.find("xim:okrun@>=0.7.1"), std::string::npos);
    EXPECT_EQ(std::ranges::count_if(f, [](const Finding& x) { return x.code == "constraint-without-at"; }), 1)
        << "the written-with-@ constraints are not flagged";
}

// What starts a package's programs (0.0.81): a word of its own beside the lists, which says nothing of them.
TEST(DepsTest, TheRunnerIsBesideTheListsAndStatesNone) {
    Dir dir;
    const auto pkg = dir.load(R"LUA(
        openkal = {
            deps = { runner = "xim:okrun@>=0.10.0" },
            ["2.0.0"] = { url = "https://ex/2.okb", sha256 = { x86_64 = "aa" }, deps = { "ca", runner = "xim:okrun@>=0.11.0" } },
            ["1.0.0"] = { url = "https://ex/1.okb", sha256 = { x86_64 = "aa" } },
        },
        linux = { inherits = "openkal", deps = { "xim:okrun@>=0.10.0" } },
        windows = { inherits = "openkal" },
)LUA");
    const auto of = [&](std::string_view platform, std::string_view version) { return resolve_deps(pkg.xpm, platform, version); };
    EXPECT_EQ(of("openkal", "1.0.0").runner, "xim:okrun@>=0.10.0");
    EXPECT_TRUE(of("openkal", "1.0.0").runtime.empty());
    EXPECT_EQ(of("openkal", "2.0.0").runner, "xim:okrun@>=0.11.0") << "a version's own";
    EXPECT_EQ(of("openkal", "2.0.0").runtime, (std::vector<std::string>{"ca"}));
    EXPECT_EQ(of("linux", "1.0.0").runtime, (std::vector<std::string>{"xim:okrun@>=0.10.0"})) << "the table older hosts read";
    EXPECT_EQ(of("linux", "1.0.0").runner, "xim:okrun@>=0.10.0") << "inherited, as the versions are";
    EXPECT_TRUE(of("windows", "1.0.0").runtime.empty());
}
