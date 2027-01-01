#include "app_repos.hpp"
#include "fs/fs.hpp"

// App repository configuration -- see app_repos.hpp.

namespace AppRepos {

namespace {

// The package repositories every Zanop image may use by default.
// A distro can override the list at build time with -DZANOP_APP_REPOS=...
// (a comma-separated string); the default copy in distro/apprepos.conf is
// still the recommended way to configure them.
#ifdef ZANOP_APP_REPOS
const char* const BUILD_REPOS = ZANOP_APP_REPOS;
#endif

const char* const DEFAULT_REPOS[] = {
    "packages.zanop-technologies.cc.cd",
    "gitland.cc.cd",
};

// Repositories that must never be accepted: `redland-src` is an unrelated
// repository that happens to live next to the Zanop trees.
const char* const REFUSED_REPOS[] = {
    "redland-src",
};

bool equal_ci(const char* a, const char* b) {
    if (a == nullptr || b == nullptr) return false;
    while (*a != '\0' && *b != '\0') {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = static_cast<char>(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z') cb = static_cast<char>(cb - 'A' + 'a');
        if (ca != cb) return false;
        ++a; ++b;
    }
    return *a == *b;
}

void copy_text(char* dst, int capacity, const char* src) {
    int i = 0;
    if (src != nullptr) {
        for (; src[i] != '\0' && i + 1 < capacity; ++i) dst[i] = src[i];
    }
    dst[i] = '\0';
}

bool host_matches(const char* host, const char* const list[], int list_len) {
    for (int i = 0; i < list_len; ++i) {
        if (equal_ci(host, list[i])) return true;
    }
    return false;
}

bool host_is_allowed(const char* host) {
    if (host_matches(host, REFUSED_REPOS,
                     static_cast<int>(sizeof(REFUSED_REPOS) / sizeof(REFUSED_REPOS[0])))) {
        return false;
    }
    if (host_matches(host, DEFAULT_REPOS,
                     static_cast<int>(sizeof(DEFAULT_REPOS) / sizeof(DEFAULT_REPOS[0])))) {
        return true;
    }
#ifdef ZANOP_APP_REPOS
    for (const char* p = BUILD_REPOS; *p != '\0'; ) {
        const char* begin = p;
        while (*p != '\0' && *p != ',') ++p;
        const char* end = p;
        while (begin < end && (*begin == ' ' || *begin == '\t')) ++begin;
        while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (begin < end) {
            char url[MAX_URL];
            int n = 0;
            for (const char* q = begin; q < end && n + 1 < MAX_URL; ++q) url[n++] = *q;
            url[n] = '\0';
            char allowed_host[MAX_URL];
            if (host_of(url, allowed_host, sizeof(allowed_host)) &&
                equal_ci(host, allowed_host)) return true;
        }
        if (*p == ',') ++p;
    }
#endif
    return false;
}

} // anonymous namespace

bool host_of(const char* url, char* out, std::uint32_t out_size) {
    if (url == nullptr || out == nullptr || out_size == 0) return false;
    const char* start = url;
    // Skip a scheme ("https://") but not a port ("host:443").
    for (const char* p = url; *p != '\0' && *p != '/'; ++p) {
        if (*p == ':' && p[1] == '/' && p[2] == '/') {
            start = p + 3;
            break;
        }
    }
    // Host runs to the first '/', ':' or '?'.
    std::uint32_t n = 0;
    for (const char* p = start; *p != '\0' && *p != '/' && *p != ':' && *p != '?'; ++p) {
        if (n + 1 >= out_size) return false;
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        out[n++] = c;
    }
    // Strip a trailing dot ("gitland.cc.cd.").
    while (n > 0 && out[n - 1] == '.') --n;
    out[n] = '\0';
    return n > 0;
}

bool is_refused(const char* url) {
    char host[MAX_URL];
    if (!host_of(url, host, sizeof(host))) return false;
    const int refused_count =
        static_cast<int>(sizeof(REFUSED_REPOS) / sizeof(REFUSED_REPOS[0]));
    for (int i = 0; i < refused_count; ++i) {
        if (equal_ci(host, REFUSED_REPOS[i])) return true;
    }
    // A refused name can also appear with a suffix or as part of the full URL
    // ("redland-src" is not a host here), so check the whole URL as well.
    if (url != nullptr) {
        for (const char* p = url; *p != '\0'; ++p) {
            for (int i = 0; i < refused_count; ++i) {
                if (equal_ci(p, REFUSED_REPOS[i])) return true;
            }
        }
    }
    return false;
}

bool is_allowed(const char* url) {
    char host[MAX_URL];
    if (!host_of(url, host, sizeof(host))) return false;
    if (is_refused(url)) return false;
    return host_is_allowed(host);
}

void defaults(Config& out) {
    out = Config{};
    out.from_file = false;
#ifdef ZANOP_APP_REPOS
    // A comma-separated build-time list overrides the built-in defaults; each
    // entry still goes through the same host/refusal rules as the file.
    for (const char* p = BUILD_REPOS; *p != '\0' && out.count < MAX_REPOS; ) {
        const char* begin = p;
        while (*p != '\0' && *p != ',') ++p;
        const char* end = p;
        while (begin < end && (*begin == ' ' || *begin == '\t')) ++begin;
        while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
        if (begin < end) {
            char url[MAX_URL];
            int n = 0;
            for (const char* q = begin; q < end && n + 1 < MAX_URL; ++q) url[n++] = *q;
            url[n] = '\0';
            char host[MAX_URL];
            if (host_of(url, host, sizeof(host)) && !is_refused(url) &&
                host_is_allowed(host)) {
                copy_text(out.repos[out.count].url, MAX_URL, url);
                copy_text(out.repos[out.count].host, MAX_URL, host);
                out.repos[out.count].enabled = true;
                ++out.count;
            }
        }
        if (*p == ',') ++p;
    }
#else
    const int count = static_cast<int>(sizeof(DEFAULT_REPOS) / sizeof(DEFAULT_REPOS[0]));
    for (int i = 0; i < count && i < MAX_REPOS; ++i) {
        copy_text(out.repos[i].url, MAX_URL, DEFAULT_REPOS[i]);
        copy_text(out.repos[i].host, MAX_URL, DEFAULT_REPOS[i]);
        out.repos[i].enabled = true;
        ++out.count;
    }
#endif
}

int parse(const char* text, std::uint32_t text_len, Config& out, int* rejected) {
    out = Config{};
    if (rejected != nullptr) *rejected = 0;
    if (text == nullptr) return 0;

    std::uint32_t pos = 0;
    while (pos < text_len) {
        // One line [pos, line_end).
        std::uint32_t line_end = pos;
        while (line_end < text_len && text[line_end] != '\n') ++line_end;
        std::uint32_t begin = pos;
        pos = (line_end < text_len) ? line_end + 1 : text_len;

        // Trim leading/trailing whitespace.
        while (begin < line_end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r')) ++begin;
        while (line_end > begin && (text[line_end - 1] == ' ' || text[line_end - 1] == '\t' || text[line_end - 1] == '\r')) --line_end;
        // Comments and blank lines.
        if (begin == line_end || text[begin] == '#') continue;

        bool enabled = true;
        if (text[begin] == '!') {
            enabled = false;
            ++begin;
        }
        if (line_end - begin >= 3 && text[begin] == 'o' && text[begin + 1] == 'f' && text[begin + 2] == 'f' &&
            (begin + 3 == line_end || text[begin + 3] == ' ' || text[begin + 3] == '\t')) {
            enabled = false;
            begin += 3;
            while (begin < line_end && (text[begin] == ' ' || text[begin] == '\t')) ++begin;
        }
        if (begin == line_end) continue;

        char url[MAX_URL];
        std::uint32_t n = 0;
        for (std::uint32_t i = begin; i < line_end; ++i) {
            if (text[i] == ' ' || text[i] == '\t') break;   // a note may follow
            if (n + 1 >= MAX_URL) return -1;                // line too long
            url[n++] = text[i];
        }
        url[n] = '\0';

        char host[MAX_URL];
        if (!host_of(url, host, sizeof(host))) continue; // an empty/garbled entry
        if (is_refused(url)) {
            if (rejected != nullptr) ++*rejected;
            continue;                                 // never accept an unrelated repo
        }
        // Only built-in/build-configured package repositories are accepted:
        // unrelated repositories such as redland-src are dropped.
        if (!host_is_allowed(host)) {
            if (rejected != nullptr) ++*rejected;
            continue;
        }
        // Duplicate host: keep the first entry.
        bool duplicate = false;
        for (int i = 0; i < out.count; ++i) {
            if (equal_ci(out.repos[i].host, host)) { duplicate = true; break; }
        }
        if (duplicate) continue;
        if (out.count >= MAX_REPOS) return -1;        // too many repositories
        copy_text(out.repos[out.count].url, MAX_URL, url);
        copy_text(out.repos[out.count].host, MAX_URL, host);
        out.repos[out.count].enabled = enabled;
        ++out.count;
    }
    return out.count;
}

std::uint32_t format(const Config& in, char* out, std::uint32_t out_size) {
    if (out == nullptr || out_size == 0) return 0;
    std::uint32_t n = 0;
    const char header[] =
        "# Zanop app repositories\n"
        "# Copy this file to your distro and edit the list below.\n"
        "# One repository per line; '#' comments; prefix '!' or 'off' to disable.\n";
    for (std::uint32_t i = 0; i < sizeof(header) - 1; ++i) {
        if (n + 1 >= out_size) return 0;
        out[n++] = header[i];
    }
    for (int i = 0; i < in.count; ++i) {
        if (!in.repos[i].enabled) {
            if (n + 2 >= out_size) return 0;
            out[n++] = '!';
        }
        const char* url = in.repos[i].url;
        for (int j = 0; url[j] != '\0'; ++j) {
            if (n + 2 >= out_size) return 0;
            out[n++] = url[j];
        }
        if (n + 1 >= out_size) return 0;
        out[n++] = '\n';
    }
    out[n] = '\0';
    return n;
}

// ---------------------------------------------------------------------------
// The in-effect configuration
// ---------------------------------------------------------------------------
namespace {
Config g_config = {};
bool g_loaded = false;
} // anonymous namespace

void reload() {
    Config parsed;
    defaults(parsed);
    // A distro's copy of the config takes over when present; a missing or
    // unusable file keeps the defaults.
    if (FS::is_mounted()) {
        char text[1024];
        std::size_t bytes = 0;
        if (FS::read_file(CONFIG_PATH, reinterpret_cast<std::uint8_t*>(text),
                          sizeof(text) - 1, bytes)) {
            text[bytes] = '\0';
            Config from_file;
            int rejected = 0;
            if (parse(text, static_cast<std::uint32_t>(bytes), from_file, &rejected) > 0) {
                from_file.from_file = true;
                parsed = from_file;
            }
        }
    }
    g_config = parsed;
    g_loaded = true;
}

const Config& config() {
    if (!g_loaded) reload();
    return g_config;
}

} // namespace AppRepos