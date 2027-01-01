// Host test for the app-repository configuration (src/app_repos.cpp):
// defaults, host normalization, config parsing, the refused unrelated repo
// (redland-src), and rendering/round-trip of the text format.
#include "../src/app_repos.hpp"

// Stubs: the module only touches the filesystem in reload(); the parser and
// helpers above it are pure.
namespace FS {
bool is_mounted() { return false; }
bool read_file(const char*, std::uint8_t*, std::size_t, std::size_t&) { return false; }
} // namespace FS

extern "C" int printf(const char* format, ...);
static int checks = 0, failures = 0;
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (0)

using namespace AppRepos;

static int strlen_text(const char* s) { int n = 0; while (s[n] != '\0') ++n; return n; }
static bool same(const char* a, const char* b) {
    while (*a != '\0' && *b != '\0') { if (*a != *b) return false; ++a; ++b; }
    return *a == *b;
}

int main() {
    // --- built-in defaults: the two Zanop package repos ---
    Config d;
    defaults(d);
    CHECK(d.count == 2);
    CHECK(same(d.repos[0].url, "packages.zanop-technologies.cc.cd"));
    CHECK(same(d.repos[1].url, "gitland.cc.cd"));
    CHECK(d.repos[0].enabled && d.repos[1].enabled);
    CHECK(!d.from_file);

    // --- host normalization ---
    char host[MAX_URL];
    CHECK(host_of("https://GitLand.CC.cd/some/path", host, sizeof(host)));
    CHECK(same(host, "gitland.cc.cd"));
    CHECK(host_of("gitland.cc.cd:443", host, sizeof(host)));
    CHECK(same(host, "gitland.cc.cd"));
    CHECK(host_of("gitland.cc.cd.", host, sizeof(host)));
    CHECK(same(host, "gitland.cc.cd"));
    CHECK(!host_of("", host, sizeof(host)));
    CHECK(!host_of("https://", host, sizeof(host)));

    // --- allowed / refused ---
    CHECK(is_allowed("packages.zanop-technologies.cc.cd"));
    CHECK(is_allowed("https://packages.zanop-technologies.cc.cd/repo"));
    CHECK(is_allowed("gitland.cc.cd"));
    CHECK(is_allowed("https://gitland.cc.cd"));
    CHECK(!is_allowed("redland-src"));
    CHECK(!is_allowed("https://redland-src.gitland.cc.cd"));
    CHECK(!is_allowed("example.com"));
    CHECK(is_refused("redland-src"));
    CHECK(is_refused("https://redland-src"));
    CHECK(is_refused("https://gitland.cc.cd/redland-src"));
    CHECK(!is_refused("gitland.cc.cd"));
    CHECK(!is_refused("packages.zanop-technologies.cc.cd"));

    // --- parsing a distro-style config ---
    const char* text =
        "# distro repos\n"
        "\n"
        "gitland.cc.cd\n"                                  // enabled
        "https://packages.zanop-technologies.cc.cd   # main\n" // enabled, comment after
        "redland-src\n"                                    // refused: dropped
        "!gitland.cc.cd\n"                                 // duplicate, ignored
        "off packages.zanop-technologies.cc.cd\n"          // duplicate, ignored
        "example.com\n";                                   // unknown: rejected
    Config parsed;
    int rejected = 0;
    const int n = parse(text, static_cast<std::uint32_t>(strlen_text(text)), parsed, &rejected);
    CHECK(n == 2);
    CHECK(parsed.count == 2);
    CHECK(same(parsed.repos[0].host, "gitland.cc.cd"));
    CHECK(parsed.repos[0].enabled);
    CHECK(same(parsed.repos[1].host, "packages.zanop-technologies.cc.cd"));
    CHECK(parsed.repos[1].enabled);
    CHECK(rejected == 2);                              // redland-src + example.com

    // Disabling with '!' / 'off'.
    const char* dis = "!gitland.cc.cd\n";
    Config dcfg;
    CHECK(parse(dis, static_cast<std::uint32_t>(strlen_text(dis)), dcfg) == 1);
    CHECK(dcfg.count == 1 && !dcfg.repos[0].enabled);
    const char* dis2 = " off   packages.zanop-technologies.cc.cd\n";
    Config dcfg2;
    CHECK(parse(dis2, static_cast<std::uint32_t>(strlen_text(dis2)), dcfg2) == 1);
    CHECK(dcfg2.count == 1 && !dcfg2.repos[0].enabled);

    // A config that contains only refused/unknown repos yields zero entries;
    // the caller then keeps the defaults.
    const char* bad = "redland-src\nfoo.example\n";
    Config bcfg;
    CHECK(parse(bad, static_cast<std::uint32_t>(strlen_text(bad)), bcfg) == 0);
    CHECK(bcfg.count == 0);

    // --- format round trip ---
    char out[512];
    const std::uint32_t len = format(parsed, out, sizeof(out));
    CHECK(len > 0);
    CHECK(out[len] == '\0');
    Config back;
    CHECK(parse(out, len, back) == 2);
    CHECK(same(back.repos[0].host, "gitland.cc.cd"));
    CHECK(same(back.repos[1].host, "packages.zanop-technologies.cc.cd"));

    // A small output buffer refuses rather than truncates.
    char tiny[8];
    CHECK(format(parsed, tiny, sizeof(tiny)) == 0);

    // --- the in-effect config falls back to the defaults without a file ---
    reload();
    CHECK(config().count == 2 && !config().from_file);
    CHECK(same(config().repos[1].host, "gitland.cc.cd"));

    if (failures == 0) {
        printf("test_app_repos: %d checks passed\n", checks);
        return 0;
    }
    printf("test_app_repos: %d of %d checks FAILED\n", failures, checks);
    return 1;
}