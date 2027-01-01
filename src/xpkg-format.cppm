module;

export module mcpplibs.xpkg.format;
import mcpplibs.xpkg;
import std;

// Program formats (xpkg spec §3.7): what a file is, by its first bytes, and what starts it here. Functions of their
// arguments: no file is opened, no process started and no system asked, so a host, a build tool and an environment
// give one answer for one question (xlings, mcpp and luban had one each).
export namespace mcpplibs::xpkg::format {

inline constexpr std::string_view kOk = "ok";           // an openkal image, or several in one file
inline constexpr std::string_view kNative = "native";   // whatever the system here starts itself

enum class Form : std::uint8_t {
    image,      // an ok image, or several in one file: it runs wherever its loader does
    native,     // a program of one system
    script,     // text that names what reads it
    text,       // and that does not
    unknown,
};

struct Kind {
    Form        form { Form::unknown };
    std::string system;                  // of a native one: `Linux`, `macOS`, `Windows`, ...
    std::string processor;               // by its usual name: `x86_64`, `aarch64`; empty: not told, or several
    std::string interpreter;             // of a script
    std::vector<std::string> also {};    // the other processors one file is for
    bool operator==(const Kind&) const = default;
};

// What a file is. `head`: its first bytes, kHead of them or all there are. What the file is given to is not asked.
inline constexpr std::size_t kHead = 4096;
Kind recognize(std::span<const std::byte> head);

// What the file is, for a person: `a program for Windows (x86_64)`.
std::string name_of(const Kind& kind);

// A format's one name (§3.7): the system as the format names it and the processor as the format's table writes it
// (`linux-aarch64` and `macosx-arm64` are `linux-arm64` and `macos-arm64`). Any other name is returned as it is.
std::string canonical(std::string_view format);

// The format of a file: `windows-x86_64`, `linux-arm64`, `ok`; empty for what has none (a script, or what is not
// known). Of a file for several processors, the one that is among `here` where there is one.
std::string format_of(const Kind& kind, std::span<const std::string> here = {});

// What starts programs of some formats and is itself of one; or a kernel, which a machine of its own runs.
struct Runner {
    std::string              name;       // for a person: `okrun`
    std::vector<std::string> runs;       // the formats it starts; `${arch}` is the processor here
    std::string              on;         // the format it is of itself
    std::string              program;    // its file
    std::vector<std::string> command;    // the command a package declares for it (§3.6)
    std::string              kernel {};  // or a kernel, by its name: only what has machines starts one
    std::string              package {}; // what brings it
    bool operator==(const Runner&) const = default;
};

// The runners from the program's own to the one that is started here, where the system starts programs of the formats
// `here` itself: as few as can be, and a kernel only where no program does it, however many that takes. Empty where the
// program needs none; nothing where no runner that is `usable` leads here.
std::optional<std::vector<Runner>> way(std::string_view format, std::span<const std::string> here,
                                       std::span<const Runner> runners,
                                       const std::function<bool(const Runner&)>& usable = {});

// The words that start `file`, called by the name `argv0`, by that way; the program's own arguments follow them. A way
// with a kernel in it has none: the machine is for its owner to start.
std::vector<std::string> command(std::span<const Runner> way, std::string_view file, std::string_view argv0);

}  // namespace mcpplibs::xpkg::format

module :private;

namespace mcpplibs::xpkg::format {

namespace {

struct Head {
    std::span<const std::byte> bytes;

    std::string_view text() const { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }
    bool has(std::size_t at, std::string_view what) const { return at <= bytes.size() && text().substr(at).starts_with(what); }
    std::uint32_t number(std::size_t at, std::size_t width, bool big = false) const {
        if (at + width > bytes.size()) return 0;
        std::uint32_t value = 0;
        for (std::size_t i = 0; i < width; ++i)
            value = value << 8 | std::to_integer<std::uint32_t>(bytes[at + (big ? i : width - 1 - i)]);
        return value;
    }
};

struct Named { std::uint32_t number; std::string_view name; };

template <std::size_t N>
std::string named(const Named (&names)[N], std::uint32_t number) {
    const auto it = std::ranges::find(names, number, &Named::number);
    return it == std::end(names) ? std::string{} : std::string{it->name};
}

constexpr Named kElfSystem[]  = {{0, "Linux"}, {3, "Linux"}, {2, "NetBSD"}, {6, "Solaris"}, {9, "FreeBSD"}, {12, "OpenBSD"}};
constexpr Named kMachMachine[] = {{0x01000007, "x86_64"}, {0x0100000c, "aarch64"}, {7, "x86"}, {12, "arm"}};
constexpr Named kPeMachine[]  = {{0x14c, "x86"}, {0x8664, "x86_64"}, {0xaa64, "aarch64"}, {0x1c4, "arm"}};

// Whether an image's note is there: what it requires (openkal clause 12.4), which no other program states. A
// loader of images has a note of the same owner and another type.
bool requires_openkal(const Head& h) {
    constexpr std::string_view owner {"OPENKAL\0", 8};
    for (auto at = h.text().find(owner); at != std::string_view::npos; at = h.text().find(owner, at + 1))
        if (at >= 12 && h.number(at - 12, 4) == owner.size() && h.number(at - 4, 4) == 1) return true;
    return false;
}

Kind elf(const Head& h) {
    const bool big = h.number(5, 1) == 2;
    const auto* arch = find_arch_by_elf(static_cast<std::uint16_t>(h.number(18, 2, big)), h.number(4, 1) == 1 ? 32 : 64);
    const auto processor = arch ? std::string{arch->name} : std::string{};
    // The mark of an image, where a system's program has nothing (openkal clause 12.2); older ones have the note.
    if (h.has(9, "OPENKAL") || requires_openkal(h)) return {Form::image, {}, processor, {}};
    const auto system = named(kElfSystem, h.number(7, 1));
    return {Form::native, system.empty() ? "another system" : system, processor, {}};
}

std::optional<Kind> mach(const Head& h) {
    for (const auto& [magic, big] : {std::pair{0xfeedfacfu, false}, {0xfeedfaceu, false}, {0xfeedfacfu, true}, {0xfeedfaceu, true}})
        if (h.number(0, 4, big) == magic) return Kind{Form::native, "macOS", named(kMachMachine, h.number(4, 4, big)), {}};
    // Several in one file. A compiled Java class begins with the same four bytes and has a large number next.
    // Each has a row in a table: the processor first, in 20 bytes, or in 32 where a part may lie further than 4 GB.
    for (const auto& [magic, row] : {std::pair{0xcafebabeu, 20uz}, {0xcafebabfu, 32uz}}) {
        const auto many = h.number(4, 4, true);
        if (h.number(0, 4, true) != magic || many >= 20) continue;
        Kind out {Form::native, "macOS", {}, {}};
        for (std::size_t i = 0; i < many; ++i) {
            auto one = named(kMachMachine, h.number(8 + i * row, 4, true));
            if (!one.empty()) (out.processor.empty() ? out.processor : out.also.emplace_back()) = std::move(one);
        }
        return out;
    }
    return std::nullopt;
}

Kind pe(const Head& h) {
    const auto at = h.number(60, 4);
    if (!h.has(at, std::string_view{"PE\0\0", 4})) return {Form::native, "DOS", {}, {}};
    return {Form::native, "Windows", named(kPeMachine, h.number(at + 4, 2)), {}};
}

// Text of any encoding that keeps the letters of ASCII: nothing in it but what is written, and what moves the place.
bool text(const Head& h) {
    return !h.bytes.empty() && std::ranges::none_of(h.text(), [](char c) {
        return static_cast<unsigned char>(c) < 0x20 && !std::string_view{"\t\n\r\f\x1b"}.contains(c);
    });
}

Kind script(const Head& h) {
    std::string line;
    for (const auto b : h.bytes.subspan(2)) {
        const char c = static_cast<char>(b);
        if (c == '\n' || c == '\r' || c == '\0') break;
        line.push_back(c);
    }
    const auto from = line.find_first_not_of(" \t");
    if (from == line.npos) return {text(h) ? Form::text : Form::unknown, {}, {}, {}};
    return {Form::script, {}, {}, line.substr(from, line.find_first_of(" \t", from) - from)};
}

// Several images in one file: an archive that lists them, or holds one first.
bool bundle(const Head& h) {
    return h.has(0, "PK\x03\x04") && (h.text().contains("okb.json") || h.text().contains(".oke"));
}

std::string lower(std::string_view s) {
    return s | std::views::transform([](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c == ' ' ? '-' : c; })
             | std::ranges::to<std::string>();
}

// The processor of `<system>-<processor>`, by the architecture's name; empty for a name of another shape.
std::string processor_of(std::string_view format) {
    const auto at = format.rfind('-');
    if (at == format.npos || at == 0) return {};
    const auto* arch = find_arch(format.substr(at + 1));
    return arch ? std::string{arch->name} : std::string{};
}

std::string replaced(std::string word, std::string_view what, std::string_view by) {
    for (auto at = word.find(what); at != word.npos; at = word.find(what, at + by.size())) word.replace(at, what.size(), by);
    return word;
}

}  // namespace

Kind recognize(std::span<const std::byte> head) {
    const Head h {head};
    if (h.has(0, "\x7f" "ELF")) return elf(h);
    if (bundle(h)) return {Form::image, {}, {}, {}};
    if (h.has(0, "MZ")) return pe(h);
    if (h.has(0, "#!")) return script(h);
    if (const auto m = mach(h)) return *m;
    if (text(h)) return {Form::text, {}, {}, {}};
    return {};
}

std::string name_of(const Kind& kind) {
    auto on = kind.processor.empty() ? std::string{} : std::format(" ({}", kind.processor);
    for (const auto& one : kind.also) on += ", " + one;
    if (!on.empty()) on += ")";
    switch (kind.form) {
        case Form::image:   return "an ok image" + on;
        case Form::native:  return std::format("a program for {}{}", kind.system, on);
        case Form::script:  return std::format("a script for {}", kind.interpreter);
        case Form::text:    return "text that does not say what reads it";
        case Form::unknown: break;
    }
    return "no program that is known here";
}

std::string canonical(std::string_view format) {
    const auto processor = processor_of(format);
    if (processor.empty()) return std::string{format};
    const auto system = format.substr(0, format.rfind('-'));
    return std::format("{}-{}", system == "macosx" ? "macos" : system, processor == "aarch64" ? "arm64" : processor);
}

std::string format_of(const Kind& kind, std::span<const std::string> here) {
    for (const auto& other : kind.also)
        if (auto one = format_of({kind.form, kind.system, other, {}}); std::ranges::contains(here, one, canonical)) return one;
    if (kind.form == Form::image) return std::string{kOk};
    if (kind.form != Form::native || kind.processor.empty()) return {};
    return canonical(std::format("{}-{}", lower(kind.system), kind.processor));
}

std::optional<std::vector<Runner>> way(std::string_view format, std::span<const std::string> here,
                                       std::span<const Runner> runners, const std::function<bool(const Runner&)>& usable) {
    constexpr std::size_t kKernel = 100;    // more than any way without one is long
    struct Found { std::size_t far { 0 }; std::vector<Runner> by; };
    std::string processor;
    for (const auto& one : here)
        if (processor = processor_of(one); !processor.empty()) break;
    const auto starts_here = [&](const std::string& one) { return one == kNative || std::ranges::contains(here, one, canonical); };
    const auto runs = [&](const Runner& r, std::string_view one) {
        return std::ranges::any_of(r.runs, [&](const std::string& f) { return canonical(replaced(f, "${arch}", processor)) == one; });
    };
    // The nearest format first, and each once: what it is reached by then is the shortest there is.
    std::map<std::string, Found> open {{canonical(format), {}}};
    std::set<std::string>        closed;
    while (!open.empty()) {
        const auto nearest = std::ranges::min_element(open, {}, [](const auto& one) { return one.second.far; });
        const auto [at, found] = *nearest;
        open.erase(nearest);
        if (starts_here(at)) return found.by;
        closed.insert(at);
        for (const auto& r : runners) {
            const auto on = canonical(r.on);
            if (closed.contains(on) || !runs(r, at) || (usable && !usable(r))) continue;
            const auto far = found.far + (r.kernel.empty() ? 1 : kKernel);
            if (const auto old = open.find(on); old != open.end() && old->second.far <= far) continue;
            auto by = found.by;
            by.push_back(r);
            open.insert_or_assign(on, Found{far, std::move(by)});
        }
    }
    return std::nullopt;
}

std::vector<std::string> command(std::span<const Runner> way, std::string_view file, std::string_view argv0) {
    std::vector<std::string> words {std::string{file}};
    auto called = std::string{argv0};
    for (const auto& r : way) {
        if (!r.kernel.empty()) return {};
        std::vector<std::string> outer;
        for (const auto& word : r.command)
            outer.push_back(replaced(replaced(replaced(word, "${program}", r.program), "${file}", words.front()), "${argv0}", called));
        outer.insert(outer.end(), words.begin() + 1, words.end());
        words = std::move(outer);
        called = r.program;
    }
    return words;
}

}  // namespace mcpplibs::xpkg::format
