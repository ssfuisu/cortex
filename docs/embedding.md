# Cortex's runtime in another app

Every release of Cortex has a file `cortex-runtime-VERSION.zip`. It holds what Cortex starts Ubuntu's programs with, as four files you put into an Android app that has a root file system of its own. There is no PRoot in it, nothing is traced, and your app needs no code of Cortex's.

| File | What it is |
|---|---|
| `libcortex-run.so` | The program your app starts. It makes a rootfs ready and becomes a program of it |
| `libcortex-exec.so` | The ELF runner. Android lets an app execute files only from its library directory, so this one is executed and loads the program |
| `libcortex-hook.so` | The library loaded into every program (`LD_PRELOAD`): it maps `/usr`, `/etc` and the rest into the rootfs and covers for what Android forbids |
| `libcortex-pty.so` | JNI functions that start a program in a terminal (optional) |

How these work is in the [technical README](https://github.com/ssfuisu/cortex/blob/main/docs/TECHNICAL.md#how-it-actually-works).

## What the rootfs has to be

- For the same architecture as the app's process: arm64 for `arm64-v8a`, armhf for `armeabi-v7a`.
- A distribution with glibc 2.36 or newer, laid out like Debian and Ubuntu. Tested with Ubuntu 24.04 and 26.04 and Debian 12. Alpine and other musl systems do not work.
- In a directory of the app's private storage (`getFilesDir()`). `/sdcard` cannot hold one.
- Unpacked with its symbolic links as links. Android does not let apps make hard links, so unpack those as copies or as symbolic links. How your app unpacks it is up to you.

## Adding it to an app

Either copy `jniLibs/` into `src/main/`, or put `cortex-runtime.aar` into `libs/` and add it:

```kotlin
dependencies {
    implementation(files("libs/cortex-runtime.aar"))
}
```

Android has to unpack the files, as they are executed. Without this they stay inside the APK:

```kotlin
android {
    packaging { jniLibs { useLegacyPackaging = true } }
}
```

`minSdk` is 24. There is no limit on `targetSdk`: nothing is executed from the app's data directory.

## Starting a program

```kotlin
val run = File(applicationInfo.nativeLibraryDir, "libcortex-run.so").path
val rootfs = File(filesDir, "rootfs").path

val process = ProcessBuilder(run, "--rootfs", rootfs, "--", "/bin/sh", "-c", "cat /etc/os-release; id")
    .redirectErrorStream(true)
    .start()
val output = process.inputStream.bufferedReader().readText()
val code = process.waitFor()
```

The process becomes the program, so its input, output, signals and exit code are the program's.

```
libcortex-run.so --rootfs DIR [OPTION...] [--] [PROGRAM [ARG...]]

  -r, --rootfs DIR       the root directory of a glibc system for this architecture
  -w, --cwd DIR          start in DIR, a path of the rootfs (default: the user's home)
  -u, --user UID[:GID[,GROUP...]]
                         the user the programs see (default: 0:0, root)
  -e, --env NAME=VALUE   set a variable; may be repeated
      --exec FILE        libcortex-exec.so (default: next to this program)
      --hook FILE        libcortex-hook.so (default: next to this program)
      --prepare          only make the rootfs ready, all of it again, and run nothing
      --version, --help
```

`PROGRAM` is a path of the rootfs or a name looked up in its `PATH`. It can be a script or a static program, too. Without one, the login shell of the user is started. Exit code 125 is a mistake in the options or the rootfs, 126 and 127 are the usual ones of a program that cannot be started or was not found.

The user is what the programs are told, as in `fakeroot`. For the kernel they are always the app's own user.

### In a terminal

`org.cortex.terminal.pty.PtyNative` (in the AAR, its source is in `java/`) starts a program in a new terminal:

```kotlin
val env = arrayOf("TERM=xterm-256color", "COLORTERM=truecolor")
val pty = PtyNative.createPty(run, arrayOf("--rootfs", rootfs), env, null, rows, cols, 0, 0) ?: error("no terminal")
val (master, pid) = pty
val terminal = ParcelFileDescriptor.adoptFd(master) // read from it and write to it
// PtyNative.setPtyWindowSize(master, rows, cols, 0, 0) when the size changes
// PtyNative.waitForProcess(pid) in a thread of its own: the exit code
```

`libcortex-run.so` is an ordinary program, so any other terminal library that can start a program works as well.

## What it does to the rootfs

At every start `libcortex-run.so` checks these, and does what is missing:

- `libcortex-hook.so` is copied to `/usr/lib/libcortex-hook.so` when it is not there or is another version.
- In `ld.so` and `libc.so.6`, the calls `set_robust_list`, `rseq` and `clone3` are patched out. Android's seccomp filter ends a program that makes them. glibc does without.
- Absolute symbolic links to directories of the rootfs (`/etc/alternatives/awk`) are made relative, once: the kernel would look for them in Android's own root directory. `/var/lib/cortex/links-relative` marks that it was done. If your app unpacks more files into the rootfs later, run it with `--prepare` afterwards.

## Environment variables

The variables of your app's process are passed on, except `LD_*`, `CORTEX_*` and those that only mean something to Android's runtime. These are set for the programs, and `--env` comes after them:

| Variable | Value |
|---|---|
| `CORTEX_ROOT` | The rootfs. The hook maps paths into it |
| `CORTEX_EXEC_RUNNER` | `libcortex-exec.so`. The hook starts every further program with it |
| `CORTEX_IDS` | The user from `--user`: `ruid,euid,suid:rgid,egid,sgid[:group,...]` |
| `LD_PRELOAD`, `LD_LIBRARY_PATH` | The hook, and the library directories of the rootfs |
| `GLIBC_TUNABLES` | `glibc.pthread.rseq=0` |
| `PATH`, `HOME`, `SHELL`, `USER`, `LOGNAME`, `TMPDIR` | From the rootfs and its `/etc/passwd` |
| `LOCPATH`, `GCONV_PATH`, `TERMINFO_DIRS` | Where glibc and ncurses find their files in the rootfs |
| `TERM`, `LANG` | `xterm-256color` and `C.UTF-8`, when your app does not set them |

A program may clear its environment: the hook adds what it needs to every program that is started.

## apt

Write these before the first `apt` (its own sandbox cannot work inside Android's):

```bash
cat > /etc/apt/apt.conf.d/99sandbox <<'EOF'
APT::Sandbox::User "root";
APT::Sandbox::Seccomp "false";
EOF
apt-mark hold libc6 libc-bin
echo "nameserver 1.1.1.1" > /etc/resolv.conf
```

glibc has to be held: a new one replaces the patched files while `apt` is running, and the next program it starts would be ended by Android. Your app needs the `INTERNET` permission.

## What it cannot do

- There is no `--bind`. A directory of Android's is reached by its own path (`/sdcard`, `/storage`, `/data/...`), when the app may read it.
- The user is emulated, there are no namespaces, no mounts and no real root: no Docker, no systemd.
- Static 64-bit programs see the rootfs's paths, static 32-bit ones do not.
- The Cortex app does more for its own Ubuntu than this package: it configures `apt`, installs wrappers such as `sudo` and `systemctl` that fit Android, and starts its desktop. None of that is in here.

## Updating and licence

The interface is the options above and the functions of `PtyNative`. Take all four files from one release, the runner and the hook belong together.

The files are built by the [release workflow](https://github.com/ssfuisu/cortex/blob/main/.github/workflows/build-release.yml) from the tagged source: `gh attestation verify cortex-runtime-VERSION.zip --repo ssfuisu/cortex` shows it. Cortex is under the Apache License 2.0; `libcortex-pty.so` contains the Zstandard decoder (BSD licence, `LICENSE.zstd`).
