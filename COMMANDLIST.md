# Cheatsheet for Commands

Here are all the commands in ECMXS (aka Zanop Shell):

## System Info

| Command | Meaning |
|---------|---------|
|`zfetch`| **Show the Zanop ASCII logo plus OS, kernel, shell and uptime.** |

## File Management

| Command | Meaning |
|---------|---------|
|`chd`| **Move into the next directory.** |
|`con`| **List the contents of a directory.** |
|`con --file`| **List the contents of a file.** |
|`cre`| **Create a file.** |
|`cre dir` | **Create a new directory.** |
|`del` or `rm` | **Remove a file.** |
|`del --dir` or `rm --dir` | **Delete a directory.** |
|`makefs --type/-r <disk>` | **Format a disk/partition as ext4 (default filesystem).** |
|`fcheck <disk>` | **Check the ext4 volume of a disk, e.g. `fcheck ata0` (read-only: superblock, group descriptor checksums, free counts against the bitmaps). It reports problems; repairing them is not implemented yet.** |
|`fsinfo` | **Show the root filesystem type (ext4, FAT or RAM disk), its device and LBA, block size, free/total blocks and inodes, and why an ext4 volume did not mount.** |
|`mount <disk>` | **Mount a supported disk volume at the root, e.g. `mount ata0` or `mount sd0`.** |
|`umount` | **Flush and unmount the active volume.** |
|`mv`| **Move a file.** |
|`mv --dir`|**Move a directory.** |
|`dup`| **Duplicate a file.** |
|`dup --dir`| **Duplicate a directory.** |

## List of Installed Programs (Forgotten Commands)

| Command | Meaning |
|---------|---------|
|`lis app`| **List apps that are installed.** |
|`lis app --spef` | **List specific apps with the specific letter.** |
|`lis app --search` | **Search an app that is already on your device.** | 
|`lis app --mul --spef --search` | **List multiple apps with a specific letter.** |
|`lis app --mul --spef --wd --search` | **List multiple apps with a specific word.** |

## Networking

> NOTE: **curl** and **wget** do not follow standard linux flags.

### CURL and WGET

#### CURL and WGET (They can use the same flags.)

| Command | Meaning |
|---------|---------|
|`curl --int <URL>`| **Interact something from the internet.** |
|`curl --int --log <URL>`| **Same as the first `curl` command but with logs.** |
|`curl --int --log --sim <URL>` | **Same but simulated.** |
|`curl --dd <URL>` | **Download something from the internet.** |
|`curl --dd --log <URL>` | **Download with logs.** |
|`frt --ip <packets> <ip>`| **Ping a network.** |

### Internet Commands

| Command | Meaning |
|---------|---------|
|`icom --list` | **List of available Ethernet/WI-FI devices.** |
|`icom --init <network:password>` | **Connect to the WIFI.** |
|`icom --ip --add <new-ip>` | **Add a new static IP for your internet.** |
|`icom --ip --view` | **View your IPv4 and MAC address.** |


## System

| Command | Meaning |
|---------|---------|
|`sy stat`| **Stats of your computer.** |
|`sy stat --log`| **The explicit logs of your computer.** |
|`sy stat --spef --prt`| **Specfic part of your computer that needs the statistic table.** |
|`sy drivers`| **Show keyboard, mouse, storage and network device/driver status.** |
|`install`| **Run the Setup screen (text mode) to install the OS.** |
|`sy tsk`| **Task manager.** |
|`sy tsk --end --spef`| **End a specific task.** |
|`sy tsk --end --l`| **End all tasks.** |

## Package Management

| Command | Meaning |
|---------|---------|
|`sft check pkg`| **Check a packages info.** |
|`sft check pkg [package]`| **List configured repositories or check whether a package is installed.** |
|`sft install <package> [package...]`| **Install package state from the first enabled app repository.** |
|`sft rm <package>`| **Remove an installed package.** |
|`sft -b rm <package> [package...]`| **Remove multiple packages in bulk.** |
|`sft --bulk rm <package> [package...]`| **Remove multiple packages in bulk.** |

## Development tools (built into the kernel)
| Command | Meaning |
|---------|---------|
|`ld -o <output> <input.o> ...`| **Link relocatable ELF object files from the filesystem into a runnable program (in-kernel GNU ld work-alike). Start the result with `run <output>`.** |
|`make` / `make -f <file>` / `make <target>`| **Build the first (or named) target of a Makefile on the root filesystem. Recipes can call the in-kernel `ld` and `echo <text> > <file>`.** |
|`py <script.py> [args...]`| **Run a Python 3 script with the in-kernel interpreter (a practical subset: numbers, strings, lists, dicts, f-strings, functions with default parameter values, keyword arguments at call sites (`print` takes `sep=` and `end=`, also via `**{...}`; other builtins and methods reject keywords), `**kwargs` parameters and `f(**dict)` unpacking, `*args` parameters (extra positional arguments are collected into a list, since kpy has no tuples; it must come last, before an optional `**kwargs`) and `f(*list)` unpacking (a non-list raises `TypeError`), `lambda` expressions (no closures: a lambda sees only its own parameters and module globals), control flow, `try/except/else/finally` and `raise` with the builtin exception types; `class Name[(Base)]:` with `__init__`, methods, instance and class attributes, single inheritance, `super()` and `__str__`/`__repr__` (a class body holds only `def` and `name = value`; no decorators, properties, operator dunders or built-in exception bases; instances are never freed, at most 64 per run, 16 attributes each); `import m`, `import m as n`, `from m import a, b as c` and `from m import *` of the built-in native modules and of `.py` files (`mod.name` attribute access; an unknown module raises `ModuleNotFoundError`, a missing name `ImportError`; `import a.b` binds `a` like Python, `import a.b as n` the submodule); `import name` of a module that is not built in runs `name.py` from the script's directory or else from `/` (the current directory is not searched, and a file cannot replace a built-in module): it runs once per run in its own namespace, later imports share the same module, modules that import each other see the names defined so far, `mod.name = value` sets a module's global, `__name__` is the module's name (`'__main__'` in the script), an exception in the module's code reaches the `import` statement, and a file that does not parse raises `SyntaxError`; at most 8 files are imported per run, there are no packages, `from m import *` takes every name without a leading `_` (`__all__` is ignored), and a base class must be a plain name (`from m import Base`, not `class A(m.Base)`); the `sys` module: `sys.argv` is the list of the script path and its arguments as typed (`py script.py a b` gives `['script.py', 'a', 'b']`), and `sys.exit([code])` raises `SystemExit`, which runs pending `finally` suites and ends the script with status `code` (0 for none or `None`; any other non-integer is printed and the status is 1); `SystemExit` is caught by `except SystemExit` and a bare `except:` but not by `except Exception`); the `os` module: `os.getcwd()` is the shell's current directory, `os.listdir([path])` the list of names in a directory (the current one when no path is given; in the filesystem's order, so `sorted()` it for a stable one; each call uses one of the 64 lists of a run and a directory may hold at most 256 names), and `os.path.exists(path)` tells whether a file or directory is there (also as `import os.path` and `from os.path import exists`); relative paths start from the current directory, `.` and `..` work, a missing path raises `FileNotFoundError` and a file where a directory is needed `NotADirectoryError`, both caught by `except OSError`; the script path itself is still looked up from `/`); the `math` module: the constants `pi`, `e`, `tau`, `inf` and `nan`, and `floor`, `ceil`, `trunc` (these three give an int), `sqrt`, `fabs`, `exp`, `log(x[, base])`, `log2`, `log10`, `pow`, `fmod`, `hypot` (two arguments), `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`, `degrees`, `radians`, `isnan`, `isinf` and `isfinite`; an argument outside a function's domain raises `ValueError`, a result too large for a float `OverflowError` (an `ArithmeticError`), as does turning a float beyond 64 bits into an int; floats are computed in full double precision but printed with at most 6 decimals (`1e+30` style from 2^63 on); the `time` module: `time.time()` is the number of seconds since 1970 as a float (the hardware clock, taken as UTC, is read once per run and gives whole seconds; from there on the kernel timer counts in steps of 4 ms, so differences are precise) and `time.sleep(seconds)` waits at least that long (it cannot be interrupted); files: `open(path[, mode])` with mode `'r'` (the default), `'w'` (empties or creates the file) or `'a'` (appends, creating the file), also as `open(path, mode='w')`, returns a file object with `read([n])`, `readline()`, `readlines()` (at most 256 lines), `write(text)` (returns the number of characters), `flush()`, `close()`, the attribute `closed` and line-by-line `for line in f:`; lines keep their `\n`; paths follow the same rules as the `os` module; at most 8 files are open at once, and a file is closed by `close()` or at the end of the run, except that `open(p).read()`-style calls and `for line in open(p):` close the file themselves; written text reaches the filesystem at `flush()`, `close()` or the end of the run (the filesystem replaces whole files); a missing file raises `FileNotFoundError`, a directory `IsADirectoryError`, a path the filesystem refuses to read or write `OSError`, a bad mode `ValueError` (no binary, `+` or `x` modes), reading a file opened for writing or the reverse `io.UnsupportedOperation` (caught by `except OSError` or `except ValueError`), and any use but `close()` of a closed file `ValueError`; there is no `with` statement yet, so close files with `close()`, in a `finally:` when it matters). An uncaught exception prints `Type: message` and the script exits non-zero.** |
|`run <program> [args...]`| **Run a static ELF64 program from the filesystem (for example a C program linked against musl with `src/user_link.ld`, see `docs/sys/multitasking.md`) in user mode and wait for it. A relative path starts from the current directory. A non-zero exit status is printed; a program stopped by a CPU exception has status 128 + the exception number.** |
|`java <App.class> [args...]`| **Planned: run a compiled Java class file's main method with the in-kernel JVM. The runtime (`src/tools/kjava.cpp`) is not built into the kernel yet; the command reports that.** |
|`run -s <script.esh> [args...]` / `run --script <script.esh> [args...]`| **Run an ECMXS shell script (`.esh`) with the in-kernel `.esh` interpreter (`src/tools/esh.cpp`). Its syntax is bash-flavoured; commands are ECMXS commands and variables are declared as `def(str/int/bool/null/array) name=content`. See "ECMXS shell scripts (.esh)" below.** |

### ECMXS shell scripts (.esh)

`.esh` scripts use bash-style statements, with ECMXS commands and variables:

```text
# comment
def(str)   name=Hello world
def(int)   count=42
def(bool)  flag=true
def(null)  nothing=
def(array) items=one two three

echo "hello $name"
if $flag; then
    echo $count
elif $count -lt 10; then
    echo small
else
    echo other
fi
for i in $items; do
    echo item: $i
done
while $count -gt 0; do
    def(int) count=$count - 1
done
exit 0
```

- `def(str) name=text`, `def(int) name=<expr>`, `def(bool) name=true|false`,
  `def(null) name=` (or `null`), `def(array) name=a b c` (or `(a b c)`). `int`
  values take `+ - * / %` and parentheses; `$((expr))` computes an integer in any
  expansion.
- `$name` / `${name}` expand a variable; `${name[i]}` indexes an array;
  `$?` is the last command's status and `$#` the number of script arguments.
  Double quotes expand, single quotes are literal, `\` escapes the next
  character.
- Conditions: `true`/`false`, a bool variable, string `=`/`==`/`!=`, integer
  `-eq -ne -lt -le -gt -ge`, file tests `-f <path>` / `-d <path>`, or a command
  (exit status 0 is true).
- `if`/`elif`/`else`/`fi`, `for <var> in <words>; do ... done`,
  `while <cond>; do ... done`, `break`, `continue`, `exit [status]`.
- Statements end at a newline or `;`. Not supported: pipes, redirection,
  subshells, functions, background jobs.
## Misc

### Disk & filesystem

| Command | Meaning |
|---------|---------|
|`zdisk init <disk> 10G`| **Partition a disk (GPT) with a ~10 GiB root.** |
|`zdisk list`| **List ATA disks and their partitions. SDHCI cards are available as `sd0`, `sd1`, etc.** |
|`makefs --type/-r <disk>`| **Format the root partition as ext4 (default fs).** |
|`fcheck <disk>`| **Check the ext4 volume (read-only; no repair yet).** |
|`mount <disk>` / `umount`| **Mount/unmount a disk root; SDHCI cards use names such as `sd0`.** |
|`fsinfo`| **Show the root fs type, device, blocks and inodes.** |

### Users

`usr --adm --cre <username>` &RightArrow; **Create a user.**

`usr --adm --cre --pas <username> <password>` &RightArrow; **Create a user with a password.**

`usr --adm --del <username> > /acc` &RightArrow; **Delete a user.**

`usr --sy --info <username>` &RightArrow; **Info of a user.**

### Utilities

`sdown` &rightarrow; Shut the computer.

`lg` &rightarrow; Log out of the computer on the account you are using.

`lg --all` &rightarrow; Logout of everything.

`zfetch` &rightarrow; Just like neofetch.

`sysctl hw.model` &rightarrow; Show kernel identity (`uname` values).

`sysctl hw.<tunable>` &rightarrow; Read a kernel tunable exposed by a driver.

### Partitioning / disks

`zdisk init <disk> 10G` &rightarrow; Write a GPT with one root partition spanning ~10 GiB.

`zdisk list` &rightarrow; List detected disks, their sizes and partitions.

### Build-time commands (host)

`make attest` &rightarrow; Produce the volume attestation blob for Bastion.

`make musl-libc` &rightarrow; Build the static x86-64 musl C library.

`make libcxx-libc` &rightarrow; Build static x86-64 libc++, libc++abi, and libunwind against musl.

`make user-programs` &rightarrow; Build ring-3 sample programs.

`make run` / `make run-server` &rightarrow; Boot the GUI / server ISO in QEMU.

`make i386-kernel` &rightarrow; Build the standalone 32-bit x86 kernel ELF.

`make i386-kernel-iso` / `make run-i386-kernel` &rightarrow; Build / boot the 32-bit x86 kernel ISO with GRUB and QEMU.

`make host-tools` &rightarrow; Build the host builds of the in-kernel `ld` and `make` tools from source (`build/test-tools/zk`, `build/test-tools/test_kld`).

`make test-tools` &rightarrow; Link the `samples/` objects with the host build of the in-kernel linker and check the ELF output.

`make test-esh` &rightarrow; Run the `.esh` script interpreter test cases on the host.

### Extracting Files

`extr <.zip/.tar.xz/.tar.7z/.7z/.rar/.tgz> <specific directory>` &rightarrow; Extract Files 

## Shorthand Flags 

| What this flag is | Equivalent |
|---|---|
| `-a` | `--all` |
| `-n` | `--add` |
| `-am` | `--adm` |
| `-c` | `--cre` |
| `-d` | `--del` |
| `-t` | `--dir` |
| `-p` | `--pas` |
| `-i` | `--int` |
| `-r` | `--type` |
| `-s` | `--script` |
| `-f` | `--file` |
| `-sp` | `--spef` |
| `-se` | `--search` |
| `-m` | `--mul` |
| `-w` | `--wd` |
| `-lg` | `--log` |
| `-sm` | `--sim` |
| `-dd` | `--dd` |
| `-ip` | `--ip` |
| `-ls` | `--list` |
| `-in` | `--init` |
| `-v` | `--view` |
| `-pt` | `--prt` |
| `-e` | `--end` |
| `-L` | `--l` |
| `-sy` | `--sy` |
| `-if` | `--info` |
