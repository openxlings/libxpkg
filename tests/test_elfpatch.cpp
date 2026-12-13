#include <gtest/gtest.h>
#include <cstdlib>
#include <mutex>
#include "support/min_elf.hpp"

import std;
import mcpplibs.xpkg;
import mcpplibs.xpkg.executor;

using namespace mcpplibs::xpkg;
namespace fs = std::filesystem;

// elfpatch decides what it would change from the files, then asks the host's
// ELF writer (the `elf` port, 0.0.73), and hands back facts and an outcome
// (design 2026-11-27 §9.3, xlings#741 UP-L1). The host judges them.

namespace {

constexpr std::uint16_t kX86_64 = 62;
constexpr std::uint16_t kAarch64 = 183;

struct Scratch {
    fs::path dir = fs::temp_directory_path() / ("xpkg-elfpatch-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    Scratch() { fs::create_directories(dir / "install"); fs::create_directories(dir / "empty-path"); }
    ~Scratch() { std::error_code ec; fs::remove_all(dir, ec); }
    fs::path recipe(std::string_view body) const {
        auto file = dir / "elfpatch-probe.lua";
        std::ofstream(file) << body;
        return file;
    }
    ExecutionContext context() const {
        ExecutionContext ctx;
        ctx.pkg_name = "elfpatch-probe";
        ctx.version = "1.0.0";
        ctx.platform = "linux";
        ctx.arch = "x86_64";
        ctx.install_dir = dir / "install";
        ctx.bin_dir = dir / "empty-path";
        return ctx;
    }
};

// An ELF port that writes nothing and records what it was asked: a file has an
// interpreter when its bytes hold the one write_min_elf64 gives a file that has
// one.
struct FakeElf {
    std::mutex lock;
    std::vector<std::pair<fs::path, ElfEdits>> edits;
    std::vector<std::vector<fs::path>> batches;
    bool fail_shrink = false;
    bool with_edit_many = true;

    static bool has_interpreter(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), {});
        return bytes.find("/lib64/ld-linux-x86-64.so.2") != std::string::npos;
    }

    HostPorts ports() {
        HostPorts out;
        out.elf.read = [this](const fs::path& file) -> std::expected<ElfFacts, std::string> {
            ElfFacts facts;
            if (has_interpreter(file)) facts.interpreter = "/lib64/ld-linux-x86-64.so.2";
            facts.machine = 62;
            facts.bits = 64;
            return facts;
        };
        out.elf.edit = [this](const fs::path& file, const ElfEdits& e) -> std::expected<std::string, std::string> {
            std::lock_guard guard(lock);
            if (fail_shrink && e.rpath && e.rpath->shrink) return std::unexpected("cannot shrink");
            edits.emplace_back(file, e);
            return "in-place";
        };
        if (with_edit_many)
            out.elf.edit_many = [this](std::span<const std::pair<fs::path, ElfEdits>> jobs) {
                std::vector<std::expected<std::string, std::string>> answers;
                std::vector<fs::path> batch;
                for (const auto& [file, e] : jobs) {
                    batch.push_back(file);
                    answers.push_back(out_edit(file, e));
                }
                std::lock_guard guard(lock);
                batches.push_back(std::move(batch));
                return answers;
            };
        return out;
    }

    std::expected<std::string, std::string> out_edit(const fs::path& file, const ElfEdits& e) {
        std::lock_guard guard(lock);
        if (fail_shrink && e.rpath && e.rpath->shrink) return std::unexpected("cannot shrink");
        edits.emplace_back(file, e);
        return "in-place";
    }
};

constexpr std::string_view kHeader =
    "package = { spec = \"2\", name = \"elfpatch-probe\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
    "local elfpatch = import(\"xim.libxpkg.elfpatch\")\n";

} // namespace

TEST(ElfpatchOutcomeTest, FilesToPatchAndNoElfWriterIsAFailureThatNamesIt) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    write_min_elf64(s.dir / "loader" / "ld.so", kX86_64, false, 0);
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install() elfpatch.set({ interpreter = \"" + (s.dir / "loader" / "ld.so").generic_string() +
        "\" }) return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    ASSERT_TRUE(exec->run_hook(HookType::Install, s.context()).success);
    auto r = exec->apply_elfpatch_auto(s.context());
    ASSERT_TRUE(r.success) << r.error;
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->outcome, "failed");
    EXPECT_EQ(r.elfpatch->tool_missing, "the host's ELF writer");
    EXPECT_NE(r.elfpatch->reason.find("the host's ELF writer is needed to patch 1 file(s)"), std::string::npos)
        << r.elfpatch->reason;
    EXPECT_EQ(r.elfpatch->patched, 0);
}

// Nothing to patch: no writer is needed, and its absence is no failure.
TEST(ElfpatchOutcomeTest, NothingToPatchNeedsNoElfWriter) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    write_min_elf64(s.dir / "loader" / "ld.so", kX86_64, false, 0);
    std::ofstream(s.dir / "install" / "README") << "text, not ELF";
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install() elfpatch.set({ interpreter = \"" + (s.dir / "loader" / "ld.so").generic_string() +
        "\" }) return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    ASSERT_TRUE(exec->run_hook(HookType::Install, s.context()).success);
    auto r = exec->apply_elfpatch_auto(s.context());
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->outcome, "done");
    EXPECT_TRUE(r.elfpatch->tool_missing.empty());
}

// A recipe that names a file to change is told when it cannot be changed.
TEST(ElfpatchOutcomeTest, AnExplicitCallWithoutAnElfWriterFailsTheHook) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install()\n"
        "    elfpatch.set_interpreter(\"" + (s.dir / "install" / "bin" / "app").generic_string() + "\", \"/lib64/ld.so\")\n"
        "    return true\n"
        "end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    auto r = exec->run_hook(HookType::Install, s.context());
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error.find("elfpatch.set_interpreter: the host's ELF writer is needed to change 1 file(s)"), std::string::npos)
        << r.error;
    EXPECT_NE(r.error.find("elfpatch-probe.lua:4"), std::string::npos) << "the recipe's line: " << r.error;
}

// What is left alone is counted by why: facts for the host's machine rule.
TEST(ElfpatchOutcomeTest, LeftAloneFilesAreCountedByWhy) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    FakeElf fake;
    write_min_elf64(s.dir / "loader" / "ld.so", kX86_64, false, 0);
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    write_min_elf64(s.dir / "install" / "prebuilds" / "arm64.node", kAarch64, false, 1);
    write_min_elf64(s.dir / "install" / "bin" / "static", kX86_64, false, 0);
    write_min_elf64(s.dir / "install" / "bin" / "listed", kX86_64, true, 1);
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install() elfpatch.set({ interpreter = \"" + (s.dir / "loader" / "ld.so").generic_string() +
        "\", skip = { \"bin/listed\" } }) return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    exec->set_host_ports(fake.ports());
    ASSERT_TRUE(exec->run_hook(HookType::Install, s.context()).success);
    auto r = exec->apply_elfpatch_auto(s.context());
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->outcome, "done");
    EXPECT_EQ(r.elfpatch->scanned, 4);
    EXPECT_EQ(r.elfpatch->patched, 1);
    EXPECT_EQ(r.elfpatch->skipped_foreign, 1);
    EXPECT_EQ(r.elfpatch->skipped_static, 1);
    EXPECT_EQ(r.elfpatch->skipped_listed, 1);
    EXPECT_EQ(r.output, "4 1 0");
}

// Not applicable is skipped, with the reason.
TEST(ElfpatchOutcomeTest, NoLoaderProviderIsSkippedAndSaysWhy) {
    Scratch s;
    auto exec = create_executor(s.recipe(std::string(kHeader) + "function install() return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    ASSERT_TRUE(exec->run_hook(HookType::Install, s.context()).success);
    auto r = exec->apply_elfpatch_auto(s.context());
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->outcome, "skipped");
#if defined(_WIN32)
    EXPECT_NE(r.elfpatch->reason.find("Windows"), std::string::npos) << r.elfpatch->reason;
#else
    EXPECT_EQ(r.elfpatch->reason, "no runtime dependency provides a loader");
#endif
}

// The machine of the install decides which files are foreign when no loader
// file can be read (the table of architectures, not a guess at a name).
TEST(ElfpatchOutcomeTest, TheInstallsArchDecidesForeignWithoutALoaderFile) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    FakeElf fake;
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    write_min_elf64(s.dir / "install" / "bin" / "app-arm", kAarch64, true, 1);
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install() elfpatch.set({ interpreter = \"/lib/no-such-loader.so\" }) return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    exec->set_host_ports(fake.ports());
    auto ctx = s.context();
    ctx.arch = "arm64";  // an alias: the table knows it is aarch64
    ASSERT_TRUE(exec->run_hook(HookType::Install, ctx).success);
    auto r = exec->apply_elfpatch_auto(ctx);
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->skipped_foreign, 1);
    EXPECT_EQ(r.elfpatch->patched, 1);
}

// A recipe with no install hook (spec 3's declarative install: the host places
// the payload) is patched from the node's context: its runtime dependency's
// loader, as a hook-driven install would be.
TEST(ElfpatchOutcomeTest, ADeclarativeInstallIsPatchedFromTheNodesContext) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    FakeElf fake;
    write_min_elf64(s.dir / "loader" / "ld.so", kX86_64, false, 0);
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    auto exec = create_executor(s.recipe(
        "package = { spec = \"3\", name = \"elfpatch-probe\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    ASSERT_FALSE(exec->has_hook(HookType::Install));
    exec->set_host_ports(fake.ports());
    auto ctx = s.context();
    ctx.runtime_deps_list = {"xim:glibc@2.39"};
    ctx.deps_exports["xim:glibc@2.39"] = DepExport{.loader = (s.dir / "loader" / "ld.so").generic_string()};
    auto r = exec->apply_elfpatch_auto(ctx);
    ASSERT_TRUE(r.success) << r.error;
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->outcome, "done") << r.elfpatch->reason;
    EXPECT_EQ(r.elfpatch->patched, 1);
}

// One write per file, however many things it is given, and the files of a patch
// go to the host together: the interpreter and the search path of an executable
// are one edit, a library's search path is a DT_RUNPATH, an executable's DT_RPATH.
TEST(ElfpatchPortTest, AFilesChangesAreOneEditAndTheFilesOneBatch) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    FakeElf fake;
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    write_min_elf64(s.dir / "install" / "lib" / "libx.so", kX86_64, false, 1);
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install() elfpatch.set({ interpreter = \"/store/ld.so\", rpath = \"/store/lib\", shrink = true }) return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    exec->set_host_ports(fake.ports());
    ASSERT_TRUE(exec->run_hook(HookType::Install, s.context()).success);
    auto r = exec->apply_elfpatch_auto(s.context());
    ASSERT_TRUE(r.success) << r.error;
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->outcome, "done") << r.elfpatch->reason;
    EXPECT_EQ(r.elfpatch->patched, 2);
    EXPECT_EQ(r.elfpatch->failed, 0);
    ASSERT_GE(fake.batches.size(), 1u);
    EXPECT_EQ(fake.batches.front().size(), 2u) << "the two files went to the host as one batch";
    bool exe = false, lib = false;
    for (const auto& [file, e] : fake.edits) {
        if (e.rpath && e.rpath->shrink) continue;   // the shrink follows the write
        ASSERT_TRUE(e.rpath.has_value()) << file;
        EXPECT_NE(e.rpath->value.find("/install/lib"), std::string::npos) << e.rpath->value;
        if (file.filename() == "app") {
            exe = true;
            EXPECT_TRUE(e.rpath->force_rpath) << "an executable's search path is DT_RPATH";
            ASSERT_TRUE(e.interpreter.has_value());
            EXPECT_EQ(*e.interpreter, "/store/ld.so");
        } else {
            lib = true;
            EXPECT_FALSE(e.rpath->force_rpath) << "a library's is DT_RUNPATH";
            EXPECT_FALSE(e.interpreter.has_value());
        }
    }
    EXPECT_TRUE(exe && lib);
    EXPECT_EQ(std::ranges::count_if(fake.edits, [](const auto& job) { return job.second.rpath && job.second.rpath->shrink; }), 2)
        << "the shrink was asked of both files, after they were written";
}

// A host without edit_many gets the files one by one; a failure is the file's own.
TEST(ElfpatchPortTest, ABatchTheHostCannotTakeRunsFileByFile) {
#if !defined(__linux__)
    GTEST_SKIP() << "the ELF patch path runs on linux hosts only";
#endif
    Scratch s;
    FakeElf fake;
    fake.with_edit_many = false;
    fake.fail_shrink = true;
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    auto exec = create_executor(s.recipe(std::string(kHeader) +
        "function install() elfpatch.set({ interpreter = \"/store/ld.so\", rpath = \"/store/lib\", shrink = true }) return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    exec->set_host_ports(fake.ports());
    ASSERT_TRUE(exec->run_hook(HookType::Install, s.context()).success);
    auto r = exec->apply_elfpatch_auto(s.context());
    ASSERT_TRUE(r.elfpatch.has_value());
    EXPECT_EQ(r.elfpatch->patched, 1);
    EXPECT_EQ(r.elfpatch->failed, 0) << "a shrink that failed does not fail the patch";
}

// elf.read and elf.edit of the hook environment: the host's port, named by its words.
TEST(ElfpatchPortTest, TheHookEnvironmentsElfModuleCarriesTheChangesToThePort) {
    Scratch s;
    FakeElf fake;
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    const auto app = (s.dir / "install" / "bin" / "app").generic_string();
    auto exec = create_executor(s.recipe(
        "package = { spec = \"3\", name = \"elfpatch-probe\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
        "local elf = import(\"xim.libxpkg.elf\")\n"
        "function install()\n"
        "    local way = elf.edit(\"" + app + "\", { interpreter = \"/x/ld.so\", soname = \"libz.so.1\",\n"
        "        rpath = { add = \"/a:/b\", kind = \"rpath\", shrink = true },\n"
        "        needed = { add = { \"libfirst.so\" }, remove = { \"libold.so\" }, replace = { libp = \"libq\" } } })\n"
        "    local facts = elf.read(\"" + app + "\")\n"
        "    local answers = elf.edit_many({ { file = \"" + app + "\", interpreter = \"/y/ld.so\" } })\n"
        "    print(way, facts.interpreter, facts.bits, facts.machine, answers[1].way)\n"
        "    return true\n"
        "end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    exec->set_host_ports(fake.ports());
    auto r = exec->run_hook(HookType::Install, s.context());
    ASSERT_TRUE(r.success) << r.error;
    EXPECT_NE(r.output.find("in-place\t/lib64/ld-linux-x86-64.so.2\t64\t62\tin-place"), std::string::npos) << r.output;
    ASSERT_GE(fake.edits.size(), 2u);
    const auto& e = fake.edits.front().second;
    EXPECT_EQ(e.interpreter.value_or(""), "/x/ld.so");
    EXPECT_EQ(e.soname.value_or(""), "libz.so.1");
    ASSERT_TRUE(e.rpath.has_value());
    EXPECT_EQ(e.rpath->mode, ElfRpath::Mode::add);
    EXPECT_EQ(e.rpath->value, "/a:/b");
    EXPECT_TRUE(e.rpath->force_rpath);
    EXPECT_TRUE(e.rpath->shrink);
    EXPECT_EQ(e.add_needed, (std::vector<std::string>{"libfirst.so"}));
    EXPECT_EQ(e.remove_needed, (std::vector<std::string>{"libold.so"}));
    ASSERT_EQ(e.replace_needed.size(), 1u);
    EXPECT_EQ(e.replace_needed[0].first, "libp");
    EXPECT_EQ(e.replace_needed[0].second, "libq");
}

TEST(ElfpatchPortTest, ChangesThatAreNotOnesAreRefusedNamingThem) {
    Scratch s;
    FakeElf fake;
    write_min_elf64(s.dir / "install" / "bin" / "app", kX86_64, true, 1);
    const auto app = (s.dir / "install" / "bin" / "app").generic_string();
    const auto fails = [&](std::string_view call, std::string_view message) {
        auto exec = create_executor(s.recipe(
            "package = { spec = \"3\", name = \"elfpatch-probe\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
            "local elf = import(\"xim.libxpkg.elf\")\n"
            "function install() " + std::string(call) + " return true end\n"));
        ASSERT_TRUE(exec.has_value()) << exec.error();
        exec->set_host_ports(fake.ports());
        auto r = exec->run_hook(HookType::Install, s.context());
        EXPECT_FALSE(r.success) << call;
        EXPECT_NE(r.error.find(message), std::string::npos) << call << " -> " << r.error;
    };
    fails("elf.edit(\"" + app + "\", { rpth = {} })", "there is no change 'rpth'");
    fails("elf.edit(\"" + app + "\", { rpath = { set = \"a\", add = \"b\" } })", "rpath states one of set, add, remove");
    fails("elf.edit(\"" + app + "\", { rpath = { set = \"a\", kind = \"both\" } })", "rpath.kind is");
    fails("elf.edit(\"" + app + "\", { needed = { add = \"libx\" } })", "needed.add is not what it names");
    fails("elf.edit(\"" + app + "\", { interpreter = 3 })", "interpreter is a string");
}

// A host that lent no port: the names are there, and a call is an error of its own.
TEST(ElfpatchPortTest, AHostThatLentNoElfPortErrorsAtTheCall) {
    Scratch s;
    auto exec = create_executor(s.recipe(
        "package = { spec = \"3\", name = \"elfpatch-probe\", xpm = { linux = { [\"1.0.0\"] = {} } } }\n"
        "local elf = import(\"xim.libxpkg.elf\")\n"
        "function install() elf.read(\"/nowhere\") return true end\n"));
    ASSERT_TRUE(exec.has_value()) << exec.error();
    auto r = exec->run_hook(HookType::Install, s.context());
    EXPECT_FALSE(r.success);
    EXPECT_NE(r.error.find("this host gives hooks no ELF reader"), std::string::npos) << r.error;
}
