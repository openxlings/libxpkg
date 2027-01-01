module;

export module mcpplibs.xpkg.format;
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
