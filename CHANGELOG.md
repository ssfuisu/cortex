# Changelog

What changed in each version of Cortex Terminal, newest first. The release workflow takes the notes
of a GitHub release from the section of its version here. Older versions are described on the
[GitHub releases](https://github.com/ssfuisu/cortex/releases) page.

## 1.40.2 (2026-12-27)

### Fixed

- **`cortex-backup` installs the packages again** (#131). As your own user, `cortex-backup restore` and
  `cortex-backup packages` put the files back and then stopped with "requested operation requires
  superuser privilege". They now run `apt` with `sudo`. A backup can also be written into a folder that is
  part of it, such as `cortex-backup -o ~/backup.tar.gz`, and a file that a program changes during the
  backup no longer stops it.
- **TypeScript 7 runs** (#132). Its compiler, a Go program, asks for `fanotify` when it starts, and Android ends
  a program that makes that system call (`SIGSYS: bad system call`). Go programs and static C, C++
  and Rust programs on 64-bit phones now get an error for the calls that Android refuses, as other programs
  already did, and go on without them. `accept()` is made as `accept4()`, the only one of the two that
  Android allows.
- **Chromium's headless shell runs again on phones** (#134), with Playwright too. Chromium 161 opens its
  shared memory a second time, read-only. Since 1.40.1 Cortex gave it a descriptor that can also write
  where Android refuses this, and Chromium stopped with `SIGTRAP`. It is told of the refusal now and
  uses a file in `/dev/shm`. If `/dev/shm` is missing, because `/tmp` was emptied, it is made again
  when a program first uses it. Static programs find `/dev/shm` as well.

### Added

- **`cortex-backup create --include PATH`** (#133) saves other paths with your home directory, for example
  `cortex-backup create --include /usr/local --include /opt`. `restore` lists them before it asks and puts
  them back with their owners. Without the option a backup holds what it did before. The help and the end
  of each backup now say that other paths are not saved.

## 1.40.1 (2026-12-25)

### Fixed

- **Hard links share their contents** (#129). Android does not let an app make hard links, so Cortex makes a
  copy. The copies showed one inode number and the right link count, but what was written to one name
  did not appear under the other: after `ln h1 h2; echo more >> h1`, `h2` had the old contents. Now all
  the names stand for one file from the first change on: its contents, size, mode, owner and times, and
  its locks, shared mappings and watches. This holds when a name is removed, renamed or replaced, and in
  32-bit programs. Two cases are left: a program that had one of the other names open before the first
  change keeps reading what it opened, and a program without a C library sees the copy under each name.
- **Programs that make their own system calls get the right user** (#126). A static program without a C library
  was told the app's Android user (`11593`) where `id` says `1000`, and with `sudo` too. `getuid`,
  `geteuid`, `getgid`, `getegid`, `getresuid`, `getresgid` and `getgroups` now answer as the C library's
  functions do, `stat` shows the owners Cortex shows elsewhere, and `chown` and `setuid` follow the same
  rules. This covers static C, C++ and Rust programs, static Go programs (Go 1.19 and newer), and
  dynamic programs that make calls of their own, on 64-bit phones. A program that starts another one as a
  different user from a `vfork()` child also keeps its own user now.
- **A program can start itself again through `/proc/self/exe`** (#127). `execv("/proc/self/exe")` ran Cortex's own
  starter, which ended with "cannot open target ELF". Chromium's headless shell starts its child
  processes this way and crashed at once.
- **Playwright's Firefox runs headless** (#128). Its child processes ended with a segmentation fault, because
  Android does not let a program open a memory file again through `/proc/self/fd`. Cortex now gives the
  program another descriptor of the same file. `ldconfig -p` lists the libraries, which Playwright asks
  before it starts WebKit, and `LD_PRELOAD` may name a library with a path of Ubuntu's file system, such
  as `/usr/lib/aarch64-linux-gnu/libjemalloc.so.2`.
- **Neovim installs its Treesitter parsers and language servers** (#130). In the current Neovim releases,
  starting any program in a directory failed with `ENOENT`, and AstroNvim's installations of parsers (`tree-sitter`)
  and language servers (Mason) all do that. The C library changes the directory of a program it starts
  with a system call of its own, which did not go through Cortex. The same is fixed for the files such a
  program is started with, and for other programs that start theirs this way. The installations need tools
  that a new Cortex does not have yet: `sudo apt install build-essential curl unzip git npm python3-venv`.

### Added

- **Shizuku and Shizuku+ list Cortex**, so you can give it access there. Thanks to @AlbatrozX (#121).

### Changed

- **Opening and closing files costs less.** Each `close()` went through a table of DNS connections that most
  programs never have. The work Cortex adds to an `open()` and `close()` is more than 40% less. Looking at
  a file (`stat`) costs up to 10% more, because of the hard links.

## 1.30.13 (2026-12-25)

### Fixed

- **The desktop is no longer black on 32-bit phones** (armeabi-v7a). Ubuntu's picture loader (glycin) sets
  the size of its shared memory with `ftruncate()`. Android does not let 32-bit apps make that system
  call in its older form, and Cortex answered that it does not exist. The loader died at the first
  icon, and the window manager, the panel and the desktop waited for it for ever. Cortex now makes the
  newer form of the call, as Android's own programs do. This helps every other 32-bit program that uses
  `ftruncate()` as well.
- **`setcap` works, so snapd and other packages finish installing.** Android gives an app no file
  capabilities, so a package that sets them stopped with "Failed to set capabilities on file: Operation
  not permitted" and stayed half installed, and every later `apt` command reported the error again. For
  root in Cortex they are now recorded, as `chown` records owners: `setcap`, `getcap` and `setcap -r`
  answer as on Ubuntu. A program does not get the capabilities themselves. If snapd is stuck,
  `sudo apt install -f` or `sudo dpkg --configure -a` finishes it. Snaps themselves cannot run on Android.
- **The desktop on 32-bit phones has a browser that works.** There is no Firefox for 32-bit ARM, and
  Ubuntu's `firefox` package only points to a snap. `cortex-desktop install` now installs GNOME Web
  (Epiphany) there. Run it again on a desktop that is already installed: it adds GNOME Web and takes
  away the `firefox` package and snapd if Cortex had brought them.
- **GNOME Web and other WebKit programs start on the desktop**, on 64-bit phones too. They ended at once,
  because their sandbox needs namespaces that Android does not give to apps. The desktop now starts them
  without it, and GTK 4 programs draw directly with the CPU, which is faster without a GPU.
- **A broken package no longer stops the installation of the desktop.** When `apt` reported an error for a
  package that has nothing to do with the desktop, `cortex-desktop install` gave up although everything
  was installed. It now goes on, and it names the packages when some are really missing.
- **`login root` opens a root shell.** It ended without a word or asked for a password that does not
  exist. `login USER` is now the same as `su - USER`. Without a name or with options it is Ubuntu's
  `login`, with its password check.
- **`swapon` and `swapoff` say why they cannot work**: the kernel takes changes to the swap space only from
  the phone's real root, not from an app.
- **Sending and receiving data is faster on 32-bit phones.** Each `send()` and `recv()` cost a signal,
  about five times the time of the call in our test.
- `firefox` and `chromium` open the link in Android's browser when Ubuntu's packages of these names, which
  only ask for a snap, are installed.

## 1.30.12 (2026-12-23)

### Added

- **Side margins for the terminal** ([#120](https://github.com/ssfuisu/cortex/issues/120)). Settings >
  Appearance & Font > Side margins leaves 0 to 32 dp free left and right of the text, for curved screens
  and cases with raised edges. It is 4 dp unless you change it. Touch, selection, links and mouse
  reports follow the text, and on a narrow screen the margin shrinks before the terminal has fewer than
  10 columns.
- **Cortex's runtime for other apps** ([#124](https://github.com/ssfuisu/cortex/issues/124)). The release
  has a new file, `cortex-runtime-1.30.12.zip`, with the ELF runner, the hook and the PTY functions as
  `jniLibs` and as an AAR, for both architectures. A new program, `libcortex-run.so`, starts programs of a
  root file system that belongs to your app, configured with options:
  `libcortex-run.so --rootfs DIR --user 1000:1000 --cwd /src -- make`. It works with `ProcessBuilder` or
  with the PTY functions. Tested with Ubuntu 24.04 and 26.04 and Debian 12.
  [docs/embedding.md](https://github.com/ssfuisu/cortex/blob/main/docs/embedding.md) describes it.

### Fixed

- **Screen readers can move the cursor, select and edit in the terminal**
  ([#122](https://github.com/ssfuisu/cortex/issues/122)). The terminal was one view without a text for a
  screen reader. It is now a text field to it, with the text of the screen, the cursor and the selection,
  and the actions to step by character, word, line and page, to set the selection, copy, cut, paste and
  replace the text. In the command line these move the program's own cursor with the arrow keys, so
  editing in the middle of a command works. In the output they only read.
- **Keyboards no longer start commands with a capital letter**
  ([#122](https://github.com/ssfuisu/cortex/issues/122)). An empty line looked like the start of a sentence
  to some keyboards, which then wrote `Apt install`. The text the terminal shows to the keyboard no
  longer does.
- **gdb, radare2 and Frida can debug programs** ([#123](https://github.com/ssfuisu/cortex/issues/123)). The
  kernel's auxiliary vector of a program described Cortex's ELF runner, which is the file that was
  executed, so debuggers did not find the program, its dynamic linker or its libraries. The vector on the
  stack, `/proc/PID/auxv` and what a tracer reads of them now describe the program and `ld.so`. gdb's
  breakpoints, `start`, backtraces and `info sharedlibrary`, `gdb -p`, gdbserver, `r2 -d` and Frida's
  attach and spawn work. `starti` stops in the dynamic linker, just before the program is loaded.
- **`errno` is kept when a call succeeds** ([#125](https://github.com/ssfuisu/cortex/issues/125)).
  `link()`, `linkat()`, `rename()` and other wrapped calls that try something first and then succeed
  another way left the error of the first try in `errno`. All of the hook's file, user and lock functions
  now leave `errno` as it was when they succeed.
- **Every Go program sees Ubuntu's files, whatever its size.** The code Cortex adds to a Go program needs
  9 KB of the padding between the program's segments. How long that is depends on the size of the
  program, and in about one of fifty it was too short: the program was started without the code and
  found neither `/etc/resolv.conf` nor the programs of Ubuntu. The code now goes to the end of such a
  file, as a segment of its own, and `CORTEX_NO_GOSYS=1` takes it out again exactly, as before.
- **The dynamic linker has its own name in a program's list of libraries.** Since 1.30.10 it had the name
  the program was started by, so gdb took it for a second copy of the program when it attached and set
  breakpoints in it too, and `dladdr()` and `dl_iterate_phdr()` gave the wrong file.
- **Programs that ask the kernel for their own name find it.** The coreutils of a stock Ubuntu 26.04 are
  one Rust program that reads its name from the kernel's copy of the auxiliary vector, which had the
  runner's: `coreutils: unknown program 'libcortex-exec'`. That name is now the program's.

## 1.30.11 (2026-12-19)

### Fixed

- **Go programs with ELF metadata after their last segment run shell commands again**
  ([#118](https://github.com/ssfuisu/cortex/issues/118)). The Go system-call handler is written into
  the zero padding after a program's last loadable segment, and the code that looked for that room
  wanted every byte of the gap to be zero. A program such as Antigravity 1.6.0 has its ELF metadata
  (`.comment`, `.shstrtab` and the section headers, about 4 KB) at the start of an 18 KB gap, so no
  room was found, the program kept its raw system calls, and every shell command it ran failed with
  `PermissionDenied`. The handler is now placed in the first zero-filled, 64-byte aligned space of the
  gap that is big enough, after the metadata. The segment is extended over the metadata, which stays
  byte for byte as it was, so `CORTEX_NO_GOSYS=1` and the undo restore the original file exactly.
  Programs whose padding is plain zeros are patched as before, and a gap with too little room left
  is still left alone. It also works together with the far connection used when the room is more
  than 128 MiB from the call.

## 1.30.10 (2026-12-19)

### Fixed

- **`pidof`, `killall5` and `ps` find programs by name**
  ([#116](https://github.com/ssfuisu/cortex/issues/116)). 1.30.9 gave programs their own names, but
  `/proc/PID/cmdline` still held the dynamic linker's command line
  (`ld-linux-aarch64.so.1 --preload ... --argv0 sleep /bin/gnusleep 300`), which is what `pidof` and
  `killall5` match, and what `ps -o args` and `top` show. A program now has its own command line
  (`sleep 300`), as on Ubuntu, and `pidof sleep`, `pidof -x`, `pgrep -f` and init scripts that look
  for their daemon in it find it. `/proc/PID/exe` names the program's file as before.
  `CORTEX_NO_CMDLINE_REWRITE=1` in the environment of a program leaves its command line as the
  linker had it.
- **A file that is neither a program nor a script can be run by the shell**
  ([#117](https://github.com/ssfuisu/cortex/issues/117)). `execve()` of a file with an execute bit
  but no `#!` line (or an empty one) failed with `EACCES`, the answer for every file of the app's
  storage, where Linux says `ENOEXEC`. Only that answer makes `execvp()`, Perl's `exec` and
  `IPC::Open2`, Python's `os.execv()` and the shell run the file with `/bin/sh`, so
  `apt install ucf` printed `open2: exec of .../ucf.config... failed: Permission denied`. It now
  answers `ENOEXEC`, for `execve()` and `posix_spawn()`, and `posix_spawnp()` runs such a file with
  `/bin/sh` as the C library does.

## 1.30.9 (2026-12-19)

### Fixed

- **Deleting files from Java, `nftw()` and `glob()` work under `/home` and `/tmp`**
  ([#113](https://github.com/ssfuisu/cortex/issues/113),
  [#114](https://github.com/ssfuisu/cortex/issues/114)). The C library's `remove()`, `nftw()`,
  `ftw()` and `glob()` call its own file functions, not Cortex's, so they got Ubuntu's paths as
  written: Java's `File.delete()` (which is `remove()`) returned false, and with it Gradle failed
  with `Failed to delete file: /home/.gradle/.tmp/...` (`flutter build apk`), while `nftw()` and
  `glob()` found nothing. They now map the paths, and give the program the paths it asked for.
  `scandirat()`, `pathconf()`, `get_current_dir_name()`, `getwd()` and `syscall(SYS_openat, ...)`
  and the other calls by number that name a file had the same fault and are fixed too.
- **Programs have their own names** ([#115](https://github.com/ssfuisu/cortex/issues/115)). Every
  program started through Ubuntu's dynamic linker was called `ld-linux-aarch6` by the system, so
  `pidof sleep`, `pgrep -x`, `pkill NAME`, `killall` and `ps -o comm` found nothing. A program is
  now named for the name it was started as, as on Ubuntu.
- **Antigravity and other big Go programs** ([#112](https://github.com/ssfuisu/cortex/issues/112)).
  `fork/exec .../bash: permission denied` was still there for Antigravity 1.6.0: it was not taken
  for a Go program (it has no Go build ID, only the build information), and its code (330 MB) is
  further from the system call function than a branch reaches (128 MB), so Cortex found no place
  for the code it adds. Go programs are now also known by their build information, and a call too
  far away is reached with an indirect jump.

## 1.30.8 (2026-12-18)

### Fixed

- **Vite builds and dev servers work with Bun and Node**
  ([#109](https://github.com/ssfuisu/cortex/issues/109)). `bun --bun run dev` with Vite 8 stopped
  with `UNRESOLVED_ENTRY` (and `vite.config.ts` could not be loaded): Rolldown's native module,
  loaded after the program had started, makes system calls of its own, and those did not see
  Ubuntu's paths. Libraries loaded later (`dlopen`, Node's and Bun's `.node` modules) are now
  prepared like the program itself. Bun also refused its own `bun-node` directory on a second run,
  because it saw it owned by root; it is now shown as the user's, like every other file the user
  made.
- **PHP no longer crashes** ([#110](https://github.com/ssfuisu/cortex/issues/110)). `php -v`
  ended with "Segmentation fault" since 1.30.7: PHP's program has two code parts with a gap between
  them, and the search for system calls of its own read into the gap. Each part is now searched on
  its own.
- **32-bit ARM phones (armeabi-v7a): "Function not implemented"**. Android 14 forbids 32-bit apps
  the old system calls Ubuntu's armhf programs still make (`chmod`, `chown`, `link`, `symlink`,
  `rmdir`, `mknod`, `getpgrp`, `send`, `recv`, `pause`), so apt warned `chmod 0700 of directory
  /var/lib/apt/lists/partial failed ... (38: Function not implemented)` and other programs failed.
  They are now done with the newer calls Android allows.
- **Firefox on the desktop opens sites again**. Firefox starts a process for each site and keeps
  more ready, about twenty together with the desktop's own, and Android stops an app's child
  processes past 32 (Android 12 and later): pages stayed blank or their tab crashed. The desktop now
  gives Firefox one process for the pages and none in reserve (defaults that `about:config`
  changes). On Android 14 and later, Developer options → "Disable child process restrictions" lifts
  Android's limit altogether.

## 1.30.7 (2026-12-17)

### Fixed

- **Go works again after an app update** ([#102](https://github.com/ssfuisu/cortex/issues/102)).
  An official Go toolchain (`go version`, `go build`) failed with `go: cannot find GOROOT directory:
  'go' binary is trimmed` once Cortex had been updated: the path of the app's program runner changes
  with each installation, and the code put into Go programs still named the old one. It now finds
  the runner wherever it is, and Go programs are prepared again after an update.
- **Static programs see Ubuntu's paths and start others**
  ([#104](https://github.com/ssfuisu/cortex/issues/104),
  [#107](https://github.com/ssfuisu/cortex/issues/107)). A statically linked program (busybox-static,
  a static C program, a static Rust/musl one such as xsbox) now opens `/etc/...`, `/home/...` and the
  rest of the rootfs, sees its working directory and `/proc/self/exe` as Ubuntu's, and can start
  other programs (`spawn`, `system()`, `kill`, `setsid`) instead of failing with `EACCES` or
  running Android's `/system/bin/kill`. System calls Android forbids an app (changing user or group
  ids, which killed the program with "Bad system call") answer as Ubuntu would.
  `CORTEX_STATIC_PATHS=0` gives the old behaviour.
- **Programs with system calls of their own see Ubuntu's paths**
  ([#101](https://github.com/ssfuisu/cortex/issues/101),
  [#105](https://github.com/ssfuisu/cortex/issues/105)). What 1.30.6 did for Bun now holds for every
  dynamically linked program: Rust's rustix (`cargo add` failed with `No such file or directory` when
  it renamed `Cargo.toml` under `/home`) and cgo Go programs such as agy (`fork/exec .../bash:
  permission denied`) work. The places are found once and kept on the program's file, so it starts as
  fast as before. `CORTEX_RAW_PATHS=0` gives the old behaviour.
- **The Android NDK r31's clang and make work** ([#103](https://github.com/ssfuisu/cortex/issues/103)).
  clang could not run its own subprocesses ("unable to execute command", `InstalledDir` naming the
  app's library directory) and the NDK's make died with "Bad system call": the runner's code for such
  programs had no room in the address space Android gives, and now finds it on either side.
  `ndk-build` builds again.
- **`cortex-session-bus unlock` says when the password is wrong**
  ([#106](https://github.com/ssfuisu/cortex/issues/106)). It ended with 0 and left the login keyring
  locked; it now checks the keyring and ends with 1 and "wrong password: the login keyring stays
  locked". An unlocked keyring is left as it is, and `cortex-session-bus status` shows whether it is
  locked.
- **`/proc/PID/exe` of another program names that program**
  ([#108](https://github.com/ssfuisu/cortex/issues/108)). It named the app's runner or `ld.so` for
  every process, so a program that finds its own running copy by its file (a daemon's `stop` and
  `status`, `pidof`) found none. Android does not let apps read the system's socket tables, so
  `lsof -i`, `fuser` and `ss -p` still cannot tell which process holds a port.

## 1.30.6 (2026-12-16)

### Fixed

- **Programs made with Bun see the paths of Ubuntu** ([#100](https://github.com/ssfuisu/cortex/issues/100)).
  Bun, and the single executables made with it (opencode, oh-my-pi, Claude Code, Kilo...), open,
  read and check files with system calls of their own, which did not know `/home/...`: opencode
  failed on every message sent in a project under `/home` (`NotFound: FileSystem.realPath
  (/home/proj)`), and `omp` ran itself again and again until `E2BIG: Argument list too long
  (posix_spawn())`. When such a program starts, the hook now makes those few hundred calls map
  their paths into the rootfs as it does for every other program, in memory (the program's file is
  not changed). Such a program now also sees its working directory and the paths it resolves as
  Ubuntu's (`/home/proj`, as `pwd` and `git` show them), no longer as
  `/data/user/0/org.cortex.terminal/files/cortex/home/proj`; a tool that keeps its history by
  directory (Claude Code's `--resume`) lists earlier sessions under the old spelling.
  `CORTEX_BUN_RAW_PATHS=0` gives the old behaviour.

## 1.30.5 (2026-12-14)

### New

- **New versions are offered when Cortex opens.** When a newer release is out, a dialog shows its
  notes as the app starts, with a button that downloads and installs it. Once per start of the app;
  it can be turned off in Settings → Updates, where "Check for updates" is now too (with the
  version installed).
- **One D-Bus session bus and GNOME Keyring for every terminal**
  ([#97](https://github.com/ssfuisu/cortex/issues/97)). When `dbus-daemon` is installed, the first
  terminal starts a session bus that all others share (`DBUS_SESSION_BUS_ADDRESS` is set), and with
  `gnome-keyring` installed the Secret Service runs on it: libsecret, `secret-tool`, Python's
  `keyring`, the `keyring` crate, VS Code and `git-credential-libsecret` keep their secrets across
  terminals. A login keyring with a password is unlocked with `cortex-session-bus unlock`;
  `cortex-session-bus status` and `stop` show and end them.

### Fixed

- **Codex could not run any command** ([#99](https://github.com/ssfuisu/cortex/issues/99)). Codex is a
  static musl program: the hook is never loaded into it, so its `posix_spawn` of `/bin/bash` went to
  Android (`/lib/ld-linux-aarch64.so.1: not found`, `cannot open target ELF`). The hook now finds
  where a static AArch64 program calls `execve`, and the runner (`libcortex-exec.so`) makes those
  calls start the program the way Cortex starts every program, also for `/proc/self/exe` (Codex's
  sandbox helper). `codex exec` runs its commands, with and without unified exec and with a TTY.
  The same goes for every static program (BusyBox, `gcc -static`, Rust musl builds). Codex's own
  sandbox needs bubblewrap and Linux namespaces, which Android does not give apps: use
  `--dangerously-bypass-approvals-and-sandbox` (or `sandbox_mode = "danger-full-access"`).
- **The NDK's ARM64 clang, lld and llvm-* work fully**
  ([#90](https://github.com/ssfuisu/cortex/issues/90)). These are musl programs that load their own
  loader. The runner now loads `libc_musl.so` for them and routes its system calls: Ubuntu paths
  (`/home/...`) are found, `/proc/self/exe` names the program (clang finds its headers and the
  sysroot by itself), and the programs they start run (the clang driver starting `ld.lld`). Checked
  with NDK r31 beta1: compiling and linking C and C++ executables and shared libraries for Android.
- **`sudo` ran Ubuntu's real sudo when `//bin` or `/usr/bin` came first in `PATH`**
  ([#96](https://github.com/ssfuisu/cortex/issues/96)): "no new privileges" errors. However it is
  spelled (`//bin/sudo`, `/usr/bin/./sudo`, `/sbin/su`), `sudo` and `su` now start Cortex's own.
- **node-gyp and GNU Make failed on relative paths that climb to the top**
  ([#98](https://github.com/ssfuisu/cortex/issues/98)): `../../../../usr/include/node` from a project
  went above Cortex's root, so native Node.js modules did not build. A relative path that climbs to
  the root is now followed as the program sees it, for every call that takes one (and with a
  directory descriptor).
- The code of a static AArch64 program is now read 8 MB at a time when it is prepared, instead of
  all at once: one with more than 256 MB of code was left as it was.

## 1.30.4 (2026-12-12)

### Fixed

- **`apt update` failed every other run: `free(): invalid pointer`, `Method https has died
  unexpectedly`** ([#95](https://github.com/ssfuisu/cortex/issues/95)). A regression of 1.30.3. Its
  `res_ninit` closed the resolver state it was given first when that state looked initialized, but
  callers pass uninitialized memory: apt's lookup of SRV records hands it a fresh struct from the
  stack. Leftover bytes that looked like an initialized state made it free garbage pointers, and the
  method process aborted. `res_ninit` no longer looks at what it is given, as glibc's own does not.
  Checked under emulation: apt's update failed in 6 runs out of 6 with 1.30.3's hook and succeeds in
  6 out of 6 now.

## 1.30.3 (2026-12-11)

A release of fixes only: 113 of them, found in a review of the whole code. The most serious first.

### Fixed: crashes, hangs, lost data and security

- **One escape sequence could kill a session for good.** Huge numbers in a CSI sequence
  (`printf '\e[2147483647B\e[J'`) moved the cursor off the screen and the reader thread died.
  Numbers are now capped and the cursor kept inside the screen. Sequences such as `\e[999999999S`
  and very long `;;;;` lists no longer hang the app (ANR) or fill the memory.
- **The terminal showed nothing more after a long OSC sequence ended with `ESC \`** (a copy of more
  than 260 KB from neovim, for one).
- **Copying from the history after turning the phone crashed the app**, when a full-screen program
  was open.
- **Opening the keyboard in a full-screen program deleted the bottom lines of the normal screen**
  (the last lines were gone after leaving vim). They now go into the history.
- **Sessions:** closing a session switched the screen to another one than the one you were in (and
  what you typed went to the wrong shell); a session ending in the background could crash the
  drawer; Back or the edge swipe ended a running session without asking: it now asks while
  something runs.
- **Paste could run commands (pastejacking).** Control characters are taken out of pasted text and
  every paste of more than one character is sent as a bracketed paste.
- **`/..` led out of the Ubuntu file system** (`ls /..` showed the app's private folder). Paths are
  normalized before they are mapped.
- **Programs that use zstd crashed** with endless recursion (`dpkg-deb -b`, `rsync
  --compress-choice=zstd`, Python's zstandard).
- **`ls -l` in the home folder showed root as the owner** (since 1.29.0), which confused ssh's
  StrictModes and git's safe.directory.
- **`posix_spawn` reported success when it failed**: redirections and pipes were lost, and Python's
  `subprocess` raised no error for a program that does not exist.
- **`link()` replaced an existing target** instead of failing with EEXIST (lock files of git and
  others could be taken over); `linkat` of an `O_TMPFILE` file works.
- **Watching a file that did not exist yet (inotify) created a folder of that name.**
- **apt could stop working after an interrupted upgrade**: holding glibc rewrote the whole `Status:`
  line of dpkg's database. Only the first word changes now.
- **The in-app update could replace a 32-bit installation on a 64-bit phone with the 64-bit app**,
  which cannot run its system. The update now matches the app as it runs.
- **`libatomic1` (added in 1.30.2) is registered only when its `gcc-NN-base` is installed**, so a
  later GCC in the archive cannot leave apt with unmet dependencies.
- **Your own apt sources were removed at every start.** `sources.list` loses only the Ubuntu lines
  that `ubuntu.sources` has already, and is deleted only when nothing else is left; `ubuntu.sources`
  keeps a mirror or server you chose, http or not (only the Ubuntu archives move to https).
- **Local names did not always resolve (`ssh nas.lan` worked one time in three).** The network's DNS
  servers are asked first and in order; a public server is only the last fallback.
- **Keyboard:** a held Backspace stopped after about 256 deletes (#32 was back); a word-delete gesture
  could send hundreds of Backspaces; digits and Enter sent as key events put the keyboard's count of
  its cursor off, which could break Korean syllables again (#93).
- **Desktop:** keys or a mouse button held while leaving the desktop stayed pressed in X (every click
  was a Ctrl-click afterwards); leaving while it was still connecting left a hidden VNC connection
  open that disturbed the next one.

### Fixed: features that did not work

- **Terminal:** a session in the background kept its old size after the phone was turned; `reset` /
  `tput reset` and DECSTR (`CSI ! p`) now reset the terminal (scroll region, alternate screen,
  cursor, colors); ncurses boxes are lines again instead of `lqqqk` (DEC Special Graphics and SO/SI:
  dialog, whiptail, debconf, nmtui); the underline color (`\e[58;2;R;G;Bm`) no longer spoils the
  colors and style of the text; moving through search results while output streams stays on the
  result; a tap on a link after the output scrolled opens the right address; answers to terminal
  queries at the start of a session are no longer lost; the search counter and highlights are right
  after returning to the app.
- **Networking:** `getaddrinfo` gives UDP for datagram sockets (socat UDP, HTTP/3); `sendto` and
  `sendmsg` to a Unix socket path reach it inside Ubuntu (datagram sockets, `sd_notify`).
- **Programs:** `execvp` and `posix_spawnp` go on to the next PATH directory when the first match
  cannot run, take an empty PATH entry as the current directory, and run scripts without a shebang
  with `/bin/sh`; `/proc/self/exe` and readlink give the whole path in Go programs (GOROOT) and a
  terminated one everywhere.
- **Users and locks:** `lckpwdf` now locks, so `useradd` commands running at once do not lose entries
  in `/etc/passwd`; a child process can no longer hang on a lock held at the moment of `fork`.
- **sudo and su:** `sudo -iu postgres`, `sudo -Hu user cmd` and `su -lc 'cmd' user` ran the command
  as root, taking the user name for the command; `sudo -l CMD` ran the command instead of showing
  whether it may run.
- **systemctl and service:** `systemctl enable --now nginx` registered a service named `--now`;
  options are now understood anywhere, with several units at once, and `--quiet` is honored.
  `service X start|stop|status` now recognizes daemons running under the hook (and no longer hangs
  in `start`); `service NAME` without an action no longer passes the name to the script.
- **cortex-sshd stop** could kill an unrelated process through a stale pid file.
- **Desktop installer:** opening and closing the desktop no longer stops the sound of programs in
  the terminal; one app that fails to download no longer stops all the others, and the ones that
  failed are named; `cortex-desktop remove` removes only what it installed (not apps you installed
  later, not a Mozilla repository you had added); `.zip`, `.7z` and `.tar.xz` open in the archive
  manager and pictures get thumbnails; the icon theme is removed with the desktop.
- **cortex-api:** `tts` finds the speech engines on Android 11 and later; `open` and `xdg-open`
  open `file://` addresses (`cargo doc --open`, Jupyter); `wakelock on|off` sets the lock instead
  of flipping it; the notification no longer says the lock is held after it timed out; the API
  server survives a moment with too many open files.
- **Files app:** a file saved shorter no longer keeps the end of its old content.
- **Sound:** comes back after Android's audio server restarts; stopping and starting quickly no
  longer runs two readers that split the sound.
- **Local server notifications** no longer appear after the service stopped.
- **dpkg's lock** could be dropped when another thread of the app failed to take it.
- **Package lists** of an older release are refreshed when apt keeps them compressed
  (`_Packages.lz4`).
- **The desktop size** no longer stays at an old size after quick turns of the phone.

### Fixed: smaller things

- Terminal: wide characters (CJK, emoji) are not split when lines rewrap; SGR colon sub-parameters
  (`38:2::R:G:B`, `4:0`); legacy mouse reports beyond column 95; the volume keys no longer clear the
  selection or jump to the bottom; dead keys (^ ´ ¨) on a hardware keyboard; Ctrl+/ and Ctrl+? send
  control codes; link underlines and search highlights stay on their characters after inserts and
  deletes; the desktop cursor is drawn where it is when the desktop is shown scaled down.
- Hook: `test -w` is false where writing is not possible (`/proc/cpuinfo`); shebangs with tabs and
  CRLF scripts; `/proc/self/exe` after a failed exec; long socket paths and `unlink` of mapped
  sockets; readlink with the short `/data/data` alias; the whole `/proc/PID/environ`, `/etc/passwd`
  and `/etc/group` are read; `setgroups` checks its count; `mv -n` (RENAME_NOREPLACE) keeps the
  target; `dup2`/`dup3` change nothing when they fail.
- DNS: a larger redirect table that handles collisions and only accepts replies from the server
  asked; NXDOMAIN is no longer answered with a built-in address; EAI_FAMILY for unsupported families;
  ports must be numbers up to 65535; `/etc/hosts` is read without a 1 MB buffer for every lookup;
  `res_ninit` no longer leaks.
- Go programs: ENAMETOOLONG for paths that do not fit, EACCES for files that cannot run, and a
  relative path without a slash is not looked up in PATH.
- Shared memory and locks: memfd locks are released by `dup2` and `close_range`, without races, and
  their clean-up does not depend on the clock; a concurrent `IPC_RMID` no longer removes a SysV
  segment at once; `sem_open` returns the same mapping for the same name; netlink parsing cannot read
  past its buffer.
- Archives and loading: a hole in the tar extractor's symlink guard (`foo/` + `../x`) is closed; a
  hardlink replaced by a symlink points at the right file with usrmerge; a tar without its end marker
  is an error; cortex-exec maps read-only segments read-only and rejects a cut PT_INTERP; cortex-pty
  checks the root prefix at a `/` boundary and checks its arguments.
- Scripts: the desktop installer's message and `--full` follow the options; the CPU graph panel
  plugin, which always showed 0% on Android, is no longer installed; `cortex-sshd --help`;
  `apt show`, `apt policy` and `apt list` fetch the package lists first on a new installation; shells
  no longer leave `/tmp/.cortex-rcwatch.PID` files behind.
- App: time zones such as +05:30 are named by their offset instead of "GMT"; users, groups and dpkg
  diversions are matched by whole entries (`_ssh` is not `ssh`); patching the dynamic linker twice
  changes nothing more; the sound thread no longer wakes every 5 seconds while the desktop is not
  used; `cortex-api toast` and `clipboard-set` take text that starts with `-`; the wake lock's state
  is read from the lock itself.

## 1.30.2 (2026-12-10)

### Fixed

- **Node.js from nvm did not start: `libatomic.so.1: cannot open shared object file`**
  ([#94](https://github.com/ssfuisu/cortex/issues/94)). The Node.js builds from nodejs.org (what
  `nvm install` downloads; v26 LTS among them) need GCC's `libatomic1`, which the minimal Ubuntu image
  does not have. It now comes with the app, as Ubuntu's own package registered in dpkg (so `apt` sees
  it as installed and updates it): put in place when the system is set up, and on the first start of
  this version for an installation that has it already. Checked with Node.js v26.15.0 for arm64: the
  error before, `node -v` working after.
- **Korean (Hangul) did not combine after Backspace: `ㅎㅏㄴ한글` instead of `한글`**
  ([#93](https://github.com/ssfuisu/cortex/issues/93)). The keyboard keeps count of where its cursor
  is; after a delete it counted one back, while the app said the cursor had stayed where it was. As
  that was the same as the time before, Android passed nothing on, and the next syllable seemed to the
  keyboard to begin somewhere else: it gave it up and typed its letters one by one. The keyboard's
  line is now kept the way an editor keeps it (longer after what it commits, shorter after what it
  deletes), so the cursor the app reports is always the one the keyboard expects. A held backspace
  still keeps deleting.

## 1.30.1 (2026-12-09)

### Changed

- **A new app icon:** a white `C` with a `>` and an orange cursor, on a dark background. The
  notification icon and the launcher's themed (monochrome) icon are the same mark.
- **The prompt is as in Termux: `~ $`.** The directory you are in, in green (`~` at home), then `$`.
  The `cortex@localhost:~$` line that earlier releases wrote in `~/.bashrc` is changed to it; a prompt
  you wrote yourself is left as it is.
- **The desktop asks before it downloads.** "Download the desktop?" with what it takes: about
  390 MB to download and about 1.5 GB on the phone (XFCE, its everyday apps and Firefox). The
  download starts only when you say so, from the drawer, the settings or the desktop screen.
- **A new look for the drawer, the tabs and the settings.**
  - The drawer: "Cortex" in a headline font, the desktop, update and settings buttons beside it, a
    line under them; each session in a rounded row with a dot (the accent on the one in use);
    "Keyboard" and "+ New session" as two round buttons at the bottom.
  - The tabs above the terminal: small rounded chips with a dot and the session's number or name;
    the one in use is lighter and has its close button.
  - The extra keys have the terminal's monospace font and a line above them; they stay flush, with
    no gaps between them.
  - The settings: "Cortex Settings" in the headline font with a line under it, the section names in
    small capitals, and every row starting at the page's margin.
  - The app's text is in Instrument Sans, the headlines in Alata (both under the SIL Open Font
    License, in `assets/licenses`).

## 1.30.0 (2026-12-09)

### Fixed

- **The desktop stayed black (only the pointer showed).** When the size of the X screen changed
  after the app connected to it (the desktop was opened while the keyboard was up, or the phone was
  turned), the app and Xvnc went round in a loop: the app asked again and again for the whole screen,
  and Xvnc answered every such request with the screen's layout alone, never with its pixels. Tens of
  thousands of these messages a second, no picture, and a busy CPU. The app now asks for the whole
  screen once after a change of size and then for what changed, as Xvnc expects; the picture comes at
  once. This came with 1.29.1.
- **The lower part of the desktop stayed black when it was opened with the keyboard up.** Its size
  was measured with the keyboard taking part of the screen, and it was not made larger when the
  keyboard went down. The desktop now has the size of the screen without the keyboard; with the
  keyboard up, the view follows the pointer as before.
- **The screen turned off while the desktop showed** (watching a video, reading a page). It stays
  on again while the desktop is on the screen, as before 1.29.1.

Checked against Ubuntu 26.04's Xvnc with XFCE (arm64): opened with the keyboard up, then made
larger, the app's client got the whole desktop (panel, icons, dock) at once, where 1.29.4.3 got
none of it.

### For developers

- RfbClient: one non-incremental FramebufferUpdateRequest after a resize, then incremental ones
  (Xvnc answers a non-incremental request with an ExtendedDesktopSize-only update)
- DesktopActivity: the desktop size leaves out the IME inset; a resize is asked only when it differs
- DesktopActivity: FLAG_KEEP_SCREEN_ON again

## 1.29.4.3 (2026-12-09)

### Changed

- **The desktop comes with XFCE's everyday apps.** `cortex-desktop install` used to install only
  the desktop, its terminal, file manager, text editor and Firefox. It now also installs an image
  viewer (Ristretto), a PDF viewer (Atril), a calculator (Galculator), an archive manager
  (Xarchiver, also in Thunar's menu), a media player (Parole), volume control (Pavucontrol and a
  panel icon), a task manager, screenshots, notifications, the Whisker menu, the Tango icons and
  the usual panel plugins (clipboard, notes, keyboard layout, weather, CPU, network, timer...).
  This is about 117 MB more to download (458 MB on disk). What needs hardware or services Android
  does not give (CD burning, battery, sensors, Wi-Fi, disk mounting, power management) is left out.
  `cortex-desktop install --minimal` installs the desktop without the extra apps. If the desktop is
  already installed, run `cortex-desktop install` again to add them.

### For developers

- Desktop: XFCE's everyday apps and panel plugins installed by default
- New option: `cortex-desktop install --minimal`

## 1.29.4.2 (2026-12-08)

### Fixed

- **opencode 2 did not start: "LocationNotFoundError: Location not found: /home".** Programs made
  with Bun (opencode, Claude Code, Kilo, and `bun` itself) ask the C library for their working
  directory, but open it with system calls of their own, which Cortex's library does not see. The
  library answered with the Ubuntu path (`/home`), a directory that does not exist for those calls.
  A program made with Bun now gets the real path of its working directory, from `getcwd()` and from
  `/proc/self/cwd`; every other program sees the Ubuntu path as before. The same fix makes
  **Claude Code** start ("Error: Can't access working directory") and removes Kilo's **"Code
  Indexing Error: ENOENT"**.

Checked once on this build, in the rootfs of the app on arm64: opencode 2.4.6, Claude Code 2.1.337,
Kilo 7.8.40 and Antigravity CLI (`agy`) 1.5.26 each print their version and open their full-screen
interface (signing in is the next step, which needs an account).

### For developers

- `tests/scripts/test_hook_qemu.sh` checks that a program exporting Bun's symbol versions gets the
  real working directory and that another program keeps the Ubuntu one.

## 1.29.4.1 (2026-12-08)

A release about speed: the same programs, with less work in Cortex's library around them. Measured
in instructions of the library itself (`tests/bench/hook-cost.sh`), so on a phone the gain is
smaller than these numbers, as most of a call's time is spent in the kernel.

### Faster

- **Starting a program** costs the library about 22% less work. The library directories a started
  program gets are now worked out in one pass over `LD_LIBRARY_PATH` instead of one pass per
  directory, and the environment block is freed in one pass instead of comparing every variable
  with every other. Sessions now also set `GCONV_PATH` themselves, so a program no longer changes
  its environment as it starts.
- **Calls that take a path** (`stat`, `open`, `access`, `readlink`, `opendir`...) cost the library
  25-35% less work: the short prefixes it checks on every path (`/proc`, `/dev/shm`, `/home`, the
  `/bin` and `/usr/bin` retry) are compared in place instead of through the C library, a path that
  cannot be in the rootfs is not compared with it in full, and `..` is only looked for in paths
  under `/home`.
- **The desktop** copies each row of pixels it receives in one piece, and its screen is drawn as an
  opaque image, which Android copies instead of blending.

### Changed

- **Version numbers**: the Android version code is now MAJOR·100000 + MINOR·1000 + PATCH·10 + FIX
  (this release is 129041), so that a fix release fits between two versions. Updates install
  as before.

### For developers

- `tests/bench/hook-cost.sh` counts what the library adds to each call with valgrind on a computer,
  no phone needed, and pull requests fail when a call costs more than 10% over
  `tests/bench/hook-cost-baseline.txt`.
- The library is linked with `-Bsymbolic-functions`: its calls to its own functions go straight to
  them, never to a function of the same name in the program.

## 1.29.4 (2026-12-06)

### Fixed

- **Installing python3 (and so the desktop) failed before Android 12** with "Bad system call" in
  python3-minimal's set-up (py3compile). Python 3.13 and newer start a subprocess with
  `posix_spawn()` and a "close the other descriptors" action, which glibc's spawn child carries out
  with the `close_range` system call after it has set every signal handler back to the default:
  Android's seccomp filter lets apps make that call only from Android 12 on, so the child was
  killed. Where the call is refused, the hook now gives the child one close action for each
  descriptor that is open instead.
- **A long path could delete or overwrite another file.** Every Ubuntu path is made an Android
  path by putting the rootfs directory in front of it. When that no longer fit in PATH_MAX, the
  result was cut short, and a shorter name was used: `rm` of a long name that did not exist removed
  a file whose name began the same way, and a write went into that file. Such a path is now refused
  with "File name too long" (ENAMETOOLONG), as Linux refuses one that is too long.
- **Python's multiprocessing failed** (`Lock()`, `Queue()`, `Pool`, `ProcessPoolExecutor`,
  `shared_memory`) with "FileNotFoundError" at its first lock. glibc keeps POSIX shared memory and
  named semaphores (`shm_open`, `sem_open`) in /dev/shm, which it opens from inside itself, and
  Android has none. They are now files of the rootfs's /dev/shm.
- **Every service name was port 80** without /etc/services (it comes with netbase, which the
  bootstrap does not have): `getaddrinfo(host, "ssh")` connected to port 80, and a name that does
  not exist did as well. Cortex now knows the common services (ssh, smtp, imaps, postgresql, mysql,
  redis…) without the file, answers an unknown one with an error as glibc does, and
  `getnameinfo()` gives a port's name ("ssh", not "22").
- **`ps`, `top` and `pgrep` showed every process as root's**: `ps -u USER` and `pgrep -u USER`
  found nothing. A process's /proc directory and the Uid/Gid lines of its status file now give the
  user it runs as.
- **`vmstat 1` and `top` repeated their first sample**: they keep /proc/stat and /proc/vmstat open
  and read them again from the start, and the files Cortex makes for them (Android hides them) did
  not change. They are made again when read from the start.
- **`locale-gen` said "done", yet the locale was missing** ("setlocale: cannot change locale"):
  it stores locales in /usr/lib/locale/locale-archive, which glibc never reads in Cortex (it finds
  them through LOCPATH). Cortex's `localedef` now makes each locale a directory of its own. Run
  `sudo locale-gen` once more for a locale made before.
- **No man pages**: Ubuntu's minimal image drops /usr/share/man when packages are installed. They
  are kept now for the packages installed from here on (`sudo apt install --reinstall PACKAGE`
  brings the pages of one installed before).
- **The NDK's own linux-arm64 tools (clang, lld, llvm-*) did not start** with "relinterp: unable to
  find loader libc_musl.so in rpath $ORIGIN…" (#90). They are musl programs that find their loader
  next to themselves, through /proc/self/exe, which names Cortex's program starter. They are now
  given their library directories, and no longer Cortex's glibc hook (which their loader failed
  on). Cortex's hook cannot be loaded into a musl program, so in these tools Ubuntu's paths are not
  translated and the programs they start themselves (clang starting the linker) cannot be started;
  Ubuntu's clang and lld with the NDK's sysroot do the whole build.

### Known limitations

- `ss` and `ip` still cannot list sockets, addresses or routes: they ask the kernel through
  netlink, which Android does not let apps use. `hostname -I`, `ifconfig`-style programs that use
  `getifaddrs()` and Python's `socket.if_nameindex()` work.

## 1.29.3 (2026-12-05)

### Fixed

- **The desktop stayed black.** Ubuntu 26.04's GTK loads every icon and picture through glycin,
  which first asks bubblewrap (`bwrap`) for a sandbox. Android gives apps no namespaces, and bwrap
  failed with "Can't read /proc/sys/kernel/overflowuid: Permission denied", an answer glycin did not
  know: it took the sandbox for available, no icon could be loaded, and XFCE's session, panel and
  desktop ended at once ("Bail out! … Failed to load …image-missing.svg: Loader process exited").
  Cortex's `bwrap` now answers with bubblewrap's own message for a system without user namespaces,
  and glycin loads images without the sandbox. The desktop, its panel and programs (Firefox, the
  terminal, Mousepad, Thunar) start again.
- **Character set conversions other than UTF-8 failed** in every C program: glibc loads its
  converters (`/usr/lib/<arch>/gconv`) with its own internal calls, which the hook does not see. iconv
  said "conversion from `ISO-8859-1' is not supported", GTK could not take text from the desktop's
  clipboard ("Error converting selection from STRING"), and vim, git and PHP's iconv failed with
  Latin-1 or Windows-1254 (Turkish) text. The hook now sets `GCONV_PATH` to the rootfs's converters of
  its own architecture.
- **uptime, vmstat, ps, top and Node's `os.cpus()`**: Android keeps `/proc/uptime`, `/proc/stat`,
  `/proc/loadavg`, `/proc/vmstat` and most of `/proc/sys` from apps. `uptime` failed ("Cannot get
  system uptime"), `vmstat` too ("Unable to create vmstat structure"), `ps` said "Unable to get system
  boot time" and showed wrong start times, `top` showed no CPU use, and `os.cpus()` was empty in
  Node, so build tools that start one worker per processor started none. Where the kernel refuses
  them, the hook now makes these files from what an app may ask for (the clocks, `sysinfo()`, the
  number of processors, `uname()`), as it did for `/proc/version`. What each processor did is not
  known to an app: it is counted as idle.
- **Node's `os.networkInterfaces()` threw "Permission denied"**, and with it development servers
  that print their network address (Vite, webpack's, Next.js); Python's `socket.if_nameindex()` and
  `hostname -I` failed too. glibc's `getifaddrs()` and `if_nameindex()` bind a netlink socket and ask
  for the links, which Android 11+ refuses apps. Where they fail, the hook asks the way Android's own
  libc does: the addresses (which apps may read) and each interface's name and flags. Hardware
  addresses stay hidden, as Android hides them from apps.
- **Names added to `/etc/hosts` were never found, and service names were unknown**: glibc reads
  `/etc/hosts`, `/etc/resolv.conf` and `/etc/services` from inside itself, where the hook does not
  reach, so it read Android's `/etc` (no resolv.conf, no services). `getservbyname("https")` failed,
  `getaddrinfo(host, "ssh")` was refused or gave port 80, and `gethostbyname()` failed for every name
  ("Host name lookup failure" in Python's `socket.gethostbyname_ex()`, `getent hosts`, Perl, PHP).
  `getaddrinfo()` now looks in Cortex's `/etc/hosts` first and takes service names from its
  `/etc/services`; `getservbyname()`, `getservbyport()`, `getprotobyname()` (Python's
  `socket.getprotobyname("tcp")` failed too) and the `gethostbyname()` family answer from them,
  Cortex's `/etc/protocols` and the DNS fallback where glibc finds nothing.
- **`chsh` called every shell invalid**, `/bin/bash` too, and refused a new one to a user:
  `getusershell()` read Android's `/etc/shells` (there is none) and gave glibc's built-in two. It
  reads Cortex's now.

### Tests

- The emulator test checks iconv (also with an empty environment), bwrap's answer and the made
  files of /proc, the network interfaces, /etc/hosts and /etc/services.
- The package test starts and asks MariaDB as root (`sudo mariadb`), its administrator on Ubuntu: as
  the app's user it was refused ("Access denied for user 'cortex'"), as on any Ubuntu.

## 1.29.2 (2026-12-04)

### Fixed

- **`./script.sh`, gcc, a venv's python and bundled JDKs failed with "Permission denied"**
  ([#84](https://github.com/ssfuisu/cortex/issues/84)). Android reaches the app's storage as both
  `/data/user/0/…` and `/data/data/…`, and the kernel answers `getcwd()`, `/proc/self/cwd` and
  `realpath()` with either. A rootfs path spelled the other way was taken for one of Android's: it was
  not mapped and was started without the exec runner, which Android 10+ refuses for the app's storage
  since 1.29.0 (`bash: ./start.sh: /bin/bash: bad interpreter: Permission denied`,
  `gcc: fatal error: cannot execute '…/usr/bin/../libexec/gcc/…/cc1': execv: Permission denied`,
  `python3 -m venv` then `v/bin/pip`). Both spellings now mean the rootfs, in the hook and in the code
  added to Go programs.
- **`tar -x` failed with "Cannot open: Function not implemented" on kernels before 5.6**
  ([#84](https://github.com/ssfuisu/cortex/issues/84)). GNU tar 1.35 opens every file it extracts
  with `openat2(RESOLVE_BENEATH)` and has no fallback; where the kernel has no `openat2` (or Android's
  seccomp filter refuses it) the hook now walks the path one component at a time with the same
  guarantees (checked against the kernel's own `openat2` in the tests).
- **nano, stty, tty, mc and Python's termios: "Permission denied" / "not a tty"**
  ([#85](https://github.com/ssfuisu/cortex/issues/85)). glibc 2.42+ reads and sets a terminal's
  attributes only with the `TCGETS2`/`TCSETS2` ioctls, which the SELinux policy of apps refuses for a
  pty. `tcgetattr`, `tcsetattr`, `isatty` and `ttyname` fall back to the old `TCGETS`/`TCSETS*` the
  way glibc 2.43 would use them.
- **Go: "SIGSYS: bad system call" in `go run` and "cannot find GOROOT"**
  ([#85](https://github.com/ssfuisu/cortex/issues/85)). Go 1.26's `os/exec.LookPath` calls
  `faccessat2`, which Android's seccomp filter can refuse; system calls newer than Linux 5.1 now
  answer `ENOSYS` in Go programs (Go falls back from it), as they already did in static C programs.
  A program started through the exec runner saw the runner as `/proc/self/exe`; Go programs now see
  their own path, so `go` finds its GOROOT without `export GOROOT=…`.
- **Every command after `apt install build-essential` died with "Illegal instruction"** on older
  ARM cores (and on the emulator). Ubuntu 26.04's build-essential depends on
  `coreutils-from-uutils`, which replaced GNU coreutils with the Rust uutils, built with ARMv8.1
  instructions. `rust-coreutils` and `sudo-rs` are now pinned away, and an empty stand-in for
  `coreutils-from-uutils` keeps build-essential installable next to GNU coreutils. The nightly package
  test of 1.29.1 failed 32 of 34 packages because of this and the first item.
- **rsync: "change_dir#2 … failed: No such file or directory"** for every local copy. `getcwd()`
  answered the directory's Android path while `realpath(".")` and `/proc/self/cwd` gave the Ubuntu
  one; rsync's receiver walks the directory from "/" and looked for `data/data/…` in the rootfs.
  `getcwd()` now gives the Ubuntu path (`/tmp/x`) too.
- **`fexecve()` and `execveat()`** of a program in the rootfs (sudo can start the command this way)
  go through the same path as `execve()` instead of being refused by Android.

### Changed

- README, store text and website: the desktop is XFCE with Firefox (Openbox was removed in 1.29.1).
- The package test fetches with `wget --tries` and `curl --retry` from debian.org: ubuntu.com refuses some of the CI
  machines' connections.

## 1.29.1 (2026-11-28)

### Fixed

- **XFCE Desktop Mode black screen with only cursor visible.** Fixed three interacting causes:
  - Kept `RfbClient` requesting full non-incremental frames until pixel rectangles actually arrive
    for the current screen size, preventing pseudo-only `ExtendedDesktopSize` updates after resize
    from leaving the framebuffer black.
  - Waited for the initial view layout before starting `Xvnc` in `DesktopActivity` and applied top
    display-cutout padding so the XFCE top panel is never obscured behind camera cutouts or lost to
    an immediate out-of-bounds resize request.
  - Pre-created root-owned `1777` `/tmp/.ICE-unix` and `/tmp/.X11-unix` directories, exported
    `XDG_RUNTIME_DIR`, and wrote default `xfce4-desktop.xml` pointing to an installed XFCE
    wallpaper instead of Ubuntu's missing `xubuntu-wallpaper.png`.
- **Desktop removal `dpkg` error (`dbus`, `libpam-systemd`, `systemd-resolved`, `dbus-user-session`).**
  Stopped intercepting `systemd-sysusers` as a no-op in `libcortex-hook.so` and replaced the dummy
  stub with a POSIX-shell `systemd-sysusers` implementation so packages like `dbus-system-bus-common`
  create their required system accounts (`messagebus`). Updated `cortex-desktop remove` to repair
  half-configured packages and run `apt-get remove --auto-remove --no-install-recommends`, and
  updated `systemctl` to handle leading flags (`--system`, `--user`, `--quiet`).
- **Firefox installation during desktop setup.** Added `curl` and `ca-certificates` to desktop
  packages and verified Mozilla's signing key download before configuring the apt repository.

### Changed

- **Automatic XFCE + Firefox desktop installation (removed Openbox).** Removed Openbox ("light")
  from the desktop script and UI. Opening Desktop when not installed now starts installing XFCE and
  Firefox immediately without a chooser dialog.
- **Termux-style flush Extra Keys bar.** Removed margins, outer padding, rounded corners, and key
  borders from the extra keys bar (and the desktop key bar) so keys sit edge-to-edge as clean
  rectangles.
- **Black (AMOLED) is now the default color scheme.**
- **Decluttered Settings and removed unneeded features.**
  - Removed Secure Screen (`FLAG_SECURE`), Keep Screen On (`FLAG_KEEP_SCREEN_ON`), Terminal Font
    selection (uses JetBrains Mono), Session Restore, and background long-command notifications.
  - Removed Clipboard Access (OSC 52), Local Web Servers, and Show in File Manager from Settings;
    all three now remain enabled automatically.

## 1.29.0 (2026-11-27)

### Changed

- **Ubuntu 26.04 LTS (`resolute`, glibc 2.43).** Upgraded the bundled root file system, apt sources,
  dynamic linker patcher, and C development overlay (`devpkgs`) from Ubuntu 24.04 (`noble`, glibc
  2.39) to Ubuntu 26.04 (`resolute`, glibc 2.43), while preserving apt sources for upgraded 24.04
  installations.
- **Default session user is now `cortex@localhost` with passwordless `sudo`.** Sessions start as
  ordinary user `cortex` (`uid=1000`, `gid=1000`, member of `sudo`) with `/etc/hostname` set to
  `localhost` and `cortex ALL=(ALL:ALL) NOPASSWD: ALL` in `/etc/sudoers.d/cortex` (plus `sudo` /
  `visudo` installed in the base image). Files under `/home` default to `1000:1000`.
- **Android `targetSdk` raised from `28` to `35`.** Removes the Android warning about outdated
  platform/privacy targeting when installing the APK. Ubuntu executables running from writable app
  storage are launched via a freestanding `libcortex-exec.so` trampoline stored in the APK's native
  library directory (`apk_data_file`).
- **Removed Root Chroot Mode and separated Android host root from Ubuntu `sudo`/`su`.** Removed the
  in-app root chroot setting and native `cortex-chroot` binary. `sudo` and `su` now operate strictly
  inside Ubuntu without invoking Android phone `su`, while `tsu` / `android-su` (and `su --android`)
  explicitly invoke the device's Android root binary with isolated environment variables.
- **Smaller default Desktop Mode scaling for phones.** Set default desktop scale to `65%` (options
  `50%`, `65%`, `90%`) and `Xvnc` DPI to `96` so desktop apps fit phone screens cleanly out of the
  box.

### Fixed

- **LibreOffice `ERROR: /proc not mounted` startup failure.** Added synthetic `/proc/version`
  fallback across `open`/`openat`/`openat2`/`fopen`/`stat`/`lstat`/`fstatat`/`statx`/`__xstat` in
  `libcortex-hook.so` and in the static Go trampoline (`gosys`).
- **Korean Hangul, CJK IME composing, and hardware keyboard language switching**
  ([#78](https://github.com/ssfuisu/cortex/issues/78)). Replaced `TYPE_TEXT_VARIATION_VISIBLE_PASSWORD`
  with `IME_FLAG_NO_PERSONALIZED_LEARNING`, added full composing buffer state and selection updates
  in `TerminalView`'s `InputConnection`, handled `ACTION_MULTIPLE` text commits, and ignored
  standalone IME language switch key events (`KEYCODE_LANGUAGE_SWITCH`, `ZENKAKU_HANKAKU`, etc.).
- **No audio in CLI sessions and desktop audio latency**
  ([#79](https://github.com/ssfuisu/cortex/issues/79)). Shared the low-latency `CortexAudio`
  AudioTrack streamer in `CortexService` across all sessions, added `cortex-audio` to bring up the
  PulseAudio unix socket + FIFO bridge automatically in CLI login shells, and tuned buffer sizing to
  ~40 ms with idle track release.
- **Relative symlink script execution resolved to Android backing path**
  ([#81](https://github.com/ssfuisu/cortex/issues/81)). Preserved `/proc/self/fd`-independent logical
  root-relative paths when running relative symlinks (`./dsh` -> `/.../dsh` via `g_cortex_root`
  stripping) instead of leaking `$CORTEX_ROOT` into Node.js ESM `import.meta.url`.

## 1.28.0 (2026-11-14)

### Added

- **Users other than root, for the programs.** Until now every program was root and stayed root:
  `su postgres`, `runuser` and a server that drops to its own user only pretended to, and `chown`
  did nothing. Now a process that changes its ids is that user for itself and for everything it
  starts (also through `env -i`), an ordinary user cannot take root back, set-user-ID programs
  (`passwd`, `chsh`) run as their owner, and `chown` gives a file an owner every program sees
  (kept in `/var/lib/cortex/owners`, gone with the file). Files a user makes are that user's. The
  other end of a Unix socket is the user that process runs as, so peer authentication works.
  PostgreSQL's own cluster now works in normal mode: `pg_createcluster`, `service postgresql
  start` and `su postgres -c psql`. The kernel still sees one user, the app's: this changes what
  the programs see, not what they may do.
- **`cortex-api no-fakeroot`**: a shell (or one command) where programs run as an ordinary user,
  `cortex`, instead of root, for tools that refuse root such as Claude Code's
  `--dangerously-skip-permissions`. `sudo` still works in it, `exit` goes back, and the session's
  other shells stay root.
- **Ports below 1024.** Android refuses them to apps, so a server that asks for one gets the port
  8000 above it (80 is 8080, 443 is 8443) and says so once; a connection to the low port on the
  phone itself finds it there, so `curl http://localhost` reaches nginx on "80".
- **Renaming sessions**: a long press on a tab, or on a session in the drawer, gives it a name,
  shown instead of its number and kept when the sessions come back.
- **Store metadata** (`fastlane/`) for IzzyOnDroid and F-Droid.

### Fixed

- **32-bit phones: every stat() through the library answered with nonsense.** Ubuntu's armhf
  programs are built with a 64-bit `time_t` and `off_t`, so their `stat()` is `__stat64_time64`,
  and the library's function of that name passed the call on to the C library's old 32-bit `stat`,
  whose `struct stat` is laid out otherwise: a 12345-byte file had a size of 53021371269120. The
  same went for `lstat`, `fstat`, `fstatat`, `open` (files over 2 GB), `truncate`, `statfs`,
  `setrlimit`, the `utime` family, `sendmsg` and `recvmsg`. Each now goes to the version of its own
  name. A test runs it under qemu-arm.
- **Root could not write its own read-only files.** Root writes a file whatever its mode, the app
  only one its mode allows, so `cp` over postgresql-common's 0444 apt configuration failed with
  "Permission denied". A file of the app that its mode closes is opened for root's programs.
- `getresuid()` and `getresgid()` answered with the app's real ids instead of the ones the programs
  see.

## 1.27.7 (2026-11-13)

### Fixed

- **Podman and other container tools found no cgroups in root mode** ([#72](https://github.com/ssfuisu/cortex/issues/72)).
  The chroot got a fresh `/sys` with nothing mounted on `/sys/fs/cgroup`, and Android keeps its
  own hierarchies somewhere else (`/dev/cpuset`, `/dev/cpuctl`, `/dev/memcg`, `/acct`), so
  `podman info` listed no controllers and dropped the PIDs limit. Root mode now lays the phone's
  cgroups out the way Ubuntu does: the cgroup2 tree when the phone has it at `/sys/fs/cgroup`
  (Android 12 and later), otherwise one directory per v1 hierarchy, with Android's own hierarchies
  bound in and the enabled controllers that have none, often `pids`, mounted. All of it stays in the
  session's own mount namespace.

### Added

- **Proof of where an APK comes from.** Releases are now built on GitHub from the tagged source with
  a build attestation for each APK, so `gh attestation verify Cortex-arm64-v8a-signed.apk --repo
  ssfuisu/cortex` shows the workflow and commit it came from, and every release has
  `SHA256SUMS.txt`. How to check both is in `signing/README.md`.
- **A benchmark you can run next to proot-distro.** `tests/bench/compare.sh` runs the same tests
  (starting programs, file operations, `tar`, pure CPU, Python, `gcc`, `apt-cache`) in whatever it
  runs in and prints a table, so Cortex and proot-distro can be compared on the same phone.
- **The nightly package test results on the website**, failures included, with what is known about
  each failure: [ssfuisu.github.io/cortex/compat.html](https://ssfuisu.github.io/cortex/compat.html).
- **`SECURITY.md`**: what the app can and cannot do to a phone, every permission and why, and how to
  report a problem. **`docs/containers.md`**: Podman and Docker in root mode, including the
  iptables setting kernels without nftables NAT need.

### Changed

- The website, the README and the release notes say plainly how Cortex works: an `LD_PRELOAD`
  library, the technique fakechroot and fakeroot use, rewritten for Android, with no `ptrace` and no
  virtual machine. The old "natively, no containers" wording made it sound like more than that.

## 1.27.6 (2026-11-12)

### Fixed

- **Selecting text on the desktop replaced what had been copied on the phone.** The X server sent
  Android not only what a program copied (the CLIPBOARD) but also every piece of text that was only
  selected (the PRIMARY), so a drag of the mouse over a word in a terminal or an editor wiped the
  phone's clipboard. Only what is copied goes to Android now; text copied on the phone still pastes
  on the desktop with Ctrl+V and with the middle button.
- **`readlink` printed long link targets cut off.** A target that Cortex rewrites is longer as the
  phone stores it (it starts with the app's own directory), and a program that read it into a small
  buffer got it cut off before it was rewritten, shorter than the buffer, so it took that for the
  whole target: coreutils' `readlink`, which starts with 64 bytes, printed
  `/usr/share/postgresql/16/man/man7/ALTER_TEXT_SEA`. Into a buffer smaller than that the phone's own
  path could even come out. The target is now read whole and rewritten before it is cut to the
  buffer, as Linux does.

### Changed

- **lstat() of a link is faster.** The size of a link that Cortex rewrites (those of
  /etc/alternatives, long absolute ones) was found by reading the link again at every lstat() and
  fstatat(): ls -l, cp -a, tar and find paid that for each of them. The size is now kept while the
  link stays the same. Measured on an x86 machine, lstat() of /etc/alternatives/awk went from about
  1,190 ns to 735 ns (530 ns without Cortex). The benchmark has a test for it: `lstat_alt_link`.

## 1.27.5.1 (2026-11-11)

### Fixed

- **XFCE: "Unable to contact settings server. The connection is closed".** Every program in Cortex
  sees itself as root, but the kernel told a server the app's real user for the program at the other
  end of a Unix socket. dbus-daemon compares the two and closed every connection to the session bus,
  so XFCE's settings service could not be reached and the session stopped at that message. The other
  end is now shown as the user programs see for themselves (SO_PEERCRED, received SCM_CREDENTIALS).
  The session bus works for other programs too.
- **XFCE's panel ended at once and the desktop stayed black.** Cortex does not build the database
  of file types when packages are installed, and GTK cannot load an icon without it. `cortex-desktop`
  now builds it, and the database of the programs that open files, when the desktop is installed or
  started and a package has added to them.
- **"Plugin PulseAudio Plugin unexpectedly left the panel".** A library loaded with dlopen() did
  not find what one of its dependencies keeps in a directory of its own (libpulse.so.0 and its
  libpulsecommon). The same kept programs that load libpulse by name from having sound.

- **Every start of the desktop left a PulseAudio behind.** `pulseaudio --kill` looks for a process
  named pulseaudio and found none (Cortex's programs run as ld.so), so the old one was never
  stopped and the new one started without its socket: after the desktop was started again its sound
  went to a daemon nobody listened to. The desktop now keeps track of its PulseAudio itself, and
  ends the ones older versions left.

- **Programs whose libraries name a directory of their own did not start (#67).** fio ended with
  "libceph-common.so.2: cannot open shared object file": its librbd.so.1 finds that library through
  its RUNPATH (/usr/lib/aarch64-linux-gnu/ceph), which ld.so looked for outside Ubuntu's files. The
  directories that libraries name this way are now collected when ldconfig runs (after packages are
  installed, as on Linux) into /etc/ld.so.conf.d/zz-cortex-runpath.conf. This also ends the
  "libpxbackend-1.0.so: cannot open shared object file" lines of GTK programs.
- **PHP's built-in server: "Cannot create lock - Permission denied (13)" (#69).** PHP keeps the lock
  of its opcache in a memory file (memfd), and Android does not let an app lock one. A lock that
  Android refuses on a memfd is now taken on a file of Cortex's own, which the program's children
  share, so `php -S` and PHP-FPM start.
- **PHP extensions looked for their files in Android's tree.** PHP loads every extension with
  RTLD_DEEPBIND, which makes a library call libc directly, past Cortex's library: an extension's
  absolute paths (a certificate bundle, a database file) were not Ubuntu's. Libraries are now loaded
  without that flag.

### Changed

- lstat() of a link in /usr/lib (libssl.so.3 -> libssl.so.3.0.0 and the like) no longer reads the
  link a second time: only a link that can lead into /etc/alternatives is read (#66).
- XFCE starts with its compositor off (shadows and transparency are drawn by the CPU here); it can
  be turned on in Settings > Window Manager Tweaks. The desktops install the SVG icon loader.
- A bug report has the desktop's state and the last lines of its log (`~/.cortex/desktop.log`).

## 1.27.4 (2026-11-09)

### Fixed

- **A custom terminal font copied in or replaced was not used (#58).** With Custom Font selected
  before `~/.cortex/font.ttf` existed, Cortex kept the fallback font, and a replaced file kept the
  old one, until another font was selected and Custom Font again. The file's size and date are now
  checked whenever Cortex comes back to the front, and a new or changed file is loaded.

## 1.27.3 (2026-11-09)

### Fixed

- **XFCE did not start: "BadAccess (attempt to access private resource denied)" (MIT-SHM).** GTK
  and cairo make a shared memory segment, ask the X server to attach it and mark it removed at once,
  before the server has attached it. On Linux a removed segment can still be attached while anyone
  has it attached; Cortex's emulation of System V shared memory deleted it right away, so the X
  server's attach failed and xfce4-session stopped. A removed segment now stays attachable for up to
  30 seconds (or until the program that made it exits), its key is gone at once, and IPC_STAT shows it as removed (SHM_DEST), as on Linux.

## 1.27.2 (2026-11-08)

### Fixed

- **The terminal did not open after a fresh install on some phones.** Every session ended at once
  with "bash: error while loading shared libraries: libtinfo.so.6". On a Xiaomi phone with Android 17
  the bytes the app read of its own Ubuntu archive came out damaged ("corruption detected"), the
  extraction stopped half way, and the app still marked the system installed. The archive is now
  read straight from the APK file and checked against the CRC the APK records for it, the other way
  is tried when one fails, and a system that did not come out whole is never marked installed: the
  app says so and tries again at the next start. A system left half extracted by 1.27.1 is extracted
  again by this version on its own.

### Changed

- **The desktop has its own button at the top of the menu**, a monitor icon left of the update
  check, instead of the long button above the keyboard key.
- The bug report tells the page size of the phone and which essential files of the system are
  missing, if any.

## 1.27.1 (2026-11-08)

### New

- **A desktop (X11), as an add-on.** The menu's *Desktop* button, or *Settings > Desktop*, installs a
  light Openbox desktop (panel, files, terminal, editor; about 150 MB) or XFCE (about 500 MB), and
  Firefox if you tick it (from Mozilla's apt repository, since Ubuntu's package needs snap). It is
  downloaded in a new terminal session, so apt's progress shows. Then the same button opens it in its
  own screen: Ubuntu's Xvnc runs on a Unix socket only the app can open, no network port, and the app
  draws it itself. Tap to click, long press for the right button, drag to hold the left one, two
  fingers to scroll or zoom, or touchpad mode if you prefer a pointer. The bar under it has the
  keyboard, Esc, Tab, Ctrl, Alt, Super and the arrows. The clipboard is shared both ways, sound plays
  on the phone (PulseAudio), and turning the phone resizes the desktop. It keeps running when you
  leave the screen (*Stop* ends it), and programs started in the terminal open on it while it runs.
  From the shell: `cortex-desktop install|start|stop|status|remove`. Everything is drawn by the CPU,
  fine for editors and browsing, slow for games and video.
- **`ldconfig`, `/etc/ld.so.conf.d` and `ldd`.** Libraries in a folder listed in
  `/etc/ld.so.conf.d/*.conf` (after `sudo ldconfig`, as on a PC) are now found by the programs that
  need them, and `ldd` lists a program's libraries from Ubuntu's files instead of failing. Calling the
  loader directly (`/lib/ld-linux-aarch64.so.1 ./program`) gets the same folders.
- **System V shared memory (`shmget`, `shmat`).** Android has none; Cortex now emulates it with
  files, so X programs get MIT-SHM and other programs that use it (some databases, older IPC code)
  work.

### Fixed

- **Plugins with libraries of their own.** A library opened with `dlopen()` whose dependencies are in
  its own RUNPATH folder (PulseAudio's modules, some Python and GTK plugins) failed with "cannot open
  shared object file"; Cortex now finds them in Ubuntu's files.
- **Programs that check who is on the other end of a socket.** Credentials sent over a Unix socket
  (`SCM_CREDENTIALS`) carried the emulated root user, which the receiver refused because the kernel
  knows the real one; PulseAudio's clients were cut off with "Connection terminated". The real ids are
  sent now.

## 1.26.50 (2026-11-07)

### Fixed

- **Programs that keep their libraries in a folder of their own (`adb`, `fastboot`).** Ubuntu's
  `adb` stopped with "libbase.so.0: cannot open shared object file" although the library was
  installed: like `fastboot`, it finds libbase, liblog, libcutils, libziparchive and its own
  libssl/libcrypto in `/usr/lib/aarch64-linux-gnu/android` through the RUNPATH written in the
  program. The loader opens that folder by itself, and looked for it in Android's own files instead
  of Ubuntu's. Cortex now reads a program's RUNPATH (or RPATH) when it starts it and hands the
  loader those folders inside Ubuntu, so `sudo apt install adb` and then `adb devices` work, and so
  do other programs built the same way. Nothing to reinstall: the programs work after the update.

## 1.26.49 (2026-11-07)

### Fixed

- **Programs that talk to each other over local TCP (#51).** When a program started listening on a
  port, Cortex connected to it once to see whether it serves web pages (for the "open in browser"
  notification). A server that waits for one connection, such as Gradle's daemon, the Kotlin daemon or
  a JVM test, took Cortex's connection instead of the one it waited for and read the end of it:
  `connect()` and `accept()` worked, but the data never arrived (`EOFException`), and `./gradlew`
  failed with "Did not receive connection preamble within 10s". Cortex now only asks servers on a port
  the program chose below the kernel's own range (which starts at 32768 on most phones), not those on
  a port the kernel picked for them. `npm run dev`, `vite`, `python3 -m http.server` and `jupyter`
  (3000, 5173, 8000, 8888) still get the notification as long as their port is below that range.

## 1.26.48 (2026-11-04)

### Faster

- **Programs a shell starts.** A shell (and make, dpkg, perl) starts a program with `fork()` and then
  `execve()` in the child, where every page written is a copy of the parent's. Cortex's exec code found
  what it needs (glibc's functions behind its own, the rootfs' ld.so, its own path, the hard link table,
  the app's ids) in each child again and copied whole 4 KB buffers there, about 40 page faults before
  the program even started. The first `fork()` of a process now finds these in the parent, a process
  that keeps forking also rehearses an exec once, and the exec code writes only the bytes it needs:
  a loop of 300 `/bin/true` in bash takes 13% fewer page faults and 8% less CPU time than before
  (measured in a test rootfs; the loss against the same programs without Cortex fell from 84% more page
  faults to 59%, and from 23% more CPU time to 13%).
- **Relative symbolic links.** `readlink()` and `lstat()` no longer normalize a relative link in
  case it leads into `/etc/alternatives` when neither the link nor its target has "alternatives" in it:
  `cp -a` of `/usr/share/doc` runs 8% fewer instructions, `ls -la /usr/bin` 2% fewer.

### For developers

- `tests/bench/run-micro.sh` has `fork_true`, a program started the way a shell starts it.

## 1.26.47 (2026-11-02)

### Fixed

- **Ctrl, Alt and Shift of a hardware keyboard (#47).** The terminal only looked at its own CTRL and ALT
  keys, so a hardware keyboard's Ctrl+C sent nothing, Ctrl+Left was a plain Left and Shift+Left could not
  select in an editor. They now count like the on-screen keys: Ctrl+letter sends the control character,
  the arrows, Home, End, Page Up and Down, Insert, Delete and F1 to F12 get xterm's modifier (Ctrl+Left is
  `ESC [1;5D`, Shift+Left `ESC [1;2D`), Shift+Tab is the back tab and the left Alt puts ESC in front of a
  key (Alt+B, Alt+F). The right Alt (AltGr) still types the characters it types on the layout, such as @.
- **`system()` and `popen()` of C programs (#49).** glibc starts their shell from inside the C library,
  where Cortex's library did not see it, so the kernel ran Android's own `/bin/sh`, which failed with
  `CANNOT LINK EXECUTABLE "sh": ...libc.so has bad ELF magic`. Python's `os.system()` and everything else
  that uses them failed. Cortex's library now has its own `system()`, `popen()` and `pclose()`, which start
  Ubuntu's `/bin/sh` as `execve()` does.
- **A directory that has lost its owner's rights is repaired when a name is refused in it (#44).**
  1.26.46 stopped `dpkg` from leaving new directories unusable (it makes a directory with mode 0 and
  sets the mode a moment later), but the directories that an earlier version had left at mode 0 stayed
  so, and `apt` still failed with "Permission denied" in them. When a call that makes or removes a name
  (`open` with `O_CREAT`, `mkdir`, `symlink`, `link`, `rename`, `unlink`, `rmdir`) is refused in a
  directory that is the app's own, Cortex's library now gives the directory its owner's read, write and
  search rights and makes the call once more, as root would not have been refused. It also serves a
  read-only directory that a package made. The repair by hand in the notes of 1.26.46 is no longer needed.

### For developers

- `tests/scripts/test_hook_qemu.sh` runs a program as the user `nobody` (the kernel never refuses root)
  in directories at mode 0 and checks that each of the six calls works and that only the owner's
  rights are added.
- `tests/scripts/test_go_programs.sh` runs a C program's `system()` and `popen()` (reading and writing)
  under the library and checks that Ubuntu's shell runs them and sees the rootfs, with their exit status.

## 1.26.46 (2026-10-30)

### Added

- **Copy and paste shortcuts of a hardware keyboard (#41).** Ctrl+Shift+V, Ctrl+Alt+V (Termux's) and
  Shift+Insert paste; Ctrl+Shift+C and Ctrl+Insert copy the selection (without a selection they are not
  taken: the program gets the keys as before). A held key pastes once. Ctrl+V alone stays with the
  program (the shell's quoted insert, vim's block selection).

### Fixed

- **A Go program built for Android could not start other programs (#42).** `GOOS=android go build`
  makes a position-independent file that asks for Android's own linker, so Cortex took it for a
  dynamic program and started it through Ubuntu's loader without the change it gives Go programs. It
  made its own system calls with Android's paths, and `gh repo clone` failed with "fork/exec ...git: no
  such file or directory" (the kernel looked for git's interpreter in Android's files). Such a program
  now gets the change as any Go program does, from `execve()` and from `posix_spawn()`.
- **micro hung at start-up (#43).** micro asks for the clipboard before it draws anything and waits for
  the answer; when Cortex did not answer, it waited for as long as the call took (up to the ten seconds
  the app gives a request), more than once. `termux-clipboard-get` and `termux-clipboard-set` now give
  up after two seconds (`CORTEX_API_TIMEOUT`), the calls that follow fail at once for ten seconds, and
  the app itself stops waiting for the clipboard after three.
- **"Permission denied" in directories that `dpkg` had made (#44).** `dpkg` makes a directory with
  mode 0 and sets the mode a moment later; when that change did not take (the library reports a
  `chmod` that fails as done), the directory stayed at 0 and no file could be put in it. A new directory
  now keeps its owner's read, write and search rights, as it would for the root that programs see. Directories
  left at mode 0 by an earlier version are repaired with
  `find /usr /var /etc /opt -xdev -type d ! -perm -u=rwx -exec chmod u+rwx {} \;`.

### Documentation

- The README says what `pip install` answers with `externally-managed-environment` (Ubuntu's own rule,
  PEP 668) and how to install Python packages, and that `ss` and `/proc/net/tcp` are closed to apps by
  Android.

### For developers

- `tests/scripts/test_go_programs.sh` builds the test program for `GOOS=android` too and checks that
  bash and `posix_spawn()` start it so that it sees Ubuntu's files and starts Ubuntu's programs.
- `cortex-api` gives up after `CORTEX_API_DEADLINE` seconds (and notes the failure in the file
  `CORTEX_API_DOWN` names, for the ten seconds in which calls fail at once). It is done in bash itself
  (`read -t`): the clipboard commands start `cortex-api` with `exec`, as before, and no process waits for
  another. A first version ran `timeout` from the shell; on the API 35 emulator that process hung after
  `vfork`, so the deadline moved into `cortex-api`.
- `tests/scripts/test_shell_scripts.sh` has the clipboard commands talk to a stand-in app that does not
  answer; `tests/scripts/test_hook_qemu.sh` checks the mode of new directories.

## 1.26.45 (2026-10-28)

### Fixed

- **The Select all, Copy, Cut and Paste buttons of a keyboard did nothing (#32).** A keyboard asks the
  app for them as the system's editing actions (or sends the Copy, Cut and Paste keys), and the
  terminal answered none of them: only its own bar, shown after a long press, worked. They now select
  all the text of the terminal, copy the selection, and paste, and the terminal tells a keyboard that
  copies by itself what is selected.
- **Delete over a selection** only took the selection away and deleted a single character (#32). With
  the cursor in the selection (all of it selected, say), delete now clears the command line you are
  typing. The text above it belongs to the programs and stays. Not in a full-screen program (vim,
  nano), where the keys that clear the line mean other things.

## 1.26.44 (2026-10-27)

### Added

- **A white color scheme** ("Light", in *Settings > Color Scheme*): dark text on white, with the colors
  of GitHub's light terminal, which all can be read on white (the 16 colors are checked by a test).
  It is for the whole app, like the other schemes: the tabs, the keys, the drawer, the settings, the
  dialogs and the system bars (with dark icons) follow it. Selected text is shown on a light blue
  instead of white, which would not show on white.

### Changed

- **A cleaner drawer and tabs.** A session in the drawer is just *Session N* (and ROOT, for a root
  session), with the close button: the number in a box and the directory under it are gone. The
  header of the drawer is the name of the app and the two buttons: the `>_` mark and the line
  *Ubuntu 24.04 LTS* are gone (also from the first-start window). The tabs above the terminal show
  the number of the session, not its directory, so they no longer change as you `cd` (and the
  directories are no longer looked up every few seconds for them).
- The settings list and its choice dialogs (font, font size, language...) are in the colors of the
  scheme: the texts, the headings and the switches were of one fixed color, and could not be read on
  a light scheme. The back arrow of the settings is in the scheme's color too (it was white on the
  light bar).

### Fixed

- **Kilo (and other programs made with Bun) failed with "ENOENT: no such file or directory, realpath
  '/home'".** Bun finds the path of a directory with `readlink("/proc/self/fd/N")` and then goes on
  with system calls of its own, which the hook cannot see. The hook took the rootfs off that path, so
  the directory was `/home`, a path that does not exist for such calls. The link now gives the real
  path, as `getcwd()` does.
- **Characters of the supplementary planes that take one cell took two** (the block sextants that
  Kilo draws its logo with, the Material icons of the Nerd Fonts, mathematical letters). Each one
  pushed the rest of the line a cell to the right, so the logo of Kilo was out of shape. They take
  one cell now, as `wcwidth()` says for the programs; emoji, which are two cells wide, are as they
  were.
- **The sextants showed as boxes on phones whose fonts lack them.** The terminal draws them itself,
  from rectangles, so they are right on every phone and the parts of neighbouring cells meet without
  a gap.

## 1.26.43 (2026-10-27)

### Fixed

- **Chinese (and Japanese, Korean and emoji) overlapped in the terminal.** The terminal gave every
  character one cell, but these characters are two cells wide: their glyphs were drawn over the next
  character, and programs, which count them as two (bash, `ls`, `vim`, `tmux` use `wcwidth()`), put
  the cursor and the rest of their lines two cells on from where Cortex had them, so the text of a
  line, the cursor and the edits of the line editor (a deleted character, a redrawn prompt) were off
  by one cell for each character. Now:
  - A wide character takes two cells (the first holds it, drawn over both) and the cursor moves two;
    at the end of a line, when one cell is left, it goes to the next line as in `xterm`.
  - What Unicode's East Asian Width table (15.1) gives wide or fullwidth is wide: Chinese, Japanese
    and Korean text, the CJK punctuation, the fullwidth forms and the emoji (`wcwidth()` of the
    Ubuntu image says the same). Box-drawing and the other characters of one cell are as before,
    and the invisible ones (zero-width space and joiner, variation selectors) take no cell.
  - Writing, erasing, deleting or inserting over half of a wide character blanks the other half, so
    no half is left; the cursor over one covers both cells, and a long press selects the whole
    character.
  - Copying, the transcript, the search and the links count a wide character once and mark the right
    cells; the text is the same when the line is rewrapped.
  - Typing: the keyboard's text was sent per UTF-16 character, so an emoji typed arrived as two
    question marks; it is sent whole now. A keyboard that composes a word first (the pinyin of a
    Chinese word, Japanese kana) has the word on the line while it composes; the text it commits now
    replaces it instead of being added after it.
  The tables are made by `tests/scripts/gen_char_width.py`.
  Limits: the few characters of the supplementary planes that are one cell wide (the mathematical
  letters, say) are held in two, so a line with one has the cursor a cell ahead of the program; and
  when the terminal is rewrapped (turned, resized) exactly between the two cells of a wide character,
  the character is cut at the row's edge (the text is right, the glyph is clipped, or for an emoji
  not drawn there). Combining accents take a cell of their own, as before.

## 1.26.42 (2026-10-26)

### Changed

- **A new app icon** (#30): three cards, the front one with a prompt, in the design that
  [hasanelfalakiy](https://github.com/hasanelfalakiy) suggested. Thank you! It is an adaptive icon
  drawn as vectors (sharp at any size and in any shape the launcher cuts it to) and has a monochrome
  layer, so Android 13's themed icons show it in the colors of the wallpaper.

### Fixed

- **Holding backspace deleted one character** (#32). The terminal keeps no text of its own (what is
  typed goes to the program at once), and a keyboard that sees nothing before the cursor deletes
  once for a held backspace and stops (Gboard). The keyboard is now shown one space before its
  cursor, and the space again after each delete, so a held backspace keeps deleting, one character
  of the command line each time.
- **Copy and paste** (#32): the bar with *Copy*, *Paste* and *Select all* that comes up after a long
  press was placed as if the terminal began at the top of the window, so it was over the tabs or,
  on the first rows, under the status bar where it could not be tapped. It now goes above the
  selection, or under it when there is no room, always over the terminal; it is in the colors of
  the scheme and in the language of the phone. Editors that use a clipboard program find one:
  `termux-clipboard-set` and `termux-clipboard-get` (the names Neovim's and Helix's clipboard look
  for) use Android's clipboard through `cortex-api`, so `"+y` and `"+p` work. Copying with OSC 52
  (tmux, Neovim's `osc52`) worked before and still does.
- **The update download was a card on a gray card** (#33). Dialogs (the update, the download, exit,
  storage access, root mode, the color schemes) are now one rounded card in the colors of the
  interface, with the progress bar and buttons in its accent.

## 1.26.41 (2026-10-26)

### Changed

- **No more `~/storage` link to the shared storage.** Versions before made `~/storage -> /sdcard` in
  the home directory. It was not needed: `/sdcard` works as it is (Cortex has the "all files"
  access), and a command that deletes *through* the link (`rm -rf ~/storage/*`, `find -L ~ -delete`,
  a tool or an AI agent that follows links) empties the phone's shared storage. Deleting the link
  itself, or the home directory, never touched what it points to, and Cortex's own code (the Files
  app's delete, the backup, the reinstall) never followed it; the link was only a risk waiting for
  the wrong command. Cortex no longer makes it, and takes an old one that still points to
  `/sdcard` away once, when it starts after the update (the link only: it is a pointer, nothing in
  the storage is touched). `ln -s /sdcard ~/storage` makes it again; a link you make is left alone.
- The reinstall of the base system removes `home/ubuntu` as a link-safe delete: a link inside it is
  removed, never followed.

## 1.26.40 (2026-10-25)

### Fixed

- **redis, nginx and PostgreSQL install.** The Ubuntu image kept only `root`, `daemon` and `cortex` in
  `/etc/passwd` and `/etc/group`, but the scripts of packages use the system users and groups every
  Ubuntu has (`man`, `www-data`, `adm`, `tty`, `staff`...): `apt install redis-server`, `nginx` or
  `postgresql` (and any package whose man page the man-db trigger makes, with `setpriv --reuid=man`)
  stopped halfway. Cortex now adds what is missing from the list Ubuntu's own `base-passwd` keeps in
  the image (`/usr/share/base-passwd`), with locked entries in `/etc/shadow` and `/etc/gshadow`, and
  changes nothing that is there. redis then starts and answers (`PONG`) in the emulator test, nginx
  installs and serves a page. PostgreSQL installs too, but its server refuses to run as root and an
  app cannot become another user, so the cluster the package would make is not made outside root
  mode (`psql` works). MariaDB (`mariadb-server`) installs, starts and answers queries.
- **ripgrep, `rustc` and `cargo` crashed at the first file they opened.** Rust asks whether `statx`
  exists by calling it with a NULL path; glibc's header says the path is never NULL, so the compiler
  deleted the hook's check. Both programs now work (emulator test: ripgrep and Rust's hello world).
- **`chfn` and `adduser --gecos` (which PostgreSQL's installation runs) failed** ("Authentication
  failure"): Ubuntu's libraries found Android's SELinux and PAM's root check then refused root.
  SELinux is off for Ubuntu's programs, and the shadow database is read from the image's
  `/etc/shadow` (`getspnam`).
- **`go run` and `go build` could crash at random** (a segmentation fault in the Go tool): the
  scratch memory that Cortex's change in a Go program uses for the paths it rewrites was shared by
  goroutines that ran at the same time. Each slot now belongs to the goroutine that took it until
  it is done (the build runs a stress test: 96 goroutines read 200 files 300 times each). And the
  slot of a program that was started (by a vfork child, whose execve does not return) is given back
  when the goroutine goes on; before, a program that started programs from more than 64 goroutines
  at once could wait for a slot for good.
- **`sudo` and `su` on a phone without root said "root not found".** `sudo apt install x`, the first
  line of nearly every guide, now runs the command as it is (Cortex's shell is root inside Ubuntu as
  far as the programs can tell); `sudo -u USER`, `sudo -i`, `su USER` (in the shell that user has),
  `su -c CMD` and `su -` work through `runuser` and the shell. On a phone that gives Cortex real root they still ask Android for it.
- **After another color scheme was chosen, the old one came back as a block** (#29): close the
  keyboard and the rows the terminal grew into showed the previous scheme's background, in the size
  of the keyboard. The cells of a session keep the colors the scheme had when they were written, and
  a change of scheme only changed what was drawn next. Cortex now carries the new scheme into the
  screen, the scrollback and the other screen of every session when it is chosen (the default
  colors and the 16 ANSI ones; the 256-color and 24-bit colors of programs are the same in every
  scheme).
- A program that called `putenv()` or `setenv()` and then `execv()` before it used any file could
  crash in the exec (the hook set its variables only then, and the block the program had passed was
  freed by that). The hook now starts before the program does.

### Faster

- **Starting programs.** What the library adds to starting a program is about half of what it was.
  The look for the ARM translator's memory files (x86 emulators and Chromebooks; a phone has none)
  asked about each descriptor from 3 to 63, 61 system calls in every program; it now reads
  `/proc/self/fd` once, and only in the first program of a session: the ones it starts are told
  there is nothing to find (`CORTEX_NT=0`). `ld.so` is given every library directory once instead
  of twice, and the environment is prepared with a fifth of the comparisons. Measured against 1.26.39
  with the same benchmark on one x86 machine: the library's share of starting `ld.so` 457 µs ->
  189 µs, starting a program as a shell does 16% faster, a script 11%. Counted with qemu-user a
  program that does nothing makes 177 system calls instead of 236 (170 without the library), a
  shell starting a program five times 548 instead of 916, a login shell 1,111 instead of 1,357,
  `dpkg -l` 569 instead of 752, `ls -l` 713 instead of 837.
- **Less waking of the phone.** The watch for local web servers looked every 3 seconds even when
  nothing was listening, and on Android 10 and newer every look asked `/proc/net`, which they
  refuse (each refusal a line in the system log). There it now looks every 15 seconds when there is
  nothing to follow and asks `/proc/net` again only every 10 minutes; the hook's own reports still
  wake it at once, and a server that does not answer yet is looked at again within 3 seconds.
- No warning from the compiler or the Android SDK that the code can avoid: the unused function and
  variable, `stopForeground(true)` and `scaledDensity` are replaced.

### For developers

- `tests/scripts/test_hook_qemu.sh` runs the hook under qemu-user with small programs (statx with a
  NULL path, SELinux, the shadow file, the translator's descriptors, `CORTEX_NT`, `putenv` +
  `execv`); the build runs it. `tests/scripts/test_go_programs.sh` has a stress test of the Go
  change. `tests/scripts/test_shell_scripts.sh` covers `sudo` and `su` without root.
- The package compatibility run takes the packages to test (`only`; a name that is not in the table,
  or a list that is not names, fails the run instead of testing nothing or everything) and the APKs
  of a dry run (`apk_run`); the nginx test installs the `curl` it needs, and PostgreSQL has a client row (passes)
  next to the server row (a known gap outside root mode: the server refuses to run as root, and an
  app cannot become another user).
- Known gaps, seen in the x86 emulator only: Go programs and the JVM's compiler crash inside the
  emulator's ARM translator (a Go program also when it is not changed by Cortex; they run under
  qemu-user and on phones).

## 1.26.39 (2026-10-25)

### New

- **Programs written in Go see Ubuntu.** A Go program built without cgo (`gh`, `lazygit`, `fzf`,
  most single-file tools you download) makes its own system calls, so Cortex's library was never
  loaded into it: it looked for `/etc/resolv.conf`, `/etc/ssl` and `/bin/sh` in Android's files, and
  could not start Ubuntu's programs. Cortex now changes such a program's file once, before it
  starts it, so that it sees Ubuntu's files and starts Ubuntu's programs as everything else does.
  The file keeps its size and its time; a newer Cortex replaces the change with its own, and
  `CORTEX_NO_GOSYS=1` takes it out again and adds none (the program then runs as it was built).
  It works for AArch64 programs built with Go 1.19 or newer (tested up to 1.27); in root mode a
  changed program works as any other. Root mode is no longer needed for them.
- **Session tabs.** A strip above the terminal with one tab for each session, named after the
  directory its shell is in; the one on screen is in the accent color with a close button, and a
  `+` starts a new session. Settings > Session tabs turns it off.
- **Seven more color schemes**, thirteen in all: Solarized Dark, Monokai, Rosé Pine, Everforest,
  GitHub Dark, Ayu Mirage and a pure black one for OLED screens. Settings > Color Scheme shows each
  as a small piece of terminal in its own colors.
- **A way back to the end.** While the terminal is scrolled back, a thin thumb at the right edge
  shows where it is in the history and a round button takes it back to the newest line.

### Improved

- **The interface takes the colors of the color scheme.** The keys, the drawer, the search bar, the
  tabs, the links and selection handles, the first-start dialog, the settings and the status and
  navigation bars are made from the scheme's own colors, so choosing Nord changes the keys as much
  as the text. Text on them is moved only as far as it needs to be to read well, also in schemes
  with little contrast of their own (Solarized).
- The keys are flat and rounded, in monospace, and sink a little under the finger; CTRL and ALT
  light up in the accent while they wait for a key. The drawer has the app's mark, a card for each
  session with its number and directory (and the ROOT badge) and a filled New session button.
- The first start's progress is a dialog with the app's mark and a bar with the percentage, in the
  scheme's colors.

### For developers

- `tests/scripts/test_go_programs.sh` builds a Go program for arm64, a root file system of Ubuntu's
  own arm64 bash and the cross C library, and runs it under qemu-user: what it sees, what it
  starts, that the change is made once, replaced by a newer one and undone exactly, and that it
  does nothing in a chroot. The build runs it with Go 1.19 and 1.23. The emulator test runs the
  program too (the x86 emulator's ARM translator crashes on static Go programs, also unchanged
  ones, which the test tells apart by running the program with `CORTEX_NO_GOSYS=1` first).
- The emulator test checks that a second session starts and takes a picture of the color scheme
  list. Unit tests cover the tabs, keys, search bar, layouts and dialogs on the JVM, and the
  contrast of the interface's text in every color scheme.
- The nightly package compatibility run started `apt-get` through `timeout`, which puts it in the
  terminal's background where it is stopped (SIGTTOU) at its end; it uses `timeout --foreground`.

## 1.26.38 (2026-10-24)

### New

- **Sessions come back.** When Android ends Cortex (to free memory, or for an update of the app),
  its sessions are there again at the next start: as many as there were, the one that was shown,
  each in its folder and with the end of its output, dimmed. The programs that ran in them have
  stopped and start anew. Leaving Cortex with Exit closes them for good; Settings > Sessions turns
  it off.
- **Your own keys above the keyboard.** `~/.cortex/keys` sets the rows (up to 4) and keys (up to 12
  a row): names such as `ESC`, `CTRL`, `UP`, `F5` or `PASTE`, symbols such as `|` and `~`, and text
  such as `gs="git status\n"`. Cortex uses the file as soon as it is saved and says what is wrong
  with one it cannot use; `~/.cortex/keys.example` explains it and has the keys as they are now.
  The keys F1 to F12 are new, and CTRL then an arrow key moves by words (`CSI 1;5D`, as xterm sends
  it).
- **Text size with two fingers**: spreading or pinching them on the terminal changes it; Cortex
  keeps the size.
- **An SSH server in one step.** Settings > Remote access > Start the SSH server (or `cortex-sshd`)
  installs Ubuntu's OpenSSH the first time, starts it on port 8022 and shows how to connect from a
  computer. `cortex-sshd key 'ssh-ed25519 ...'` lets a computer's key in, `cortex-sshd enable`
  starts the server with Cortex every time, `cortex-sshd stop` ends it.
- **Local web servers in the notifications.** When a program in Cortex serves web pages
  (`npm run dev`, `python3 -m http.server`, Jupyter...), a notification opens them in the browser
  or copies their address, and goes away when the server stops. Settings > Notifications &
  Clipboard turns it off.
- **Backups with the installed packages.** `cortex-backup` also keeps the list of the packages
  installed with apt and the apt sources of other vendors (such as NodeSource); `cortex-backup
  restore` installs the missing ones again after asking (`--no-packages` leaves them out,
  `cortex-backup packages` does it later).
- `cortex-api network` lists the phone's addresses, which `ip` and `ifconfig` cannot get from
  Android.

### Improved

- **A smaller app that unpacks faster**: Ubuntu's files are compressed with Zstandard, which the
  app decompresses itself, on a thread of its own, while it unpacks them. The APK is 31 MB instead
  of 40.5 MB (arm64-v8a) and 29 MB instead of 37.9 MB (armeabi-v7a).

### Fixed

- **git works in your repositories**: it refused them with "detected dubious ownership".
  Programs in Cortex run as root, but the files they made showed the app's own user as their owner;
  now they show root, as `ls -l` already did by name. This also lets `tmux` start (its socket
  directory had "unsafe permissions"), `ssh` read `~/.ssh/config` ("Bad owner") and the SSH server
  start.
- Servers that take connections with `accept()` (OpenSSH's among them) get them: the call is made
  as `accept4()`, the one Android's seccomp filter is made for. On the emulator it answered with a
  descriptor that did not exist.
- sshd's privilege-separated user has root's ids, as apt's sandbox user is root: Cortex cannot drop
  privileges, and sshd ended each connection when it found it could take them back.
- Programs built with `_FORTIFY_SOURCE` (all of Ubuntu's) get the hook's answer from `getgroups()`
  and `recvfrom()` too: their checked variants went past it, and sshd ended each login on
  "getgroups: Invalid argument".
- On x86 devices and emulators, which run Cortex through Android's ARM translator, programs that
  close all their descriptors (sshd does at start) no longer close the translator's own memory file
  with them, and limits that leave a process no new descriptors or file writes (sandboxes such as
  sshd's set them before login) are not applied: the translator aborted in sshd's processes.

### For developers

- The GitHub Actions run on Node 24 and are pinned to commits; Dependabot keeps them current.
- The emulator test also runs on Google's 16 KB page size image of Android 15 (without the checks
  that install packages: its ARM translator spins forever in apt's first update), checks the
  restored session, the SSH login with a key, the web server notification and that the files
  Cortex makes are root's. Its adb commands have time limits, so that a stuck emulator ends the
  test at its timeout.
- A nightly run installs about 30 popular packages (Python, Node.js, gcc, Rust, Go, Java, git,
  PostgreSQL, Redis, nginx...) in the latest release on the emulator and shows which work in its
  job summary.

## 1.26.37 (2026-10-24)

### New

- **The fastest Ubuntu mirror.** After the first start Cortex measures Ubuntu's mirrors once and
  lets apt use the one that answers fastest from where the phone is, if it has the current
  packages and is clearly faster than Ubuntu's own server (which is slow from some countries).
  Security updates still come from Ubuntu's server, and apt checks every package against Ubuntu's
  signature as before. `cortex-api mirror show` tells which mirror apt uses, `cortex-api mirror
  auto` measures them again and `cortex-api mirror official` goes back to Ubuntu's server. Sources
  changed by hand are left alone.
- **Send a bug report** (Settings > Community & Support): a text file with the versions of the app,
  Android and Ubuntu, the state of root mode and the app's own log, shared with an app you choose.
  Nothing is sent otherwise.
- The first start shows how far unpacking Ubuntu has got.

### Improved

- **The app is half the size.** It no longer contains Ubuntu's package lists, which were weeks old
  by the time the app was installed: the first `apt install` (or `apt upgrade`, `apt search`...)
  runs `apt update` by itself.
- **Hard links** made by one program are now seen by all others, also after Cortex restarts:
  `ln a b` and then `ls -li` or `stat` show the same inode and a link count of 2, as tools such as
  `tar`, `rsync -H`, `du` and `find -samefile` expect. (Android does not let apps make real hard
  links, so Cortex copies the file and shows the copies as one; a copy that is written to becomes a
  file of its own.)
- New terminal sessions start faster, without copying the app's memory.
- The terminal takes in plain text (build logs, `cat` of a big file) about twice as fast, and
  finding links in the output costs less.
- Looking at symlinks (`ls -l`, `find`, `stat`) is faster in normal mode.
- The first start and updates of the app look for Ubuntu's dynamic linker only in the library
  directories instead of the whole system.

### Fixed

- On Android 14 the settings reached under the navigation bar, which covered the last ones.
- `~/.local/bin/reload` was only installed from the second start on.
- `cortex-api` could stop with a crash of Android's ARM translator on x86 devices (emulators,
  Chromebooks): it opened its connection on file descriptor 3, which the translator uses itself.

### For developers

- `BootstrapManagerFlowTest` runs the first start, later starts, the update after a new release and
  the extraction on the JVM with Robolectric, on the test machine's file system.
- `UbuntuOnDeviceTest` (`app/src/androidTest`) installs Ubuntu on a real phone and runs commands in
  it; CI runs it on Firebase Test Lab once the repository is set up for it (`tests/device/README.md`).
- The emulator test also installs the 32-bit APK, on the Android 11 emulator (the only one that
  runs 32-bit ARM code; its translator stops Ubuntu's armhf programs, so that test ends with the
  installed and set-up system), and compares the start-up times with earlier runs in the job
  summary.

## 1.26.36 (2026-10-23)

### Improved

- **Much faster first start.** Unpacking Ubuntu takes 2.5 to 5 seconds instead of about 10 on the
  test emulator. The fast built-in extractor gave up on every first start and the much slower
  system `tar` took over; the archive now also goes straight from the app into the extractor
  instead of being copied first, so the first start needs a few hundred MB less free space.
- **Faster start of the app.** The checks of the Ubuntu system (DNS, time zone, certificates, apt,
  Cortex's tools) no longer run on the main thread at every start, nor several times over; they run
  once in the background, and files are only written when something changed. After an update of
  the app, the installed system is brought up to date in the background too, before the first
  session opens.
- New sessions start a little faster, and fast output (a long build log, `cat` of a big file)
  keeps the screen busy with fewer redraw requests.

### Fixed

- The first start changed the permissions of the files in the phone's shared storage (through
  `~/storage`) while it set up Ubuntu, and took the execute permission from programs outside
  `bin` and `sbin`.
- Turning the phone, or changing the theme or language, deleted the sockets, locks and pid files
  of programs running in `/tmp`.
- Files Cortex manages (`/etc/passwd`, `/etc/resolv.conf`, `/etc/localtime`, the profile scripts,
  `su`, `sudo`...) were rewritten at every start; a program reading one at that moment could find
  it empty. They are now only replaced when they change, and in one step.
- Cortex no longer touches apt's and dpkg's files (the package database, downloads, package
  lists) while `apt` or `dpkg` runs.
- After the terminal was shown again, links and search hits were no longer kept up to date
  during new output.

### For developers

- `FileInstaller` (`app/src/main/java/org/cortex/terminal/runtime/FileInstaller.kt`) writes the
  files the app manages; `FileLocks` takes apt's and dpkg's lock files the way they do.
- The emulator test also restarts the app, starts it after a simulated update, fails on start-up
  errors in the app's log and records start-up times (`timings.txt`).

## 1.26.35 (2026-10-23)

### New

- **`cortex-api`: Android features from the terminal.** Programs can show notifications, read and
  set the clipboard, open links and files in Android apps, share text and files, read the battery
  state, show a toast, speak text and vibrate, and keep the CPU awake (`cortex-api --help` lists
  the commands). It works in normal and in root mode. `notify-send` now shows its notifications on
  Android, and `xdg-open` (with `open`, `termux-open` and the browser names) opens links and files
  in Android apps instead of only printing them. Only Cortex itself and root can use it.

### Good to know

- Android lets an app open other apps only while it is on screen, and from Android 10 on also read
  the clipboard only then: `cortex-api open` and `share` (and `clipboard-get` from Android 10 on)
  report an error while Cortex is in the background (`xdg-open` then prints the link as before).

### Fixed

- The README and the website no longer say that Cortex never uses a chroot (root mode does).

### For developers

- The cortex-api client is a bash script (`app/src/main/assets/scripts/cortex-api.sh`) that talks
  to `org.cortex.terminal.api.ApiServer` over 127.0.0.1 with a token from `/run/cortex-api`; the
  shell tests run it against a stand-in server (`tests/scripts/cortex_api_mock.py`).
- **End-to-end test on an Android emulator** (`tests/e2e/`, `.github/workflows/emulator-test.yml`).
  For pull requests and dry runs, the arm64 APK is installed on an Android 14 x86_64 emulator, whose
  ARM translator runs Ubuntu. The test waits for Ubuntu to be unpacked, types a command into the
  terminal like a user, and checks the system, files, `apt install`, Python and every cortex-api
  command, and that the notifications appear on Android; it keeps screenshots and logcat. A manual
  run with `emulator_test_of_run` tests the APKs of an earlier run without building. Android 11's
  translator crashes every forked glibc program, so the test uses Android 14; on the emulator,
  arm64 programs start through a small shim (`tests/e2e/emu-runner.c`) that keeps `LD_PRELOAD` and
  `LD_LIBRARY_PATH` away from the translator itself.

## 1.26.34 (2026-10-20)

### New

- **Root mode.** On a rooted phone (Magisk, KernelSU or APatch), *Settings > Root mode* runs new
  sessions as real root in a chroot of the same Ubuntu files that normal sessions use, with nothing
  translated or emulated: statically linked Go programs, `mount`, real `chown`, hard links,
  set-user-ID programs such as `sudo` for other users, services that switch users and ports below
  1024 work as on a Linux PC. The switch first checks
  that su gives root and that the chroot can be set up (with an animation), and stays on across
  restarts until it is turned off. Each root session gets its own `/proc`, `/sys`, `/dev` and
  `/sdcard` mounts, which nothing outside the session sees. In root mode `su` is Ubuntu's own su
  and `sudo` runs the command directly. Root sessions are marked ROOT in the session list.
  Turning root mode off closes them and gives the files created as root back to the app, so that
  normal sessions can change them again.

### Good to know

- While root mode is on, normal sessions that are still open cannot change files created as root.
- When root mode is turned off, every file belongs to the app again: owners set in root mode (for
  example a database directory owned by `postgres`) have to be set again in the next root session.
- systemd still cannot run as the init system, and Android commands such as `am` are not inside the
  chroot.

### For developers

- `app/src/main/cpp/root/cortex-chroot.c` is root mode's helper (a static executable run through
  su); `tests/root/test_cortex_chroot.sh` tests it with real mounts in CI.

## 1.26.33 (2026-10-19)

### New

- **Statically linked programs run.** Programs built with `gcc -static` (and other static glibc
  programs) used to be killed at start by Android's seccomp filter, because their own copy of the C
  library makes system calls Android forbids for apps (`set_robust_list` at start-up, `clone3` for
  every thread, `rseq`, the `set*id` family and calls newer than the filter). Before such a program
  starts for the first time, Cortex now patches those calls in its file to the answers it already
  gives dynamically linked programs (success, or "not supported", from which the C library falls
  back). The file keeps its times and mode, and is not touched again. Go programs are left alone:
  they never make these calls, but since they bypass the C library they still do not see Ubuntu's
  files such as `/etc/resolv.conf`.
- **Lines rewrap when the width changes.** Turning the phone or changing the font size used to leave
  long lines broken in the middle (wider screen) or cut off (narrower screen). The scrollback and the
  screen are now rewrapped for the new width, with their colours and links. The cursor keeps its
  place, the top of the screen stays where it was (a cleared screen is not refilled), and full-screen
  programs redraw themselves as before. Showing or hiding the keyboard works as it did.
- **IPv6-only networks.** On networks that give only IPv6 DNS servers (some mobile networks), those
  servers are now used for name resolution. Cortex's fallback resolver also asks for IPv6 addresses
  when a program wants one, uses IPv6 DNS servers, and DNS queries sent to `::1` are redirected like
  those sent to `127.0.0.1`.

### Improved

- **Faster drawing.** The terminal draws a row in runs of characters with the same colour and style
  instead of one character at a time (about 5000 drawing calls per frame on a full phone screen
  before). Other characters than plain ASCII are still drawn one by one, so they stay in their cells.
- **Hard links.** Android does not let apps create hard links, so Cortex copies the file instead and
  makes the copies look linked. All names of one file now report the same inode number and the real
  number of names as their link count (it was always 2), a relative name and an absolute name of a
  file are recognised as the same file, a copy keeps the times of the original, and a process can
  make any number of links (after 128, earlier ones were lost).
- **Name resolution.** When glibc finds no address, Cortex's own lookup now returns both IPv4 and
  IPv6 addresses to programs that accept either, stops at the first server that says a name does not
  exist (it used to send the name on to the other servers and the public resolvers), no longer turns
  a numeric-only lookup (`AI_NUMERICHOST`) into a DNS query, looks service names such as `ssh` up in
  `/etc/services`, and keeps glibc's error ("try again later" or "no such name") when it finds
  nothing either. It also reads compressed names in replies correctly (lookups behind a CNAME could
  fail) and only accepts replies from the server it asked.

### Fixed

- Security: where the kernel or Android's filter has no `openat2()`, opening a file with
  `RESOLVE_BENEATH` or `RESOLVE_NO_SYMLINKS` ignored those limits for symbolic links inside the path.
  Such calls now report "not supported", so programs such as GNU tar check the path themselves.
- `mknod()` of a regular file emptied an existing file instead of failing, and a mode without a file
  type created nothing.
- `getgrouplist()` reported success when the caller's buffer was too small.
- Binding a Unix socket with only the address family (autobind) could bind to a random path.
- Spaces in underlined text were drawn without their underline.
- `res_init()` replaced a resolver configuration that only lists IPv6 servers with IPv4 servers.
- `rename()` over an emulated hard link left the replaced file counted as a link.

### For developers

- `app/src/main/cpp/cortex-hook.c` is split into parts by topic in `app/src/main/cpp/hook/`
  (paths, files, exec, static programs, net, ...). It is still built as one file with the same
  commands; the compiled code was checked to be identical for arm64, armhf and x86-64.
- `BootstrapManager` logs every failure it used to swallow silently (60 places).
- The notes of a GitHub release now come from this file.

## 1.26.32 (2026-10-19)

### New

- **Bracketed paste.** Programs that ask for it (bash, zsh, fish, vim, neovim) are told that text
  was pasted, so a multi-line paste keeps its lines and nothing runs until you press Enter. Control
  characters in the pasted text are removed. Other programs get the paste joined into one line, as
  before.
- **Cursor shapes.** Programs can switch between a block, underline or bar cursor, steady or
  blinking (for example neovim's bar cursor in insert mode).
- **Focus events.** tmux, vim and neovim are told when Cortex goes to the background or another
  session is shown.
- **Synchronized output.** Programs that announce their frames (neovim 0.10 and newer) are only shown
  complete frames, so full-screen redraws no longer flicker.
- Programs can ask which of these modes the terminal supports (DECRQM).

### Fixed

- vim and other programs that send `CSI > 4;2 m` no longer turn the following text underlined.
- fish and neovim, which send `CSI ? u` at start-up, no longer move the cursor to an old position.
- `CSI ? r` no longer resets the scroll region, and sequences with an intermediate byte no longer run
  a different command.

## 1.26.31 (2026-10-17)

Includes the changes of 1.26.30, which was only published as a pre-release.

### New

- **`apt install build-essential` works**, and so does `make`. The C library headers (`libc6-dev`,
  `linux-libc-dev`, `libcrypt-dev`, `libc-dev-bin`, `rpcsvc-proto`) come with the app, so `-dev`
  packages such as `zlib1g-dev` or `python3-dev` install too.

### Improved

- **Faster programs.** The preloaded library adds less to file calls (`stat()` +18% to +3%, `fopen()`
  +12% to +2%, looking up a command that is not in `/usr/bin` +141% to +8%) and a program starts with
  7 instead of 19 system calls. Measurements are in the README.
- **Faster output.** Scrolling moves rows instead of copying them: about three times as much plain
  text per second through the terminal.

### Fixed

- GNU make was killed when it started commands.
- Starting scripts and Android programs through `posix_spawn`, scripts that start themselves in a
  loop, error lines in `ls -l`, and `xz -T<n>` ignoring the compression level.

### Security

- Releases are signed with a new key (the old one was public). Android 13 and newer move to the new
  key through key rotation; older versions keep updating with the original one. The fingerprints are
  in [signing/README.md](signing/README.md).
