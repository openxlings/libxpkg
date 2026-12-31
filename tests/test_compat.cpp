// The compatibility layer is frozen (design 2026-11-27 §9.6): each of its names
// returns what it always returned (the measurements E8, E15, E16, E17 of the
// design); what it adds is a record of the actions that failed, for the host.
#include <gtest/gtest.h>

import std;
import mcpplibs.xpkg;
import mcpplibs.xpkg.executor;

using namespace mcpplibs::xpkg;
namespace fs = std::filesystem;

namespace {

#if defined(_WIN32)
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

struct Recipe {
    fs::path dir;
    fs::path file;
    explicit Recipe(std::string_view install_body, std::string_view spec = "2") {
        dir = fs::temp_directory_path() / ("xpkg-compat-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir / "install");
        file = dir / "compat.lua";
        std::ofstream(file, std::ios::binary)
            << "package = { spec = \"" << spec << "\", name = \"compat\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
            << "import(\"xim.libxpkg.pkginfo\")\n"
            << "function install()\n"
            << "    local D = _RUNTIME.args[1]\n"
            << install_body
            << "\n    return true\nend\n";
    }
    ~Recipe() { std::error_code ec; fs::remove_all(dir, ec); }
    HookResult install() const {
        auto exec = create_executor(file);
        if (!exec) return { .success = false, .error = exec.error() };
        ExecutionContext ctx;
        ctx.pkg_name = "compat";
        ctx.version = "1.0.0";
        ctx.platform = kWindows ? "windows" : "linux";
        ctx.install_dir = dir / "install";
        ctx.args = { dir.generic_string() };
        ctx.run_dir = dir;
        return exec->run_hook(HookType::Install, ctx);
    }
};

} // namespace

// E8: os.exec of a failing command returns Lua's results and the hook goes on.
TEST(CompatFrozenTest, OsExecOfAFailingCommandReturnsItsStatusAndIsRecorded) {
    Recipe r(R"LUA(
    local a, b, c = os.exec("exit 1")
    assert(a == nil and b == "exit" and c == 1, tostring(a) .. " " .. tostring(b) .. " " .. tostring(c))
    os.exec("exit 0")
    )LUA");
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_EQ(result.call_failures.size(), 1u);
    EXPECT_EQ(result.call_failures[0].call, "os.exec");
    EXPECT_EQ(result.call_failures[0].what, "exit 1");
    EXPECT_EQ(result.call_failures[0].why, "exited with 1");
}

// #743: an index lib that is not there is a stand-in so the recipe can still
// be read; a hook that calls it raises, naming the call, the lib and why --
// what the stand-in would answer must not reach the next action (design
// 2026-11-27 §20.1). A recipe that handles it (pcall) goes on.
TEST(CompatFrozenTest, ACallIntoAMissingIndexLibFailsTheHook) {
    Recipe r(R"LUA(
    import("xim.pkgindex.probe")
    assert(type(probe.f) == "table")   -- a probe of the function's type still reads as absent
    local ok, err = pcall(probe.g.h, 1)
    assert(not ok and tostring(err):find("probe.g.h", 1, true), tostring(err))
    local v = probe.f()
    error("not reached: " .. tostring(v))
    )LUA");
    auto result = r.install();
    ASSERT_FALSE(result.success);
    EXPECT_NE(result.error.find("probe.f: import(\"xim.pkgindex.probe\") did not load: "), std::string::npos)
        << result.error;
    EXPECT_NE(result.error.find("no index"), std::string::npos) << result.error;
    EXPECT_EQ(result.error.find("not reached"), std::string::npos) << result.error;
    EXPECT_TRUE(result.call_failures.empty());
}

// Reading the recipe is not a hook: a stand-in called at the top level answers
// with another stand-in, as it always did, so a search or an index build reads it.
TEST(CompatFrozenTest, AMissingIndexLibIsInertWhileTheRecipeIsRead) {
    const auto dir = fs::temp_directory_path() / ("xpkg-compat-read-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const auto file = dir / "read.lua";
    std::ofstream(file, std::ios::binary)
        << "package = { spec = \"2\", name = \"read\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
        << "import(\"xim.pkgindex.probe\")\n"
        << "local made = probe.recipe_text(\"x\")\n"
        << "function installed() return tostring(made) == \"\" and \"1.0.0\" or \"\" end\n";
    auto exec = create_executor(file);
    ASSERT_TRUE(exec) << exec.error();
    ExecutionContext ctx;
    ctx.platform = kWindows ? "windows" : "linux";
    const auto result = exec->run_hook(HookType::Installed, ctx);
    EXPECT_TRUE(result.success) << result.error;
    EXPECT_EQ(result.version, "1.0.0");
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// E16: os.mv of a directory that is not there returns false; the hook reports
// success, and the host is told which call did not happen.
TEST(CompatFrozenTest, OsMvOfAMissingDirectoryReturnsFalseAndIsRecorded) {
    Recipe r(R"LUA(
    assert(os.mv(D .. "/not-extracted", pkginfo.install_dir()) == false)
    assert(os.trymv(D .. "/not-extracted", D .. "/x") == false)
    )LUA");
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_EQ(result.call_failures.size(), 2u);
    EXPECT_EQ(result.call_failures[0].call, "os.mv");
    EXPECT_NE(result.call_failures[0].what.find("not-extracted -> "), std::string::npos) << result.call_failures[0].what;
    EXPECT_FALSE(result.call_failures[0].why.empty());
    EXPECT_EQ(result.call_failures[1].call, "os.mv") << "os.trymv is os.mv";
}

TEST(CompatFrozenTest, OsCpAndOsMkdirReturnFalseAndAreRecorded) {
    Recipe r(R"LUA(
    assert(os.cp(D .. "/no-such-file", D .. "/copy") == false)
    local f = io.open(D .. "/a-file", "w"); f:write("x"); f:close()
    assert(os.mkdir(D .. "/a-file/sub") == false)
    assert(os.mkdir(D .. "/made/sub") == true)
    assert(os.cp(D .. "/a-file", D .. "/made/sub/copied") == true)
    )LUA");
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_EQ(result.call_failures.size(), 2u);
    EXPECT_EQ(result.call_failures[0].call, "os.cp");
    EXPECT_EQ(result.call_failures[1].call, "os.mkdir");
}

TEST(CompatFrozenTest, AFileThatCannotBeWrittenIsRecorded) {
    Recipe r(R"LUA(
    assert(io.writefile(D .. "/nowhere/file", "x") == false)
    assert(io.open(D .. "/nowhere/file", "a") == nil)
    assert(io.open(D .. "/nowhere/file") == nil and io.readfile(D .. "/nowhere/file") == nil)
    assert(io.writefile(D .. "/a-file", "x") == true)
    )LUA");
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_EQ(result.call_failures.size(), 2u) << "reading what is not there is an answer";
    EXPECT_EQ(result.call_failures[0].call, "io.open");
    EXPECT_NE(result.call_failures[0].what.find("nowhere"), std::string::npos) << result.call_failures[0].what;
}

TEST(CompatFrozenTest, ALineForAShellsProfileIsNotWrittenAndIsRecorded) {
    Recipe r(R"LUA(
    import("xim.libxpkg.system")
    for _, name in ipairs({ "xlings-profile.sh", "xlings-profile.fish" }) do io.writefile(path.join(_RUNTIME.run_dir, name), "as it was") end
    system.unix_api().append_to_shell_profile({ posix = "echo probe", fish = "echo probe" })
    for _, name in ipairs({ "xlings-profile.sh", "xlings-profile.fish" }) do assert(io.readfile(path.join(_RUNTIME.run_dir, name)) == "as it was") end
    )LUA");
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_EQ(result.call_failures.size(), 1u);
    EXPECT_EQ(result.call_failures[0].call, "system.unix_api().append_to_shell_profile");
    EXPECT_NE(result.call_failures[0].why.find("subos.env"), std::string::npos) << result.call_failures[0].why;
}

TEST(CompatFrozenTest, OsCpKeepsTheExecutableProperty) {
    if constexpr (kWindows) GTEST_SKIP() << "Windows starts a program by its extension";
    Recipe r(R"LUA(
    assert(os.cp(D .. "/a-tool", D .. "/copied-tool") == true)
    )LUA");
    {
        std::ofstream out(r.dir / "a-tool");
        out << "x";
    }
    std::error_code ec;
    fs::permissions(r.dir / "a-tool", fs::perms::owner_all, fs::perm_options::replace, ec);
    ASSERT_FALSE(ec);
    const auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    const auto copied = fs::status(r.dir / "copied-tool", ec).permissions();
    ASSERT_FALSE(ec);
    EXPECT_NE(copied & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec),
              fs::perms::none);
}

// E17: os.tryrm is true whatever happened; "try" is in its name, and it is
// not recorded.
TEST(CompatFrozenTest, OsTryrmIsAlwaysTrue) {
    if constexpr (kWindows) GTEST_SKIP() << "a path the user cannot remove needs POSIX permissions here";
    Recipe r(R"LUA(
    local f = io.open(D .. "/locked/file", "w")
    )LUA");
    fs::create_directories(r.dir / "locked");
    std::ofstream(r.dir / "locked" / "file") << "x";
    fs::permissions(r.dir / "locked", fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
    Recipe probe(std::string("assert(os.tryrm(\"") + (r.dir / "locked" / "file").generic_string() + "\") == true)");
    auto result = probe.install();
    fs::permissions(r.dir / "locked", fs::perms::owner_all, fs::perm_options::replace);
    ASSERT_TRUE(result.success) << result.error;
    EXPECT_TRUE(result.call_failures.empty());
}

// E15: a module the layer does not know is a stub that swallows every call.
TEST(CompatFrozenTest, AnUnknownModuleIsAStub) {
    Recipe r(R"LUA(
    local m = import("xim.libxpkg.no_such_module")
    assert(type(m.anything()) == "table")
    )LUA");
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// The layer's other names, as recipes of spec 1 and 2 use them.
TEST(CompatFrozenTest, TheGlobalsOfTheLayerAreThere) {
    Recipe r(R"LUA(
    assert(format("%d-%s", 1, "a") == "1-a")
    assert(("a.tar.gz"):replace(".tar.gz", "") == "a")
    assert(is_host(_RUNTIME.platform) and os.host() == _RUNTIME.platform)
    assert(type(raise) == "function" and type(cprint) == "function")
    local caught
    try { function() error("boom") end, catch = { function(e) caught = e end } }
    assert(caught and caught:find("boom", 1, true))
    assert(path.join("a", "b") == "a/b")
    )LUA");
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
    EXPECT_TRUE(result.call_failures.empty());
}

TEST(CompatFrozenTest, TheRecordIsBounded) {
    Recipe r(R"LUA(
    for i = 1, 150 do os.mv(D .. "/none-" .. i, D .. "/x") end
    )LUA");
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    EXPECT_EQ(result.call_failures.size(), 100u);
}
