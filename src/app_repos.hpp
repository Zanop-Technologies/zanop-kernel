#ifndef APP_REPOS_HPP
#define APP_REPOS_HPP

// App repository configuration.
//
// The distro's app/package repositories are configurable **by default by
// copying the shipped config to your distro** (see distro/apprepos.conf and
// /etc/apprepos.conf): the list of repository hosts is data, not code, so a
// downstream distro edits the copy and the kernel uses it unchanged.
//
// The default configuration lists the two Zanop package repositories:
//
//     packages.zanop-technologies.cc.cd
//     gitland.cc.cd
//
// Anything else is refused: `redland-src` in particular is an unrelated
// repository and is never accepted, even if it is written into the config.
// Repos are matched by host name (scheme/path/suffix are ignored) so an
// entry can be `https://gitland.cc.cd` or `gitland.cc.cd` alike.

#include "types.hpp"

namespace AppRepos {

constexpr int MAX_REPOS = 8;
constexpr int MAX_URL = 128;
constexpr int MAX_NOTE = 96;

// Config file the kernel reads, and that a distro can replace/copy over.
// (In the default image the file is seeded from the shipped template.)
constexpr const char* CONFIG_PATH = "/etc/apprepos.conf";

struct Repo {
    char url[MAX_URL];      // as configured: host, or scheme://host[/path]
    char host[MAX_URL];     // normalized host name (lower-case, no scheme/path)
    bool enabled;
};

struct Config {
    Repo repos[MAX_REPOS];
    int count;
    bool from_file;         // true: parsed from CONFIG_PATH; false: defaults
};

// The built-in default list: the two Zanop package repositories.
void defaults(Config& out);

// The config in effect: CONFIG_PATH when present and valid, defaults otherwise.
const Config& config();

// Reload the in-effect config (re-reads CONFIG_PATH).  Used at boot and after a
// distro copies its own config into place.
void reload();

// Parse a config text into `out`.  Format: one repository per line; `#`
// starts a comment; blank lines are ignored; a leading `!` or `off` disables
// an entry (`!gitland.cc.cd`).  Lines that name a refused repository
// (e.g. `redland-src`) are dropped, and `rejected` counts them.
// Returns the number of accepted entries (>= 0), or -1 on bad input (too many
// repositories, line too long).
int parse(const char* text, std::uint32_t text_len, Config& out,
          int* rejected = nullptr);

// True when `url` names a repository this kernel accepts (host matches one of
// the default package repositories).  `redland-src` and anything unknown are
// false.
bool is_allowed(const char* url);

// True when `url` is explicitly refused (the unrelated `redland-src` repo).
bool is_refused(const char* url);

// Normalize `url` to its lower-case host name (strips scheme, port, path and a
// trailing dot).  Returns false when the result is empty or too long.
bool host_of(const char* url, char* out, std::uint32_t out_size);

// Render the config as the text format above (used to seed the file and by
// tools).  Returns bytes written, 0 when `out_size` is too small.
std::uint32_t format(const Config& in, char* out, std::uint32_t out_size);

} // namespace AppRepos

#endif