// The module interface of a hook (design 2026-11-27 §9.6): each action states
// what holds when it returns and raises otherwise, at the recipe's line; each
// query raises only when it cannot answer. Runs on Linux, macOS and Windows.
#include <gtest/gtest.h>

import std;
import mcpplibs.xpkg;
import mcpplibs.xpkg.executor;
import mcpplibs.xpkg.shell;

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
    explicit Recipe(std::string_view hooks) {
        dir = fs::temp_directory_path() / ("xpkg-api-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir / "install");
        file = dir / "api.lua";
        std::ofstream(file, std::ios::binary)
            << "package = { spec = \"2\", name = \"api\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
            << "import(\"xim.libxpkg.fs\")\n"
            << "import(\"xim.libxpkg.system\")\n"
            << "import(\"xim.libxpkg.pkginfo\")\n"
            << "import(\"xim.libxpkg.path\")\n"
            << hooks;
    }
    ~Recipe() { std::error_code ec; fs::remove_all(dir, ec); }
    ExecutionContext context() const {
        ExecutionContext ctx;
        ctx.pkg_name = "api";
        ctx.version = "1.0.0";
        ctx.platform = kWindows ? "windows" : "linux";
        ctx.arch = "amd64";
        ctx.install_dir = dir / "install";
        ctx.args = { dir.generic_string() };
        return ctx;
    }
    // Run `install()`; the hook gets the scratch directory as D.
    HookResult install(const std::optional<HostPorts>& ports = std::nullopt) const {
        auto exec = create_executor(file);
        if (!exec) return { .success = false, .error = exec.error() };
        if (ports) exec->set_host_ports(*ports);
        return exec->run_hook(HookType::Install, context());
    }
};

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// D is the scratch directory, as a Lua string, for the hook below.
constexpr std::string_view kD = "local D = system.xpkg_args()[1] or _RUNTIME.args[1]\n";

std::string hook(std::string_view body) {
    return std::string("function install()\n") + std::string(kD) + std::string(body) + "\nreturn true\nend\n";
}

} // namespace

TEST(ApiFsTest, MkdirWriteReadAndList) {
    Recipe r(hook(R"LUA(
        assert(fs.mkdir(D .. "/a/b/c") == true)
        assert(fs.mkdir(D .. "/a/b/c"))                 -- already there: done
        fs.write(D .. "/a/x/new.txt", "hello\n")       -- parents made
        assert(fs.read(D .. "/a/x/new.txt") == "hello\n")
        local names = {}
        for _, e in ipairs(fs.list(D .. "/a")) do table.insert(names, e.name .. ":" .. e.type) end
        assert(table.concat(names, ",") == "b:dir,x:dir", table.concat(names, ","))
        assert(fs.is_dir(D .. "/a/b") and not fs.is_dir(D .. "/a/x/new.txt") and not fs.is_dir(D .. "/none"))
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

TEST(ApiFsTest, AnActionThatCannotHoldRaisesWithActionPathReasonAndLine) {
    Recipe r(hook(R"LUA(
        fs.write(D .. "/file", "x")
        fs.mkdir(D .. "/file")
    )LUA"));
    auto result = r.install();
    ASSERT_FALSE(result.success);
    EXPECT_NE(result.error.find("fs.mkdir "), std::string::npos) << result.error;
    EXPECT_NE(result.error.find("file"), std::string::npos) << result.error;
    EXPECT_NE(result.error.find("api.lua:10:"), std::string::npos) << "the recipe's line: " << result.error;
}

TEST(ApiFsTest, QueriesRaiseOnlyWhenTheyCannotAnswer) {
    Recipe r(hook(R"LUA(
        local ok, err = pcall(fs.read, D .. "/missing")
        assert(not ok and err:find("fs.read ", 1, true) and err:find("does not exist", 1, true), err)
        local ok2, err2 = pcall(fs.list, D .. "/missing")
        assert(not ok2 and err2:find("does not exist", 1, true), err2)
        fs.write(D .. "/f", "")
        local ok3, err3 = pcall(fs.list, D .. "/f")
        assert(not ok3 and err3:find("is not a directory", 1, true), err3)
        assert(fs.exists(D .. "/f") and not fs.exists(D .. "/g"))
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

TEST(ApiFsTest, RemoveTakesTheTreeAndAMissingPathIsDone) {
    Recipe r(hook(R"LUA(
        fs.write(D .. "/t/a/b.txt", "b")
        fs.remove(D .. "/t")
        assert(not fs.exists(D .. "/t"))
        assert(fs.remove(D .. "/never-was") == true)
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// The destination is the final path: one already there is an error unless
// `replace`; parents are made.
TEST(ApiFsTest, MoveAndCopyNameTheFinalPath) {
    Recipe r(hook(R"LUA(
        fs.write(D .. "/src/inner/f.txt", "f")
        fs.copy(D .. "/src", D .. "/out/copy")
        assert(fs.read(D .. "/out/copy/inner/f.txt") == "f")
        local ok, err = pcall(fs.copy, D .. "/src", D .. "/out/copy")
        assert(not ok and err:find("already exists (pass { replace = true } to replace it)", 1, true), err)
        fs.copy(D .. "/src", D .. "/out/copy", { replace = true })
        fs.move(D .. "/src", D .. "/moved/here")
        assert(not fs.exists(D .. "/src") and fs.read(D .. "/moved/here/inner/f.txt") == "f")
        local ok2, err2 = pcall(fs.move, D .. "/gone", D .. "/x")
        assert(not ok2 and err2:find("fs.move ", 1, true) and err2:find("does not exist", 1, true), err2)
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// The archive's top-level directory moved onto the directory that holds it:
// the source is set aside first, so replacing the destination keeps it.
TEST(ApiFsTest, MoveReplacesADirectoryWithWhatIsInsideIt) {
    Recipe r(hook(R"LUA(
        fs.write(D .. "/dest/pkg-1.0/bin/tool", "tool")
        fs.write(D .. "/dest/stale.txt", "old")
        fs.move(D .. "/dest/pkg-1.0", D .. "/dest", { replace = true })
        assert(fs.read(D .. "/dest/bin/tool") == "tool")
        assert(not fs.exists(D .. "/dest/stale.txt") and not fs.exists(D .. "/dest/pkg-1.0"))
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

TEST(ApiFsTest, SymlinkRaisesWhenTheLinkCannotBeMade) {
    if constexpr (kWindows) GTEST_SKIP() << "symbolic links need a privilege Windows runners may not grant";
    Recipe r(hook(R"LUA(
        fs.write(D .. "/target", "t")
        assert(fs.symlink(D .. "/target", D .. "/link") == true)
        assert(fs.is_symlink(D .. "/link") and fs.readlink(D .. "/link") == D .. "/target")
        local ok, err = pcall(fs.symlink, D .. "/target", D .. "/link")
        assert(not ok and err:find("fs.symlink ", 1, true), err)
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

TEST(ApiFsTest, ChmodSetsTheModeAndIsNothingOnWindows) {
    Recipe r(hook(R"LUA(
        fs.write(D .. "/tool", "#!/bin/sh\n")
        fs.chmod(D .. "/tool", "+x")
        fs.chmod(D .. "/tool", "750")
        local ok, err = pcall(fs.chmod, D .. "/tool", "rwx")
        assert(not ok and err:find("neither octal digits", 1, true), err)
        local ok2, err2 = pcall(fs.chmod, D .. "/none", "755")
        assert(not ok2 and err2:find("does not exist", 1, true), err2)
    )LUA"));
    auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
    if constexpr (!kWindows) {
        const auto perms = fs::status(r.dir / "tool").permissions();
        EXPECT_EQ(perms & fs::perms::all, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec);
    }
}

// Tolerating a failure has one spelling, Lua's own.
TEST(ApiFsTest, PcallIsTheWayToTolerateAFailure) {
    Recipe r(hook(R"LUA(
        local ok = pcall(fs.move, D .. "/absent", D .. "/x")
        assert(not ok)
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// ---- system.exec, system.run ----

TEST(ApiSystemTest, ExecTakesAListOrALineAndRaisesWithTheCommand) {
    const std::string body = kWindows ? R"LUA(
        system.exec({ "cmd.exe", "/d", "/c", "exit 0" })
        system.exec("exit 0")
        local ok, err = pcall(system.exec, { "cmd.exe", "/d", "/c", "exit 3" })
        assert(not ok and err:find("system.exec: cmd.exe /d /c exit 3: exited with 3", 1, true), err)
    )LUA"
        : R"LUA(
        system.exec({ "sh", "-c", "exit 0" })
        system.exec("true && exit 0")
        local ok, err = pcall(system.exec, { "sh", "-c", "exit 3" })
        assert(not ok and err:find("system.exec: sh -c exit 3: exited with 3", 1, true), err)
        local ok2, err2 = pcall(system.exec, "exit 2", { retry = 1 })
        assert(not ok2 and err2:find("exited with 2 (2 attempts)", 1, true), err2)
    )LUA";
    Recipe r(hook(body));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

TEST(ApiSystemTest, ExecRunsInItsDirectoryWithItsEnvironmentAndCanCapture) {
    const std::string body = kWindows ? R"LUA(
        local out = system.exec({ "cmd.exe", "/d", "/c", "cd && echo %XPKG_API%" },
                                { cwd = D, env = { XPKG_API = "v w" }, capture = true })
        assert(out:find("v w", 1, true), out)
    )LUA"
        : R"LUA(
        local out = system.exec({ "sh", "-c", "pwd; printf '%s' \"$XPKG_API\"" },
                                { cwd = D, env = { XPKG_API = "v w" }, capture = true })
        assert(out:find("v w", 1, true), out)
        assert(os.getenv("XPKG_API") == nil)
    )LUA";
    Recipe r(hook(body));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

TEST(ApiSystemTest, RunAnswersEvenWhenTheCommandFails) {
    const std::string body = kWindows ? R"LUA(
        local r = system.run({ "cmd.exe", "/d", "/c", "echo out && exit 4" })
        assert(r.ok == false and r.code == 4 and r.out:find("out", 1, true), tostring(r.code))
        local missing = system.run({ "no-such-program-for-libxpkg" })
        assert(missing.ok == false and missing.code == 127 and missing.error, tostring(missing.error))
    )LUA"
        : R"LUA(
        local r = system.run({ "sh", "-c", "echo out; exit 4" })
        assert(r.ok == false and r.code == 4 and r.out == "out\n", r.out)
        local good = system.run("printf yes")
        assert(good.ok and good.out == "yes")
        local missing = system.run({ "no-such-program-for-libxpkg" })
        assert(missing.ok == false and missing.code == 127 and missing.error, tostring(missing.error))
        local ok, err = pcall(system.run, {})
        assert(not ok and err:find("the command list is empty", 1, true), err)
    )LUA";
    Recipe r(hook(body));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// While the host keeps a hook log, a command's output goes to it.
TEST(ApiSystemTest, ACommandsOutputGoesToTheHookLog) {
    Recipe r(hook(kWindows ? "system.exec({ \"cmd.exe\", \"/d\", \"/c\", \"echo to-the-log\" })"
                           : "system.exec({ \"sh\", \"-c\", \"echo to-the-log\" })"));
    auto exec = create_executor(r.file);
    ASSERT_TRUE(exec.has_value()) << exec.error();
    auto ctx = r.context();
    ctx.hook_log = r.dir / "logs" / "install.log";
    auto result = exec->run_hook(HookType::Install, ctx);
    ASSERT_TRUE(result.success) << result.error;
    EXPECT_NE(read(ctx.hook_log).find("to-the-log"), std::string::npos) << read(ctx.hook_log);
}

// ---- pkginfo.platform, pkginfo.arch, path ----

TEST(ApiPkginfoTest, PlatformAndArchAreTheInstallsInTheFormatsNames) {
    Recipe r(hook(R"LUA(
        assert(pkginfo.platform() == (_RUNTIME.platform))
        assert(pkginfo.arch() == "x86_64", pkginfo.arch())   -- the context said amd64
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// The platform a package is taken from, and the machine's own (0.0.81): an image is for openkal on every system.
TEST(ApiPkginfoTest, ThePackagesPlatformAndTheMachinesAreTwoAnswers) {
    Recipe r(hook(R"LUA(
        assert(pkginfo.platform() == "openkal" and os.host() == "openkal", pkginfo.platform())
        assert(system.platform() == "macosx", system.platform())
    )LUA"));
    auto exec = create_executor(r.file);
    ASSERT_TRUE(exec) << exec.error();
    auto ctx = r.context();
    ctx.platform = "openkal";
    ctx.system = "macosx";
    auto result = exec->run_hook(HookType::Install, ctx);
    EXPECT_TRUE(result.success) << result.error;
    // A host with one platform states no second: the two are the same.
    Recipe same(hook("assert(system.platform() == pkginfo.platform())"));
    auto one = same.install();
    EXPECT_TRUE(one.success) << one.error;
}

TEST(ApiPkginfoTest, PathIsAModuleAndTheCompatGlobalIsTheSameTable) {
    Recipe r(hook(R"LUA(
        local p = import("xim.libxpkg.path")
        assert(p.join("a", "b", "", "c") == "a/b/c")
        assert(p.filename("x/y.tar.gz") == "y.tar.gz" and p.directory("x/y/z") == "x/y")
        assert(p.is_absolute("/a") and p.is_absolute("C:\\a") and not p.is_absolute("a"))
        assert(_G.path == p)
    )LUA"));
    auto result = r.install();
    EXPECT_TRUE(result.success) << result.error;
}

// ---- fs.extract: the host's port ----

TEST(ApiExtractTest, WithoutAPortTheCallSaysSo) {
    Recipe r(hook("fs.extract(D .. \"/a.tar.gz\", D .. \"/out\")"));
    auto result = r.install();
    ASSERT_FALSE(result.success);
    EXPECT_NE(result.error.find("this host gives hooks no extractor"), std::string::npos) << result.error;
}

TEST(ApiExtractTest, ThePortIsCalledWithStripAndItsErrorIsRaised) {
    Recipe r(hook(R"LUA(
        assert(fs.extract(D .. "/a.tar.gz", D .. "/out", { strip = 1 }) == true)
        local ok, err = pcall(fs.extract, D .. "/bad.tar.gz", D .. "/out")
        assert(not ok and err:find("fs.extract ", 1, true) and err:find("not an archive", 1, true), err)
        local ok2, err2 = pcall(fs.extract, D .. "/a.tar.gz", D .. "/out", { strip = -1 })
        assert(not ok2 and err2:find("strip is a whole number", 1, true), err2)
    )LUA"));
    std::vector<std::string> calls;
    HostPorts ports;
    ports.extract = [&](const fs::path& archive, const fs::path& dir, int strip) -> std::optional<std::string> {
        calls.push_back(archive.filename().string() + " -> " + dir.filename().string() + " strip " + std::to_string(strip));
        if (archive.filename() == "bad.tar.gz") return "not an archive";
        return std::nullopt;
    };
    auto result = r.install(ports);
    EXPECT_TRUE(result.success) << result.error;
    ASSERT_EQ(calls.size(), 2u);
    EXPECT_EQ(calls[0], "a.tar.gz -> out strip 1");
    EXPECT_EQ(calls[1], "bad.tar.gz -> out strip 0");
}

// ---- fs.download: the host's port (0.0.80) ----

TEST(ApiDownloadTest, OneFileOrSeveralAreAskedByTheirDigest) {
    Recipe r(hook(R"LUA(
        local h = string.rep("aB", 32)
        assert(fs.download("https://a/one.msi", { sha256 = h }) == "/cache/0")
        assert(fs.download({ GLOBAL = "https://g/one", CN = "https://c/one" }, { sha256 = h }) == "/cache/0")
        local paths = fs.download({ { url = "https://a/one", sha256 = h }, { url = { CN = "https://c/two" }, sha256 = h } })
        assert(#paths == 2 and paths[2] == "/cache/1")
        local ok, err = pcall(fs.download, "https://a/one")
        assert(not ok and err:find("sha256 is what the file is known by", 1, true), err)
        ok, err = pcall(fs.download, { { url = "https://a/one", sha256 = h }, { sha256 = h } })
        assert(not ok and err:find("file 2", 1, true) and err:find("url is an address", 1, true), err)
        ok, err = pcall(fs.download, "https://a/gone", { sha256 = h })
        assert(not ok and err:find("fs.download https://a/gone", 1, true) and err:find("404", 1, true), err)
    )LUA"));
    std::vector<std::string> asked;
    HostPorts ports;
    ports.download = [&](const std::vector<Download>& files) -> std::expected<std::vector<fs::path>, std::string> {
        std::vector<fs::path> paths;
        for (const auto& file : files) {
            if (file.url.ends_with("gone")) return std::unexpected("404");
            EXPECT_EQ(file.sha256.substr(0, 4), "abab");
            asked.push_back(file.url.empty() ? file.mirrors.at("CN") : file.url);
            paths.push_back("/cache/" + std::to_string(paths.size()));
        }
        return paths;
    };
    auto result = r.install(ports);
    EXPECT_TRUE(result.success) << result.error;
    EXPECT_EQ(asked, (std::vector<std::string>{ "https://a/one.msi", "https://c/one", "https://a/one", "https://c/two" }));

    Recipe without(hook("fs.download(\"https://a/one\", { sha256 = string.rep(\"0\", 64) })"));
    auto refused = without.install();
    ASSERT_FALSE(refused.success);
    EXPECT_NE(refused.error.find("this host gives hooks no downloads"), std::string::npos) << refused.error;
}

// ---- spawn: the host's process layer ----
TEST(ApiSpawnTest, TheHostPortRunsSystemAndOsCommands) {
    Recipe r(hook(R"LUA(
        local out = system.run({ "probe", "capture" }, { capture = true }).out
        assert(out == "captured", out)
        system.exec({ "probe", "log" })
        local ok, how, code = os.execute("echo exec")
        assert(ok == true and how == "exit" and code == 0, tostring(ok) .. " " .. tostring(how) .. " " .. tostring(code))
        local io = os.iorun("echo io")
        assert(io == "io-out", io)
    )LUA"));
    std::vector<std::string> calls;
    HostPorts ports;
    ports.spawn = [&](const shell::Command& command, const shell::Streams& streams,
                      const std::function<void(std::string_view)>& log) -> shell::Run {
        const std::string what = command.argv.empty() ? command.line : command.argv.front();
        const char* mode = streams.out == shell::Sink::File ? "file"
                         : streams.out == shell::Sink::Capture ? "capture" : "inherit";
        calls.push_back(what + ":" + mode);
        shell::Run ran;
        ran.status.kind = shell::Status::Kind::Exit;
        ran.status.code = 0;
        if (streams.out == shell::Sink::Capture)
            ran.output = what == "echo io" ? "io-out" : "captured";
        if ((streams.out == shell::Sink::File || streams.err == shell::Sink::File) && log)
            log("logged " + what + "\n");
        return ran;
    };
    auto exec = create_executor(r.file);
    ASSERT_TRUE(exec.has_value()) << exec.error();
    exec->set_host_ports(ports);
    auto ctx = r.context();
    ctx.hook_log = r.dir / "logs" / "install.log";
    const auto result = exec->run_hook(HookType::Install, ctx);
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_EQ(calls.size(), 4u);
    EXPECT_EQ(calls[0], "probe:capture");
    EXPECT_EQ(calls[1], "probe:file");
    EXPECT_EQ(calls[2], "echo exec:file");
    EXPECT_EQ(calls[3], "echo io:capture");
    const std::string log = read(ctx.hook_log);
    EXPECT_NE(log.find("logged echo exec"), std::string::npos) << log;
    EXPECT_NE(log.find("logged probe"), std::string::npos) << log;
}

// A host that keeps its programs' environment apart from its own lends it (libxpkg 0.0.78):
// os.getenv answers from the port, a variable the host removed is absent although this
// process has it, and the C library's answers without the port.
TEST(ApiEnvironmentTest, OsGetenvAnswersFromTheHostPort) {
    Recipe r(hook(R"LUA(
        assert(os.getenv("XPKG_STATED") == "from-host", tostring(os.getenv("XPKG_STATED")))
        assert(os.getenv("PATH") == nil, "the host removed PATH: " .. tostring(os.getenv("PATH")))
    )LUA"));
    std::vector<std::string> asked;
    HostPorts ports;
    ports.getenv = [&](std::string_view name) -> std::optional<std::string> {
        asked.emplace_back(name);
        if (name == "XPKG_STATED") return std::string("from-host");
        return std::nullopt;
    };
    const auto result = r.install(ports);
    ASSERT_TRUE(result.success) << result.error;
    EXPECT_NE(std::ranges::find(asked, "XPKG_STATED"), asked.end());
    EXPECT_NE(std::ranges::find(asked, "PATH"), asked.end());
}

TEST(ApiEnvironmentTest, WithoutThePortOsGetenvIsTheCLibrarys) {
    Recipe r(hook(R"LUA(
        assert(os.getenv("PATH") ~= nil, "PATH")
        assert(os.getenv("XPKG_NO_SUCH_VARIABLE_78") == nil)
        assert(not pcall(os.getenv), "a name is required")
    )LUA"));
    const auto result = r.install();
    ASSERT_TRUE(result.success) << result.error;
}

// io.popen is the C library's popen in Lua's own table: it starts /bin/sh, which the
// system an image runs upon (Windows) does not have. It runs through the port, as
// os.iorun does, and its handle reads what the port captured.
TEST(ApiSpawnTest, IoPopenRunsThroughTheHostPortAndItsHandleReadsTheOutput) {
    Recipe r(hook(R"LUA(
        local f = io.popen("list")
        assert(f ~= nil and io.type(f) == "file", "io.popen answered " .. tostring(f))
        local names = {}
        for line in f:lines() do names[#names + 1] = line end
        assert(#names == 3 and names[1] == "clang.exe" and names[3] == "last", table.concat(names, "|"))
        local ok, how, code = f:close()
        assert(ok == true and how == "exit" and code == 0, tostring(ok) .. tostring(how) .. tostring(code))
        assert(io.type(f) == "closed file")
        assert(not pcall(f.read, f))

        local g = io.popen("list", "r")
        assert(g:read("l") == "clang.exe", "first line")
        assert(g:read("L") == "lld-link.exe\n", "line with its end")
        assert(g:read(2) == "la", "two bytes")
        assert(g:read("a") == "st\n", "the rest")
        assert(g:read("a") == "", "at the end a reads empty")
        assert(g:read("l") == nil, "at the end l reads nil")
        g:close()

        local n = io.popen("number")
        assert(n:read("n") == 42 and n:read("n") == nil)
        n:close()

        local failing = io.popen("fails")
        assert(failing:read("a") == "partial\n", "the output of a failed command is kept")
        local fok, fhow, fcode = failing:close()
        assert(fok == nil and fhow == "exit" and fcode == 3, tostring(fok) .. tostring(fhow) .. tostring(fcode))

        local none, why = io.popen("nostart")
        assert(none == nil and why == "no such program", tostring(none) .. tostring(why))
        local w, wwhy = io.popen("list", "w")
        assert(w == nil and wwhy:find("write mode", 1, true), tostring(wwhy))
        assert(not pcall(io.popen, "list", "x"))
        assert(io.type(42) == nil)
    )LUA"));
    std::vector<std::string> calls;
    HostPorts ports;
    ports.spawn = [&](const shell::Command& command, const shell::Streams& streams,
                      const std::function<void(std::string_view)>&) -> shell::Run {
        const std::string what = command.argv.empty() ? command.line : command.argv.front();
        calls.push_back(what + (streams.out == shell::Sink::Capture ? ":capture" : ":other"));
        shell::Run ran;
        ran.status.kind = shell::Status::Kind::Exit;
        ran.status.code = 0;
        if (what == "list") ran.output = "clang.exe\nlld-link.exe\nlast\n";
        else if (what == "number") ran.output = " 42 x";
        else if (what == "fails") { ran.output = "partial\n"; ran.status.code = 3; }
        else if (what == "nostart") { ran.status.kind = shell::Status::Kind::Failed; ran.status.code = 2; ran.status.message = "no such program"; }
        return ran;
    };
    const auto result = r.install(ports);
    ASSERT_TRUE(result.success) << result.error;
    ASSERT_GE(calls.size(), 5u);
    for (const auto& call : calls)
        if (call.starts_with("nostart") || call.starts_with("list") || call.starts_with("number") || call.starts_with("fails"))
            EXPECT_TRUE(call.ends_with(":capture")) << call;
}
