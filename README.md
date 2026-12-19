# Maze Connect

The **desktop client** for Maze Connect — your phone and your
[Maze Linux](https://github.com/berk-kucuk/MazeLinux) computer, linked over
the LAN with verified, pinned mutual TLS.

The Android counterpart lives at
[Maze-Connect-Mobile](https://github.com/berk-kucuk/Maze-Connect-Mobile).

## The interface

The window is built around your devices. Everything the app does is done to
a particular phone or computer, so that is what you pick first.

- **Sidebar** — every paired device (Maze Connect phones, your other
  computers, and KDE Connect devices while that is on), each with its battery
  or link state, a dot for whether it is reachable, and a count of files on
  the move. *Pair a device* sits under the list; *Activity* and *Settings*
  at the bottom. `Ctrl+1`…`Ctrl+9` open the devices in order, `Ctrl+N`
  pairing, `Ctrl+,` Settings.
- **A device's page** — its name, model and battery ring at the top, then
  large actions: send files, send a folder, send text, send the clipboard,
  ring, lock (phones), its shared folder and media (computers). Drop files or
  folders anywhere on the page to send them there, as one batch. Below that,
  its sections:
  - **Overview** — a phone's battery, network, sound mode, storage and
    memory; another computer's CPU, memory, disk and facts.
  - **Files** — choose or drop files, the transfers with that device (open,
    show in folder, cancel), and another computer's shared folder to browse
    and download from.
  - **Media** and **Commands** — for another computer: what is playing
    there with its controls, and the commands it offers this one.
  - **Permissions** — what that device may do here: mouse and keyboard,
    unlocking with its fingerprint, locking this computer when it leaves,
    accepting its files without asking; for KDE Connect devices, its plugins
    and whether to offer this computer's commands. Forgetting the device is
    at the bottom, with its fingerprint.
- **Pair a device** — devices announcing themselves on the network, Maze
  Connect's and KDE Connect's, and this computer's address for networks that
  block discovery.
- **Settings** — General (this computer's identity, start with the session,
  clipboard sync, the shared folder, language), Commands (the allow-list
  this computer offers), sudo and administrator prompts, and KDE Connect.
- **Languages** — the twenty the Maze website ships, picked from a
  drop-down in Settings › General (or the system's own); a new choice
  applies at the next start.

This computer's own hardware killswitches are not switched here: that is
maze-tools' job. A phone can still flip them through Maze Connect, and you
get a desktop notification when it does.

## What it does

**On the computer, about the phone**

- **Each phone's reading** — battery (level, charging and how, temperature,
  health), storage, memory, network type and Wi-Fi signal, ringer mode, Do Not
  Disturb, power saver, model, Android version and uptime. Refreshed every few
  seconds while you look, once a minute otherwise; a phone out of reach keeps
  its last reading, labelled with its age.
- **Find my phone** — rings it at full volume even on silent, from the
  phone's page or the tray menu; the button follows the phone,
  so it turns back when someone taps *Found it*.
- **Low battery / fully charged** desktop notifications, once per cycle.
- **Text and links from the phone** land on the clipboard with a
  notification; a link opens only if you click it.
- **Send files, folders, text and your clipboard** to a particular phone or
  computer — from its page, or by dropping them on it.
- The tray tooltip lists linked phones and their battery.
- **Lock a phone** from its page, if its owner allowed that on the phone.
- **History** of what paired phones did here — pairings, permissions,
  commands, killswitches, remote control, unlocks, files — kept across
  restarts in an owner-only file (names and outcomes, never content).

**Unlock and approve with the phone's fingerprint**

- **Unlock this computer** from the phone, with a fingerprint each time. The
  phone's approval key never leaves its secure hardware; it is allowed on
  that phone's Permissions after comparing its code, and switched off by itself if
  that key ever changes.
- **sudo and polkit** can ask the phone first (`pam_mazeconnect`): the
  terminal shows a two-digit code, you type it on the phone and touch the
  sensor; no phone, no answer or SSH means the password as before. Set up by
  root, nothing is enabled on install:

  ```
  sudo maze-connect-approvers enroll
  sudo maze-connect-approvers pam enable sudo     # and/or polkit
  ```

**On the phone, about the computer**

- Its dashboard (CPU, memory, disk, temperatures, security services,
  hardening score), a live status-bar reading and home-screen widgets.
- Media control of every MPRIS player and the system volume, with
  lock-screen controls.
- Commands from an allow-list defined here — never a shell.
- Hardware killswitches (camera, microphone, Wi-Fi, Bluetooth, USB) through
  maze-tools' maze-switchd.
- Chat with Maze AI through this computer's Ollama.
- Files both ways, from any app's Share menu.

**KDE Connect compatibility** (Settings, off until switched on)

- For phones without the Maze Connect app — an iPhone, or anyone who would
  rather not sideload an APK: the switch runs the system's own `kdeconnectd`
  (optional dependency `kdeconnect`), and its devices appear in the sidebar
  with the others (pairing under *Pair a device*), with ping, ring, files and
  clipboard. Off writes per-user overrides
  so neither the session nor D-Bus activation starts it again.
- KDE Connect phones also get a page (battery, mobile network, ring,
  files, text, clipboard; files, not folders),
  and share into the same inbox unless a folder was chosen in KDE Connect.
  Each one has switches, under Permissions, for media control, mouse and keyboard, presenter,
  locking this computer, run command, notifications, clipboard, browsing the
  phone, volume and files.
- Commands can be offered in the KDE Connect app's Run command list, per
  phone, off by default. Only entries that need no confirmation go there,
  every argument is shell-quoted, and the user's own KDE commands are kept.
  The KDE Connect app is sent the command lines and runs them on a tap.
- Approval (unlock, sudo, polkit), Guard, killswitches, Maze AI, the phone's
  storage reading and shared-folder previews need the Maze Connect app.
- KDE Connect keeps its own pairing and permissions; Maze Connect's checks
  do not apply to it. Its firewall ports (1714–1764) are opened by the
  package at install, next to Maze Connect's own; the app never asks
  firewalld anything, since even reading it takes an administrator password.

Every feature is a **capability**, granted by pairing and revocable per
device; the phone's owner has their own switches for what the computer may
read from or do to the phone. See [`docs/PROTOCOL.md`](docs/PROTOCOL.md),
[`docs/THREAT_MODEL.md`](docs/THREAT_MODEL.md) and
[`docs/HANDOFF.md`](docs/HANDOFF.md) for the design and where the work stands.

## Status

The transport is done and verified against the real Android client: LAN
discovery, SAS-verified pairing with a committed nonce exchange, mutual TLS
1.3 with public-key pinning, automatic reconnect, heartbeats, and file
transfer with path confinement.

20 test suites run in `ctest` (and in the package's `check()`), including
end-to-end TLS tests that an unpaired peer is refused in both directions,
golden vectors shared with the mobile client, and `tst_phonelink` — a phone
that is paired but misbehaves: answers nobody asked for, clipboard floods,
text crafted to disguise a link, ring results with no ring.

Maze Connect does not probe this machine itself for the phone's benefit:
maze-tools' `maze_status.py` does, through a small helper
(`/usr/lib/mazeconnect/maze-connect-status`). Without maze-tools the phone's
dashboard says so and nothing else changes.

## Layout

| Path | Contents |
| --- | --- |
| `core/` | `mazeconnect-core` — protocol, crypto, pairing, transport, storage. No UI dependency, unit-testable. |
| `daemon/` | `mazeconnectd` — headless variant for `systemd --user` (`daemon/systemd/mazeconnectd.service`). Hosts the same `DeviceManager` as the GUI. Run one or the other, not both: they contend for the same port. |
| `app/` | `maze-connect` — the GUI. Hosts `DeviceManager` in-process. Frameless window with its own title bar, following the same glass/sidebar shell as `maze-control-center`. |
| `packaging/` | Arch `PKGBUILD`, the `maze-connect-status` helper, and `icons/` (the app icon and the ground-free mark used inside the app). |

## Design

The UI follows the Maze desktop suite, not the Maze website. The tokens come
from maze-tools' shared `maze_ui.py` — true-black glass panel with a 22px
radius, a 236px sidebar of devices, soft-white pills, IBM Plex Sans and
Mono, one 24-unit line-icon set, and colour reserved for status
(`#56C271` / `#E06666`). The window is frameless, as
`maze-control-center` and `maze-welcome` are, so the rounded panel is the
window edge rather than sitting inside a squared-off Plasma decoration.

The one deliberate exception is the pairing code, which is set as a
large mono readout: it is the only thing in the app whose correctness
depends on a person comparing it against another screen.

## Installation

### From the Maze repository

**On Maze Linux** the repository is already configured:

```bash
sudo pacman -S maze-connect
```

**On Arch Linux and Arch-based distributions**, add the repository once:

1. Import and trust the Maze signing key:

   ```bash
   curl -O https://mazerepo.berkkucukk.com.tr/packages/mazelinux.gpg
   gpg --show-keys --with-fingerprint mazelinux.gpg
   sudo pacman-key --add mazelinux.gpg
   sudo pacman-key --lsign-key 7C4D515A6B930CB04794CEF6147C8159B3E2EE5F
   ```

   The fingerprint `gpg` prints must be `7C4D 515A 6B93 0CB0 4794  CEF6 147C 8159 B3E2 EE5F`.

2. Add the repository to the end of `/etc/pacman.conf`:

   ```ini
   [mazelinux]
   SigLevel = Required DatabaseOptional
   Server = https://mazerepo.berkkucukk.com.tr/packages
   ```

3. Sync and install:

   ```bash
   sudo pacman -Syu maze-connect
   ```

Optionally install `mazelinux-keyring` as well; it keeps the signing key up to date through pacman.

Remove with `sudo pacman -Rns maze-connect`.

### Build from source

```bash
sudo pacman -S --needed base-devel git
git clone https://github.com/berk-kucuk/Maze-Connect.git
cd Maze-Connect
sudo pacman -S --needed $(bash -c 'source packaging/PKGBUILD; echo "${depends[@]}" "${makedepends[@]}"')
./build.sh --install
```

Without `--install` the package is only built, into `dist/`.

## Packaging

`./build.sh` produces an Arch package in `dist/`:

```sh
./build.sh                              # -> dist/maze-connect-<ver>-<rel>-x86_64.pkg.tar.zst
./build.sh --install                    # build, then pacman -U it
./build.sh --repo ../MazeLinux/localrepo   # build, then add to the ISO's local repo
```

For the Maze repository, `maze-publish build` runs `./build-pkg.sh`, which
builds the x86_64 package through `build.sh` into `dist-pkg/`; maze-publish
then signs it and hands it on to `maze-publish add`.

The version lives in both `CMakeLists.txt` and `packaging/PKGBUILD`;
`build.sh` refuses to build when they disagree.

The package runs the test suite in `check()`, so a regression in pairing,
pinning or path confinement stops the build instead of shipping. `dist/` is
gitignored — publish the artifact through the Maze repository rather than committing it.

## Building

Requires Qt 6.5+ (Core, Gui, Network, DBus, Widgets, Qml, Quick, QuickControls2, Test, and
LinguistTools from `qt6-tools` for the translations), OpenSSL, KF6 WindowSystem and
CMake 3.25+.

The interface strings live in `app/i18n/*.ts`; after changing any, run
`cmake --build build --target update_translations` and translate the new
entries in every language.

```sh
cmake -B build -S .
cmake --build build
ctest --test-dir build
```

Run the UI directly during development:

```sh
./build/app/maze-connect
```

## License

Copyright © 2026 Berk Küçük

Released under the GNU General Public License v3.0 — see [LICENSE](LICENSE).
