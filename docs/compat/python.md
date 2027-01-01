# Python on Zanop

**Last Updated:** January 1, 2027

**Decision:** long term, Python on Zanop means CPython, built against the
in-tree musl and run as an ordinary ring-3 program. `kpy`, the interpreter
behind the `py` command, stays as the small scripting language inside the
kernel. It will not grow into a full Python.

**Status:** `kpy` works today. CPython is not ported; the work is tracked in
[#95](https://github.com/Zanop-Technologies/zanop-kernel/issues/95). Statements
below about the kernel were checked against the source at `e02e701`, and
statements about CPython against its 3.14 branch. Nothing here has been
confirmed by running CPython on Zanop.

## Why both exist

| | `kpy` | CPython |
| --- | --- | --- |
| Command | `py <script.py>` | `python` |
| Runs in | the kernel (ring 0), on its own stack | a user process (ring 3) |
| Source | `src/tools/kpy.cpp`, written for Zanop | upstream, with as few patches as possible |
| Needs | nothing beyond the kernel image | musl, the POSIX layer and a mounted filesystem holding the stdlib |
| Language | a subset: no tuples, generators or `with` | all of Python 3 |
| Modules | `sys`, `os`, `math`, `time` (partial), local `.py` files | the standard library, in stages (see below) |
| Good for | shell glue, boot and recovery scripts, self-tests | real programs and third-party pure-Python code |

Growing `kpy` into a full Python would mean reimplementing the language, the
standard library and their edge cases, in ring 0, where an interpreter bug is a
kernel bug. CPython already has all of that. In the other direction, CPython
cannot replace `kpy`: it needs a working filesystem, process loader and libc,
which are exactly what may be missing on a fresh or damaged system.

Rules that follow from this:

- `py` always means `kpy` and `python` always means CPython. Neither falls back
  to the other, so a script never changes interpreter silently.
- `kpy` accepts bug fixes and small features that shell scripts need. Features
  outside that (packages, generators, `async`, a larger stdlib) belong to
  CPython.
- Where `kpy` supports something, it should behave as CPython does, so that a
  `kpy` script also runs under `python`. Known differences are listed with the
  `py` command in `COMMANDLIST.md`.

## What CPython needs from the kernel

### Prerequisite issues

"First run" means `python -c 'print(1+1)'` plus a script that uses `json`, `os`
and `sys`, which is the acceptance test of #95.

| Issue | What CPython uses it for | First run? |
| --- | --- | --- |
| [#89](https://github.com/Zanop-Technologies/zanop-kernel/issues/89) address spaces, scheduler | Isolation, and `mmap` for the object allocator, which takes 1 MiB arenas | Yes. The mechanism is on `main`; its memory limits are too small (next section) |
| [#90](https://github.com/Zanop-Technologies/zanop-kernel/issues/90) static ELF loader | Loading the `python` binary | Yes. Static images load on `main`; the size limit is too small (next section) |
| [#91](https://github.com/Zanop-Technologies/zanop-kernel/issues/91) `getrandom` | Hash seed at startup, `random`, `secrets` | Yes: without it, or a readable `/dev/urandom`, startup aborts |
| [#91](https://github.com/Zanop-Technologies/zanop-kernel/issues/91) signals | `KeyboardInterrupt`, the `signal` module | No, but Ctrl-C does not work without it |
| [#91](https://github.com/Zanop-Technologies/zanop-kernel/issues/91) `futex`, `clone` | `threading`, `concurrent.futures` | No, as long as nothing starts a thread |
| [#92](https://github.com/Zanop-Technologies/zanop-kernel/issues/92) clocks, sleep, file times | `time`, `datetime.now()`, and `.pyc` checks based on the source's timestamp | No, if `.pyc` files ship without sources. `time.time()` raises `OSError` until then |
| [#93](https://github.com/Zanop-Technologies/zanop-kernel/issues/93) `fork`, `pipe`, `poll`, `epoll` | `subprocess`, `select`, `asyncio` | No |
| [#94](https://github.com/Zanop-Technologies/zanop-kernel/issues/94) sockets | `socket`, `http`, `urllib`, `asyncio` | No |

Dynamic linking is not a prerequisite. The plan is one static binary, so
extension modules are linked in rather than loaded from `.so` files.

"No threads" describes what runs, not how it is built. CPython has had no
`--without-threads` option since 3.7. The build uses musl's pthreads as usual,
and `threading.Thread.start()` fails until `clone` and `futex` exist.

### Limits to raise that no issue covers yet

These are fixed limits in the current code. The first four block the first run,
whatever the state of the issues above.

| Limit today | Where | What CPython needs |
| --- | --- | --- |
| Executables larger than 64 KiB are refused | `k_exec()` in `src/posix/kernel_backend.cpp` | Several MiB. For scale, the code segment of the x86-64 macOS 3.14 library is 5.4 MiB before any extension module |
| A 32 KiB stack that never grows. `STACK_MAX_PAGES` reserves 256 KiB, but nothing maps the rest | `load_elf()` in `src/process_vm.cpp` | 1 MiB. Cross-built for musl, CPython 3.14 assumes a stack of that size and sets its recursion limits by it, so a smaller one ends in a page fault and not in `RecursionError` |
| 16 MiB of user pages shared by all processes | `USER_MAX_PAGES` in `src/memory/vmem.hpp` | The image, stack and heap of each `python` process. Pages should come from free RAM rather than a static pool |
| `run` does not parse quotes, does not NUL-terminate its arguments, and takes at most 8 entries. It then calls `wait4`, which does not block | `src/shell/shell.cpp`, `k_wait()` | `python -c 'print(1+1)'` needs correct `argv`, and the shell has to wait for the program to end |
| The image and `brk` heap share 32 MiB, and the whole user region is under 64 MiB | `HEAP_LIMIT`, `STACK_TOP` in `src/process_vm.hpp` | Enough to start; too small for real programs |
| Every `read()` loads the whole file into the kernel heap first | `k_read()` in `src/posix/kernel_backend.cpp` | Partial reads. Small modules work without them, a stdlib archive does not |
| Paths are limited to 47 characters | `NAME_SIZE` in `src/fs/fs.cpp`, `PATH_LIMIT` in `src/posix/posix_types.hpp` | The VFS below already takes 255. See the layout section for how to live with 47 at first |
| `execve` ignores the environment it is given | `k_exec()` | `PYTHONPATH`, `PYTHONHOME`, `PYTHONHASHSEED` |

For bring-up only, a hash seed of 0 avoids the need for randomness. Because the
environment is dropped, `PYTHONHASHSEED=0` has no effect today; a test build has
to set `use_hash_seed = 1` and `hash_seed = 0` in its `PyConfig`. This makes
hashes predictable and must not ship.

## Build approach

### Version and source

- Target **CPython 3.14**. It gets bug fixes now and security fixes until about
  October 2030. Move to a newer minor version deliberately, not by tracking
  upstream.
- Vendor the release tarball the way libc++ is vendored: the archive and a
  `SHA256SUMS` file under `third_party/cpython/dist/`, unpacked into `obj/`, with
  no network access during the build. Keep Zanop changes as separate patch files.
- CPython is under the PSF License, which the FSF lists as GPL-compatible. Add
  its text to `LICENSES/third_party/` and keep the notices of the code bundled
  with it. Optional libraries are reviewed one by one; GNU readline is not used.
- PEP 11 does not list x86-64 musl as a supported platform. Distributions such
  as Alpine do ship CPython on musl, but fixing what breaks here is our job.

### Cross-compiling

The existing `make musl-libc` output (`obj/musl-zanop/`) is the C library, and
`src/user_link.ld` places the program in the user region. CPython is C, so
libc++ is not needed.

1. Build or install a host Python of the same version. CPython's cross build
   requires one through `--with-build-python`, to freeze modules and compile
   `.pyc` files.
2. Write a compiler wrapper that applies the flags `user-programs/hello` uses:
   the musl include directories, `-mcmodel=large -mno-red-zone
   -fno-stack-protector -fno-pic -fno-pie`, and a static link with `crt1.o`,
   `crti.o`, `crtn.o` and `libc.a`. `-mcmodel=large` is required because user
   programs are linked at `0x40000400000`. Every library linked into `python`
   needs the same flags.
3. Configure. This is the starting point, not a tested command line:

   ```sh
   MODULE_BUILDTYPE=static CONFIG_SITE=config.site-zanop \
   ./configure --build="$(./config.guess)" --host=x86_64-linux-musl \
       --with-build-python=/path/to/python3.14 \
       --prefix=/ --disable-test-modules --with-ensurepip=no
   ```

   `MODULE_BUILDTYPE=static` links the extension modules into the binary.
   `config.site-zanop` answers the checks that cannot run on the build machine;
   `ac_cv_file__dev_ptmx=no` and `ac_cv_file__dev_ptc=no` are mandatory.
4. Turn off modules the kernel cannot support with a `*disabled*` section in
   `Modules/Setup.local`.

`configure` tests what musl declares, not what the kernel implements. A function
it finds can still return `ENOSYS` on Zanop, and CPython handles that for some
calls and not for others. So run the same binary on Linux under `strace` first
and compare the calls it makes with the switch in `posix::syscall()`.

The `linux-musl` triplet also means `sys.platform` is `"linux"`. Keep that at
first: it matches the system call ABI, and much Python code tests for it. Scripts
can recognise Zanop with `os.uname().sysname`.

### Layout on disk

- The binary is installed as `/bin/python`, the stdlib under `/lib/python3.14/`.
- Ship `.pyc` files next to where their sources would be (`compileall -b`) and
  leave the `.py` files out. This needs no compile step at startup, no writes and
  no file times.
- The short prefix matters while paths stop at 47 characters.
  `/lib/python3.14/json/decoder.pyc` is 32 characters, while the usual
  `/lib/python3.14/json/__pycache__/decoder.cpython-314.pyc` is 56. In a 3.14
  stdlib of 557 modules (without tests, Tk and IDLE), 27 are still too long in
  the short form, and the build should report them rather than drop them
  silently.
- A single `/lib/python314.zip`, which CPython also searches by default, is
  tidier. It has to wait for partial reads, and its entries must be stored
  uncompressed unless `zlib` is built in.

## Which stdlib modules ship first

Each stage is usable on its own, and a later stage starts when its prerequisites
are merged.

**Stage 1: first run (#95).** Limits raised, `getrandom` available.

- Always part of the interpreter: `sys`, `builtins`, `posix`, `_io`, `_codecs`,
  `_collections`, `_functools`, `itertools`, `errno`, `time`, `_thread`,
  `_signal`, `_weakref`, `_sre`.
- Python modules: `os`, `io`, `abc`, `codecs`, `stat`, `posixpath`, `types`,
  `enum`, `functools`, `collections`, `operator`, `keyword`, `reprlib`,
  `copyreg`, `re`, `json`, `linecache`, and `encodings` with `aliases`, `ascii`,
  `latin_1` and `utf_8`.
- Linked extensions: `_json` (optional, `json` works without it) and `math`.

**Stage 2: everyday scripts.** No new system calls, except that the current time
and file times need #92.

- Extensions: `_struct`, `_random`, `_bisect`, `_heapq`, `_csv`, `_pickle`,
  `array`, `binascii`, `unicodedata`, and the bundled hashes (`_md5`,
  `_sha1`, `_sha2`, `_sha3`, `_blake2`), which give `hashlib` without OpenSSL.
- Python modules: `argparse`, `pathlib`, `string`, `textwrap`, `random`, `struct`,
  `datetime`, `csv`, `configparser`, `base64`, `hashlib`, `copy`, `pickle`,
  `dataclasses`, `typing`, `contextlib`, `traceback`, `tempfile`, `shutil`,
  `glob`, `fnmatch`, `unittest`.
- `zlib`, once the library is vendored; `zipfile` and `gzip` build on it.

**Stage 3: needs more kernel.**

| Modules | Waiting for |
| --- | --- |
| `signal`, `threading`, `queue`, `concurrent.futures` | #91 |
| `subprocess`, `select`, `selectors` | #93 |
| `socket`, `http`, `urllib`, `asyncio` | #93 and #94 |
| Interactive prompt with line editing | terminal modes (`tcsetattr`); only `TCGETS` and `TIOCGWINSZ` exist, and no issue covers the rest |

**Not planned for now.** `ssl` (needs a vendored TLS library), `sqlite3`, `bz2`,
`lzma`, `ctypes` and third-party C extensions (need dynamic linking), `curses`,
`readline`, `tkinter`, `multiprocessing`, `ensurepip` and `pip`.

## Order of work

1. Raise the four blocking limits and add `getrandom` (#91).
2. Build the static binary and check it on a Linux machine, where a failure is
   not the kernel's. Record its system calls.
3. Run `python -c 'print(1+1)'` on Zanop, then the `json`/`os`/`sys` script, and
   add both to the boot self-test. This closes #95.
4. Add stage 2, then stage 3 as the issues above are merged. Use CPython's own
   test suite, module by module, to decide what counts as supported.

## Related documents

- `docs/sys/posix.md`: system calls and their limits
- `docs/sys/multitasking.md`: address spaces, ELF loader, musl build
- `COMMANDLIST.md`: the `py` command and the Python subset it accepts
- [#88](https://github.com/Zanop-Technologies/zanop-kernel/issues/88): the same
  kind of plan for the JVM, Go and Node.js
