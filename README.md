<p align="center">
  <img src="docs/icon.png" width="96" alt="Cortex Terminal icon" />
</p>

<h1 align="center">Cortex Terminal</h1>

<p align="center">
  <b>Real Ubuntu on your Android phone. No root needed.</b>
</p>

<p align="center">
  <a href="https://github.com/ssfuisu/cortex/releases/latest"><img src="https://img.shields.io/github/v/release/ssfuisu/cortex?style=for-the-badge&color=89b4fa&labelColor=1e1e2e" alt="Latest release" /></a>
  <a href="https://github.com/ssfuisu/cortex/releases"><img src="https://img.shields.io/github/downloads/ssfuisu/cortex/total?style=for-the-badge&color=a6e3a1&labelColor=1e1e2e" alt="Downloads" /></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-f9e2af?style=for-the-badge&labelColor=1e1e2e" alt="Apache 2.0" /></a>
</p>

<p align="center">
  <img src="docs/screenshots/cortex-neofetch.jpg" width="24%" alt="neofetch showing Ubuntu in Cortex" />
  <img src="docs/screenshots/cortex-keyboard.jpg" width="24%" alt="The terminal with tabs and extra keys" />
  <img src="docs/screenshots/cortex-api.jpg" width="24%" alt="cortex-api on the phone" />
  <img src="docs/screenshots/cortex-themes.jpg" width="24%" alt="Color themes" />
</p>

---

## What is Cortex?

Cortex is a terminal app for Android. It puts **Ubuntu 26.04** on your phone, so you can use the
same commands and programs as on a Linux computer.

- You install programs with `apt`, just like on Ubuntu.
- Programs run at the full speed of your phone.
- You do **not** need root. You do **not** need a computer.

## How is it different from other Linux apps?

Most apps that put Linux on a phone use a tool called **PRoot**. PRoot stands between every
program and Android and checks each thing the program does. That works, but it makes programs
slow.

**Cortex does not use PRoot.** It also does not use a virtual machine or an emulator. Ubuntu's
programs run directly on your phone's processor, like Android's own apps. A small library inside
Cortex only fixes the few things that are different on Android, such as where files are kept.
That is why programs start fast and run at almost the full speed of your phone.

So Cortex is not a plain Ubuntu terminal: it is real Ubuntu 26.04, made to run on Android
**without root, without PRoot and without a virtual machine**.

## Install

1. Download **`Cortex-arm64-v8a-signed.apk`** from the
   [latest release](https://github.com/ssfuisu/cortex/releases/latest).
   (Very old 32-bit phones: take `Cortex-armeabi-v7a-signed.apk` instead.)
2. Open the file on your phone and allow the install.
3. Open Cortex. The first start takes a minute while Ubuntu is set up.

You need **Android 7.0 or newer**.

## First steps

Type a command and press Enter. Some to try:

```bash
sudo apt update                 # get the list of programs
sudo apt install python3 git    # install programs
python3                         # start Python
cd /sdcard/Download             # your phone's Download folder
```

Want a desktop with windows and a web browser? Open the menu and tap **Desktop**.

## What can I do with it?

- Write code: Python, Node.js, C, C++, Rust, Go, Java
- Use `git` and work on your projects
- Run small servers and bots (nginx, Redis, a Telegram bot)
- Connect from your computer with SSH (`cortex-sshd`)
- Use your phone from scripts: notifications, clipboard, battery, vibration (`cortex-api`)
- [Play MIDI files through your phone speakers](docs/midi.md) with `cortex-midi`

## Good to know

- **Is it safe?** Yes. Cortex is a normal app. It cannot change Android or other apps.
  Uninstalling it removes everything it installed.
- **Your phone's files** are in `/sdcard`, after you allow storage access.
  Be careful: commands can delete files there.
- **What does not work:** Docker, `systemd`, and anything that needs real root access to the
  phone's system.
- **`pip install` refuses?** That is Ubuntu's rule. Use `sudo apt install python3-NAME`
  or `python3 -m venv`.

## Help

- Found a problem? Go to **Settings > Send a bug report** in the app, then open an
  [issue](https://github.com/ssfuisu/cortex/issues) and attach the file.
- Questions: [Telegram](https://t.me/ratzgn)
- How it works inside, in detail: [technical README](docs/TECHNICAL.md)
- Cortex's runtime in your own app, with your own root file system: [docs/embedding.md](docs/embedding.md)
- What changed in each version: [CHANGELOG](CHANGELOG.md)

---

<p align="center">
  Apache License 2.0
</p>
