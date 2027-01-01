// Program formats (xpkg spec §3.7): what a file is by its first bytes, and what starts it. Systems that are not here
// are asked as this one is: only the formats differ.
#include <gtest/gtest.h>

import std;
import mcpplibs.xpkg.format;

using namespace mcpplibs::xpkg::format;

namespace {

Kind of(std::string_view bytes) { return recognize(std::as_bytes(std::span{bytes})); }

void put(std::string& bytes, std::size_t at, std::uint32_t value, std::size_t width, bool big = false) {
    if (bytes.size() < at + width) bytes.resize(at + width, '\0');
    for (std::size_t i = 0; i < width; ++i) bytes[at + (big ? width - 1 - i : i)] = static_cast<char>(value >> (8 * i));
}

std::string elf(std::uint8_t system, std::uint16_t machine, bool big = false, char bits = '\2') {
    std::string b {"\x7f" "ELF"};
    b.push_back(bits);
    b.push_back(big ? '\2' : '\1');
    b.push_back('\1');
    b.push_back(static_cast<char>(system));
    b.resize(64, '\0');
    put(b, 16, 3, 2, big);
    put(b, 18, machine, 2, big);
    return b;
}

// A note of openkal's owner: its size, its type, its name.
std::string note(std::uint32_t type) {
    std::string b;
    put(b, 0, 8, 4);
    put(b, 4, 16, 4);
    put(b, 8, type, 4);
    return b + std::string{"OPENKAL\0", 8} + std::string(16, '\0');
}

std::string pe(std::uint16_t machine) {
    std::string b {"MZ"};
    put(b, 60, 0x80, 4);
    b.resize(0x80, '\0');
    b += std::string{"PE\0\0", 4};
    put(b, 0x84, machine, 2);
    return b;
}

using Here = std::vector<std::string>;

const std::vector<std::string> kRun {"${program}", "--argv0=${argv0}", "--", "${file}"};
const std::vector<Runner> kAll {
    {.name = "wine", .runs = {"windows-x86_64", "windows-i686"}, .on = "linux-x86_64", .program = "/w/wine", .command = {"${program}", "${file}"}},
    {.name = "qemu-aarch64", .runs = {"linux-aarch64"}, .on = "linux-x86_64", .program = "/q/qemu-aarch64", .command = {"${program}", "${file}"}},
    {.name = "qemu-x86_64", .runs = {"linux-x86_64"}, .on = "linux-aarch64", .program = "/q/qemu-x86_64", .command = {"${program}", "${file}"}},
    {.name = "linux", .runs = {"linux-${arch}"}, .on = "ok", .program = {}, .command = {}, .kernel = "linux"}};

std::string through(std::string_view format, const Here& here, const std::function<bool(const Runner&)>& usable = {},
                    std::span<const Runner> runners = kAll) {
    const auto found = way(format, here, runners, usable);
    if (!found) return "none";
    return *found | std::views::transform(&Runner::name) | std::views::join_with(std::string_view{" "}) | std::ranges::to<std::string>();
}

} // namespace

TEST(FormatTest, AFileOfEachSystemIsToldByItsFirstBytes) {
    EXPECT_EQ(of(elf(0, 62)), (Kind{Form::native, "Linux", "x86_64", {}}));
    EXPECT_EQ(of(elf(3, 183)), (Kind{Form::native, "Linux", "aarch64", {}}));
    EXPECT_EQ(of(elf(0, 40, false, '\1')), (Kind{Form::native, "Linux", "arm", {}}));
    EXPECT_EQ(of(elf(9, 62)), (Kind{Form::native, "FreeBSD", "x86_64", {}}));
    EXPECT_EQ(of(elf(0, 243, true)), (Kind{Form::native, "Linux", "riscv64", {}}));
    EXPECT_EQ(name_of(of(elf(200, 9999))), "a program for another system");
    EXPECT_EQ(of(pe(0x8664)), (Kind{Form::native, "Windows", "x86_64", {}}));
    EXPECT_EQ(name_of(of(pe(0xaa64))), "a program for Windows (aarch64)");
    EXPECT_EQ(of("MZ and nothing more").system, "DOS");

    std::string mach;
    put(mach, 0, 0xfeedfacf, 4);
    put(mach, 4, 0x0100000c, 4);
    EXPECT_EQ(of(mach), (Kind{Form::native, "macOS", "aarch64", {}}));
    std::string several;
    put(several, 0, 0xcafebabe, 4, true);
    put(several, 4, 2, 4, true);
    EXPECT_EQ(of(several), (Kind{Form::native, "macOS", {}, {}}));
    put(several, 8, 0x01000007, 4, true);
    put(several, 28, 0x0100000c, 4, true);
    EXPECT_EQ(of(several), (Kind{Form::native, "macOS", "x86_64", {}, {"aarch64"}}));
    EXPECT_EQ(name_of(of(several)), "a program for macOS (x86_64, aarch64)");
    std::string java = several;
    put(java, 4, 65, 4, true);
    EXPECT_EQ(of(java), Kind{}) << "a compiled Java class begins with the same bytes";
}

TEST(FormatTest, AnImageIsNoSystemsProgram) {
    auto marked = elf(0, 62);
    std::ranges::copy(std::string_view{"OPENKAL"}, marked.begin() + 9);
    EXPECT_EQ(of(marked), (Kind{Form::image, {}, "x86_64", {}}));
    EXPECT_EQ(of(elf(0, 183) + note(1)), (Kind{Form::image, {}, "aarch64", {}})) << "an older one, by what it requires";
    EXPECT_EQ(of(elf(0, 62) + note(7)), (Kind{Form::native, "Linux", "x86_64", {}})) << "a loader of images is a program of its system";
    EXPECT_EQ(of(std::string{"PK\3\4"} + std::string(26, '\0') + "okb.json...").form, Form::image);
    EXPECT_EQ(of(std::string{"PK\3\4"} + std::string(26, '\0') + "a.txt").form, Form::unknown);
}

TEST(FormatTest, AScriptNamesWhatReadsIt) {
    EXPECT_EQ(of("#!/bin/sh\necho"), (Kind{Form::script, {}, {}, "/bin/sh"}));
    EXPECT_EQ(of("#! /usr/bin/env python3\n").interpreter, "/usr/bin/env");
    EXPECT_EQ(name_of(of("#!/bin/sh")), "a script for /bin/sh");
    for (const auto* one : {"#!\n", "echo a\n", "\tname = \"\xe5\x90\x8d\"\r\n"})
        EXPECT_EQ(name_of(of(one)), "text that does not say what reads it") << one;
}

TEST(FormatTest, AnyBytesHaveAnAnswer) {
    std::mt19937 random {20261223};
    const std::string heads[] = {"", "\x7f" "ELF", "MZ", "#!", std::string{"PK\3\4"}, elf(0, 62) + note(1), pe(0x8664)};
    for (int i = 0; i < 20000; ++i) {
        std::string bytes = heads[random() % std::size(heads)];
        bytes.resize(random() % 200, '\0');
        for (int k = 0; k < 4 && !bytes.empty(); ++k) bytes[random() % bytes.size()] = static_cast<char>(random());
        ASSERT_FALSE(name_of(of(bytes)).empty());
    }
    for (const auto& one : {std::string{}, std::string{"a\0b", 3}, std::string{"\1text"}})
        EXPECT_EQ(name_of(of(one)), "no program that is known here");
}

TEST(FormatTest, AFormatHasOneName) {
    EXPECT_EQ(canonical("linux-aarch64"), "linux-arm64");
    EXPECT_EQ(canonical("linux-arm64"), "linux-arm64");
    EXPECT_EQ(canonical("macosx-arm64"), "macos-arm64");
    EXPECT_EQ(canonical("macos-aarch64"), "macos-arm64");
    EXPECT_EQ(canonical("windows-amd64"), "windows-x86_64");
    for (const auto* other : {"ok", "native", "wasm", "jar", "my-format", "x86_64"}) EXPECT_EQ(canonical(other), other);
}

TEST(FormatTest, AFileIsOfTheFormatItsBytesSay) {
    EXPECT_EQ(format_of({Form::native, "Windows", "x86_64", {}}), "windows-x86_64");
    EXPECT_EQ(format_of({Form::native, "Linux", "aarch64", {}}), "linux-arm64");
    EXPECT_EQ(format_of({Form::native, "macOS", "aarch64", {}}), "macos-arm64");
    EXPECT_EQ(format_of({Form::image, {}, "x86_64", {}}), "ok");
    // Of several processors, the one that is here.
    const Kind both {Form::native, "macOS", "x86_64", {}, {"aarch64"}};
    EXPECT_EQ(format_of(both, Here{"macos-arm64"}), "macos-arm64");
    EXPECT_EQ(format_of(both, Here{"macos-x86_64"}), "macos-x86_64");
    EXPECT_EQ(format_of(both, Here{"linux-x86_64"}), "macos-x86_64");
    for (const auto& none : {Kind{Form::script, {}, {}, "/bin/sh"}, Kind{}, Kind{Form::native, "macOS", {}, {}}})
        EXPECT_TRUE(format_of(none).empty());
}

TEST(FormatTest, TheSameProgramIsStartedOnEachSystemByWhatIsThere) {
    // The system itself; a runner on the same kernel; a runner in a machine that has the kernel it needs.
    EXPECT_EQ(through("windows-x86_64", {"windows-x86_64"}), "");
    EXPECT_EQ(through("windows-x86_64", {"linux-x86_64"}), "wine");
    EXPECT_EQ(through("windows-x86_64", {"macos-x86_64", "ok"}), "wine linux");
    // Another processor takes one more, and a machine has the processor that is here.
    EXPECT_EQ(through("windows-x86_64", {"macos-arm64", "ok"}), "wine qemu-x86_64 linux");
    EXPECT_EQ(through("windows-x86_64", {"linux-aarch64"}), "wine qemu-x86_64") << "another spelling of the processor is the same";
    EXPECT_EQ(through("linux-x86_64", {"windows-x86_64", "ok"}), "linux");
    EXPECT_EQ(through("linux-aarch64", {"windows-x86_64", "ok"}), "qemu-aarch64 linux");
    EXPECT_EQ(through("native", {"ok"}), "");
    EXPECT_EQ(through("ok", {"ok"}), "");
    EXPECT_EQ(through("openbsd-x86_64", {"linux-x86_64"}), "none");
}

TEST(FormatTest, OnlyWhatCanBeUsedIsOnTheWay) {
    EXPECT_EQ(through("windows-x86_64", {"linux-x86_64"}, [](const Runner& r) { return r.name != "wine"; }), "none");
    EXPECT_EQ(through("linux-x86_64", {"windows-x86_64", "ok"}, [](const Runner& r) { return r.kernel.empty(); }), "none");
    // Of two as near the first; and a kernel of its own only where no program does it, however long the way.
    std::vector<Runner> more {{.name = "mine", .runs = {"windows-x86_64"}, .on = "linux-x86_64", .program = "/m", .command = {}}};
    more.append_range(kAll);
    EXPECT_EQ(through("windows-x86_64", {"linux-x86_64"}, {}, more), "mine");
    more = {{.name = "machine", .runs = {"a-x"}, .on = "ok", .program = {}, .command = {}, .kernel = "a"},
            {.name = "one", .runs = {"a-x"}, .on = "b-x", .program = "/1", .command = {}},
            {.name = "two", .runs = {"b-x"}, .on = "here-x", .program = "/2", .command = {}}};
    EXPECT_EQ(through("a-x", {"here-x", "ok"}, {}, more), "one two");
    // Runners that start one another lead nowhere, and that is found out.
    more = {{.name = "a", .runs = {"a-x"}, .on = "b-x", .program = "/a", .command = {}},
            {.name = "b", .runs = {"b-x"}, .on = "a-x", .program = "/b", .command = {}}};
    EXPECT_EQ(through("a-x", {"here-x"}, {}, more), "none");
}

// An image and a Linux program on a page, on a phone and on a computer: what differs is what the system starts itself.
TEST(FormatTest, AnImageAndALinuxProgramOnEachKindOfSystem) {
    const std::vector<Runner> brought {
        {.name = "okrun", .runs = {"ok"}, .on = "linux-x86_64", .program = "/r/okrun", .command = kRun},
        {.name = "okbc", .runs = {"linux-arm64"}, .on = "ok", .program = "/r/okbc.oke", .command = {"${program}", "run", "${file}"}}};
    const auto words = [&](std::string_view format, const Here& here) {
        const auto found = way(format, here, brought);
        return found ? command(*found, "/p/tool", "tool") : std::vector<std::string>{"none"};
    };
    using Words = std::vector<std::string>;
    const Here page {"ok"}, phone {"linux-arm64"}, computer {"linux-x86_64"};
    EXPECT_EQ(words("ok", page), (Words{"/p/tool"}));
    EXPECT_EQ(words("linux-arm64", page), (Words{"/r/okbc.oke", "run", "/p/tool"}));
    EXPECT_EQ(words("linux-arm64", phone), (Words{"/p/tool"}));
    EXPECT_EQ(words("ok", phone), (Words{"none"})) << "this loader is for another processor";
    EXPECT_EQ(words("ok", computer), (Words{"/r/okrun", "--argv0=tool", "--", "/p/tool"}));
    EXPECT_EQ(words("linux-arm64", computer), (Words{"/r/okrun", "--argv0=/r/okbc.oke", "--", "/r/okbc.oke", "run", "/p/tool"}));
    // A machine is for its owner to start.
    EXPECT_TRUE(command(*way("linux-x86_64", Here{"windows-x86_64", "ok"}, kAll), "/p/tool", "tool").empty());
}
