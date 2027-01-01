# App repositories

**Last Updated:** January 1, 2027

**Author:** John Adman

## What this is

Zanop's app/package repositories are **configured by default by copying the
shipped configuration to your distro** — the list is data, not code, so a
downstream distro edits its copy and the kernel uses it unchanged.

| Default repository host             | What it is                   |
| ----------------------------------- | ---------------------------- |
| `packages.zanop-technologies.cc.cd` | Zanop package repository     |
| `gitland.cc.cd`                     | Zanop package/git repository |

These are the only accepted repositories. Anything else is refused, in
particular **`redland-src`**, which is an unrelated repository and is never
accepted even when written into the configuration.

## Files

| File                     | Role                                                                  |
| ------------------------ | --------------------------------------------------------------------- |
| `distro/apprepos.conf`   | The default configuration template to copy to your distro.            |
| `/etc/apprepos.conf`     | The configuration the kernel reads at boot (`AppRepos::CONFIG_PATH`). |
| `src/app_repos.hpp/.cpp` | The parser, the defaults and the accept/refuse rules.                 |

At boot the filesystem seeds `/etc/apprepos.conf` from the default list
(only when the file is missing, so a distro's own copy is kept across
reboots), and `AppRepos::reload()` loads it. If the file is absent or holds
no usable entries, the built-in defaults are used.

## Optional network boot override

For a net/distribution build, the same list can be overridden at compile
time so a distro ships its own default without editing the binary:

```sh
make ZANOP_APP_REPOS="repo1.example,repo2.example"
```

(A comma-separated list; only the accepted package repositories are kept.)
When unset, the defaults above are used.

## Format

```
# Comment lines start with '#'. Blank lines are ignored.
packages.zanop-technologies.cc.cd
gitland.cc.cd

# Disable an entry with a leading '!' or 'off':
!gitland.cc.cd
```

- One repository per line, written as a host name or a full URL
  (`https://gitland.cc.cd` and `gitland.cc.cd` are the same host; scheme,
  port, path and a trailing dot are ignored).
- Entries naming a refused repository (`redland-src`) or any unknown host
  are dropped and counted as rejected.
- Duplicates keep the first entry.

## Testing

`make test-app-repos` runs `tests/test_app_repos.cpp`: defaults, host
normalization, parsing, disabling, refusal of `redland-src`, and the
format round-trip.
