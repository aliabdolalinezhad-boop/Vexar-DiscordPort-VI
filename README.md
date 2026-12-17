# Vexar DiscordPort VI

![Vexar DiscordPort VI banner](assets/banner.png)

Discord Rich Presence companion for Grand Theft Auto VI ports on Windows. When you start the game through **MiniXS**, **VODKA**, **LarpCity**, or **VIctory Bogdy**, your Discord profile shows **Grand Theft Auto VI** with the session timer.

The activity uses the official Grand Theft Auto VI application on Discord, so clicking the game card opens the real GTA VI page. If that application rejects the activity, the companion falls back automatically to the cover application with the GTA VI cover artwork.

> **A fork of [LeonidaCord](https://github.com/itzdaimy/LeonidaCord) by Daimy.** Vexar DiscordPort VI started from LeonidaCord and improves it with support for four game ports at the same time and automatic fallback from the official GTA VI app to the cover app. The Discord IPC code, session handling, and cover application come from LeonidaCord and are used under its MIT License.

## Features

- Supports four ports at the same time: MiniXS (`MiniXS.exe`), VODKA (`vodka.exe`), LarpCity (`larp.exe`), and VIctory Bogdy (`victory-amd.exe`).
- Finds the game process by name, so the port can be installed in any folder and on any drive.
- Starts the timer when the game process starts and clears the card when it closes.
- Keeps the original session timer if Discord reconnects or restarts during a session.
- Uses the official GTA VI app on Discord first, and falls back to the cover app with artwork when the official app returns an error.
- Shows a small "Installed successfully" window when you start it by double-click. The window has an **Update from GitHub** button: it first checks the latest release version, and only downloads and installs the new version when one exists.
- Reads its settings from a plain INI file.

## Requirements

- Windows 10 or 11 x64.
- The Discord desktop app with activity sharing enabled.
- A working GTA VI port that runs as MiniXS, VODKA, LarpCity, or VIctory Bogdy. This project does not include any game files.

## Use

1. Download a release, or [build from source](#build-from-source).

   From the ViceMods download page: unzip the package and run `install.bat`. It downloads `VexarDiscordPortVI.exe` v1.2.0 from GitHub, installs it to `%LOCALAPPDATA%\VexarDiscordPortVI`, and starts it. The popup window then lets you update to newer versions.
2. Or put `VexarDiscordPortVI.exe` in one folder, for example `%LOCALAPPDATA%\VexarDiscordPortVI`. The `VexarDiscordPortVI.ini` file is optional; without it, the defaults are used.
3. Double-click `VexarDiscordPortVI.exe`. A small **Installed successfully** window appears and the companion starts in the background. You can close the window; the companion keeps running.

   The window has an **Update from GitHub** button. It checks the latest release version on GitHub. If a newer version exists, it downloads the new `VexarDiscordPortVI.exe`, replaces the old file, and restarts the companion. If the installed version is already the latest one, it only shows a message.

4. To start the companion with Windows without the popup window, press `Win+R`, run `shell:startup`, and create a shortcut to `VexarDiscordPortVI.exe` with the argument `--watch`:

   ```text
   VexarDiscordPortVI.exe --watch
   ```

   With no extra arguments, `--watch` follows `MiniXS.exe`, `vodka.exe`, `larp.exe`, and `victory-amd.exe`. To follow other process names or a fixed path, pass them after `--watch`:

   ```text
   VexarDiscordPortVI.exe --watch MiniXS.exe vodka.exe larp.exe victory-amd.exe
   ```

5. Open Discord, start the game from your port's launcher, and check your Discord profile.

The companion writes `VexarDiscordPortVI.log` beside the executable. A working session logs:

```text
Watching for MiniXS.exe, vodka.exe, larp.exe, victory-amd.exe. Discord: official GTA VI app.
Attached to runner PID 1234 (vodka.exe). Session start: 1760000000.
Discord acknowledged Rich Presence. App: official GTA VI app.
```

If the official app returns an error, the next line shows the fallback:

```text
Official GTA VI app error: <reason>. Falling back to cover app with cover artwork.
```

## Settings

Edit `VexarDiscordPortVI.ini` beside the executable and restart the companion.

```ini
; Vexar DiscordPort VI
; Discord Rich Presence for MiniXS, VODKA, LarpCity and VIctory Bogdy
;
; app = official -> uses Rockstar's real Grand Theft Auto VI app on Discord.
;                   Clicking the game opens the real GTA VI page.
; app = cover    -> uses the shared cover app from LeonidaCord and its artwork below.
app = official
; app = cover

; Artwork for the cover app only. The official app uses its own game icon.
image = cover
; image = cover2
```

| Setting | Values | Default | Meaning |
| --- | --- | --- | --- |
| `app` | `official`, `cover` | `official` | Which Discord application sends the card. |
| `image` | `cover`, `cover2` | `cover` | Artwork key for the cover app. |
| `text` | `off`, `on` | `off` | Optional gameplay text when the VISE add-on is built and installed. |

Lines or trailing text starting with `;` or `#` are comments. An unknown `image` value falls back to `cover`.

## How it works

1. The companion scans running processes every 500 ms and finds the newest process whose name matches the watch list.
2. The process start time becomes the activity start time.
3. It connects to the Discord desktop client over the local IPC pipe and publishes the activity with the official GTA VI application ID (`1445160676522856458`).
4. If the official app returns a non-transient error, it reconnects with the cover application ID (`1580938487501168728`) and the `cover` artwork key. Transient errors, such as Discord not running yet or a client still logging in, are retried instead.
5. When the game process exits, the companion clears the activity.

The pre-existing LarpCity `user.ps1` launch mode is still available as `VexarDiscordPortVI.exe <launcher-pid> <launcher-created-filetime> <larp.exe-path>`.

## Build from source

Requirements: Windows x64, CMake 3.21 or newer, and a C++20 compiler (Visual Studio with **Desktop development with C++**, or MinGW-w64 with Ninja).

With Visual Studio:

```powershell
.\build.bat
```

Or configure CMake directly:

```powershell
cmake -S . -B bin\build -A x64
cmake --build bin\build --config Release
```

With MinGW-w64 and Ninja:

```sh
cmake -S . -B bin/build-mingw -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"
cmake --build bin/build-mingw
```

Outputs:

| File | Purpose |
| --- | --- |
| `VexarDiscordPortVI.exe` | Background companion that watches game processes and publishes Discord activity |
| `VexarDiscordPortVIPresence.exe` | Console tool to test Discord IPC without the game |

Test the Discord connection without the game:

```powershell
.\VexarDiscordPortVIPresence.exe 1445160676522856458 "" 30
```

The arguments are the Discord application ID, artwork key (empty for none), and duration in seconds. The cover app can be tested with `.\VexarDiscordPortVIPresence.exe 1580938487501168728 cover 30`.

To build the optional gameplay-text add-on, pass the [VISE](https://github.com/letilav0/VISE) SDK folder containing `include\vise_game.hpp`:

```powershell
.\build.bat C:\path\to\VISE\sdk
```

## Credits and license

Vexar DiscordPort VI is a fork of **LeonidaCord** by Daimy. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for details.

MIT License, Copyright (c) 2026 Daimy. The full license text is in [LICENSE](LICENSE).

This is an independent project. It is not affiliated with Rockstar Games, Discord, LeonidaCord, MiniXS, VODKA, LarpCity, or VIctory Bogdy. Bring your own copy of the game.

PortWatch verification: `portwatch-verify-ddtcui1fa70r`
