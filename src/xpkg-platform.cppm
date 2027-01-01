module;

export module mcpplibs.xpkg.platform;
import mcpplibs.xpkg;
import std;

// Platforms (xpkg spec §4.10): what a package is made for. `linux`, `macosx`, `windows` and `openkal` are equals: an ok
// image is no system's program, and a machine may start programs of several of them. Which one a package is taken from
// is an order that an environment states; which of them start here is found out. Both meet in `effective_order`.
export namespace mcpplibs::xpkg::platform {

inline constexpr std::string_view kOpenkal = "openkal";

// A word of a declaration and of a command: the platform of the machine's own system. Records, locks and answers say
// that platform's name. A machine that starts images alone has none, and the word stands for nothing there.
inline constexpr std::string_view kHost = "host";

// The names a recipe's `xpm` and a declaration may use, `host` aside.
std::span<const std::string_view> names();
bool known(std::string_view platform);

// The format a platform's programs are of, on a processor: `ok`, `linux-arm64`.
std::string format_of(std::string_view platform, std::string_view arch);

// The order nobody stated: the machine's own, then images.
std::vector<std::string> default_order();

// The platforms a package may be taken from here, the first one first: `declared` (none: the default), `host` being
// `own` (empty where the machine has none), each once, without those `reachable` denies: no way leads from their
// format to a program this system starts.
std::vector<std::string> effective_order(std::span<const std::string> declared, std::string_view own,
                                         const std::function<bool(std::string_view platform)>& reachable);

struct Choice {
    std::string platform;
    std::string version;
    bool operator==(const Choice&) const = default;
};

// No platform of the order answers the request.
struct None {
    std::vector<std::string> elsewhere;    // the platforms whose table does answer it, sorted
    bool                     listed { false };    // a platform of the order has the package, in other versions
};

// The platform a package is taken from: `stated` alone where a person, a declaration or a record names one, else the
// first of `order` whose table answers. `answer` is the version a platform's table has for the request, by the host's
// grammar of versions and for its architecture; it is asked of platforms the package has a table for.
std::expected<Choice, None> select(const PlatformMatrix& matrix, std::span<const std::string> order, std::string_view stated,
                                   const std::function<std::optional<std::string>(std::string_view platform)>& answer);

}  // namespace mcpplibs::xpkg::platform
