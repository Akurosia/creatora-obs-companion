> **CI / releases / update notices:** See [RELEASING.md](RELEASING.md). GitHub tags publish versioned Windows x64 ZIPs via a preconfigured OBS 33 Windows runner; the OBS dock checks public GitHub Releases for newer versions (manual install only).

# Creatora OBS Companion — OBS Studio 32 and 33 (Windows x64)

Native source plugin. The server API is specified separately in `docs/CODEX_SERVER_IMPLEMENTATION.md`; it must be implemented before pairing works.

## Twitch dashboard OBS control

Open **Integrationen → OBS-Steuerung** in the Twitch dashboard. Enable source screenshots for the program preview, source movement for dragging unlocked sources, audio mute control for level meters and mute buttons, and output control for stream, recording, and virtual camera buttons. Configure these permissions on the paired device under **Mein Konto → OBS Companion**. Update the dashboard API and Companion together. Preview capture uses OBS's bundled WebSocket plugin in-process through Companion and needs no separate WebSocket connection.

## Status bar statistics

Open **Creatora Companion → Settings → Status bar** to choose which metrics appear at the bottom right of the OBS window. OBS RAM usage and missed render frames are enabled by default. You can also show skipped encoding frames, network-dropped stream frames, and average render time. Selections are saved locally. Frame counts use OBS counters and are independent of resets in the Statistics dock.

## Multistream

Open **Docks → Creatora Multistream** in OBS. Drag the dock by its title bar to make it a separate floating window. Add one destination for each RTMP or RTMPS endpoint and choose whether it starts or stops with the main OBS stream. Each row has an enable checkbox and a Start/Stop button. Disabling a destination prevents future starts. Use Stop to end an output that is already running.

Recognized YouTube and Twitch destinations show a **↗** shortcut next to Start/Stop. It opens the platform's dashboard in your default browser using the account signed in there.

The editor lists all destinations on the left. Use **Add** or **Remove**, or select another destination to edit it in the same window. Edits stay in the window until you choose **Save**, and **Cancel** discards the whole draft. Stop a running destination before editing or removing it.

The editor offers separate destination, encoder, and output settings. Share OBS streaming or recording encoders, share a custom profile with another destination, or select an installed encoder and configure its settings. Custom profiles can select a scene, resolution, frame-rate divisor, audio mixer, and VOD track. If a shared OBS encoder is unavailable, start its corresponding OBS output first.

Each live destination displays its measured outgoing bitrate. For custom video profiles, use **Scene…** to switch scenes or follow OBS Program without restarting the output. Destinations sharing the same custom video encoder switch together. Destinations using the OBS streaming or recording encoder follow that encoder's feed. Live scene selections apply until the output stops.

Right-click empty space in the dock to add a destination or import and export all destinations. Right-click a destination to edit, remove, or export it by itself. These actions are also available under **Menu**. The bottom button starts all enabled destinations or stops all active outputs.

Imports append RTMP and RTMPS destinations, preserve shared encoder profiles, and require confirmation. Portable files contain stream keys and passwords in plain text. The Companion's saved settings remain encrypted for your Windows user.

## Why the original CMake command failed

`C:/path/to/obs-and-qt-sdk` was an example placeholder. `find_package(libobs)` requires OBS **development** headers, import libraries, and a `libobsConfig.cmake` package file. Installing OBS Studio alone is insufficient. OBS 33 additionally requires compatible `obs-frontend-api` and Qt 6 modules including **Qt6 WebSockets**. Do not copy random `libobs.dll` or Qt DLLs into your project.

## Obtaining the OBS 33 development SDK

**Recommended:** use [OBS's official plugin template](https://github.com/obsproject/obs-plugintemplate) and its Windows dependency/bootstrap process, or build the [OBS Studio 33 source](https://github.com/obsproject/obs-studio/releases) following the [official Windows build instructions](https://github.com/obsproject/obs-studio/wiki/Build-Instructions-for-Windows). Pin the OBS **33.x** release you intend to support; the plugin template's current default version may NOT be OBS 33. Supply the resulting *installed CMake development packages* as an SDK directory.

The SDK directory must actually contain both of these files (under any nested folder):

- `libobsConfig.cmake` (or `libobs-config.cmake`)
- `obs-frontend-apiConfig.cmake` (or `obs-frontend-api-config.cmake`)

It must also contain the corresponding header and binary/import libraries. Use matching Qt 6 development packages (Core, Widgets, Network and WebSockets). **Qt6WebSockets is not guaranteed to be included in the OBS plugin template's downloaded Qt package**; if missing, obtain a compatible Qt6 WebSockets development package. Do not mix incompatible Qt runtimes in the OBS installation.

## Build command (PowerShell)

Once the OBS 33 SDK has been built and installed at an actual path, run:

```powershell
.\scripts\build-windows.ps1 -ObsSdkRoot 'C:\actual\obs33-sdk' -QtRoot 'C:\actual\compatible-qt6'
```

You can omit `-QtRoot` if Qt is already found by CMake via your environment. If your installed Visual Studio uses another generator, pass `-Generator 'Visual Studio 17 2022'` (or another installed generator). A clean build is generated under `build-obs33`.

Alternatively configure directly:

```powershell
cmake -S . -B build-obs33 -A x64 -DOBS_SDK_ROOT='C:/actual/obs33-sdk' -DCMAKE_PREFIX_PATH='C:/actual/compatible-qt6'
cmake --build build-obs33 --config Release
```

The project will report missing development packages explicitly, and checks OBS major version when the SDK exports it. Successful CMake configuration is **not** proof of ABI compatibility: validate loading and functionality in a matching OBS Studio 33 build.

## Installation and operation

Once built, install `creatora-obs-companion.dll` in OBS's Windows x64 plugin directory using an OBS-compatible plugin layout. Launch OBS Studio 33, open **Docks → Creatora Companion**, and use **Settings → Connection** to set the HTTPS server. Pair through the Creatora account dashboard, then click **Connect**. The settings window also has separate **Allowed files** and **Stream automation** tabs.

By default the plugin connects **manually**. Enabling *Connect automatically when OBS starts* requires accepting a security warning. It uses outbound HTTPS/WSS only, Windows DPAPI for local credentials, short-lived tokens and a strict action allowlist. Disconnect immediately disables remote control; revoke the device in Creatora to invalidate server-side credentials.

Configure scene switching in **Settings → Stream automation** or in the Twitch dashboard under **Integrationen → NOALBS**. Add or remove levels and assign a scene to each bitrate threshold. During a stream, the companion switches to the highest threshold the selected source reaches for the configured number of readings. Below the lowest threshold, the companion keeps the current scene. Add a 0 kbps level if you want an offline scene.

Choose OBS output to monitor the outgoing stream, or choose Creatora MediaMTX, external MediaMTX, BELABOX Cloud, or a JSON endpoint to monitor an ingest source. The Creatora relay list comes from the paired account. Use the complete path statistics URL for external MediaMTX, the personal statistics URL for BELABOX Cloud, or a JSON endpoint with a numeric `bitrate` field in kbps. Approve an external URL in OBS before the companion polls it.

Save changes in either editor. The companion saves local drafts and syncs them with Creatora. If sync fails, the **Stream automation** tab shows a warning and a **Resync** button. If both copies changed, **Resync** lets you choose which settings to keep. OBS continues using the last applied settings until the new settings sync.

When OBS starts streaming, a paired Companion can ask Creatora to verify whether Twitch is live. The activity log identifies starts detected through Companion, Twitch EventSub, or periodic Twitch status checks.

The same dashboard has separate opt-ins to stop streaming after a confirmed outgoing Twitch raid and to close OBS normally after its streaming output stops. Grant **Stream beenden und OBS schließen** to the selected device to use either option. OBS stays open while recording, the replay buffer, or the virtual camera is active.

### Application launcher

Open **Settings → Applications** to add Windows executables to named loadouts. Select the programs to launch with OBS, start minimized, or close when OBS exits. You can manually start, restart, or close an application from the same tab. Use `--autostarter "Loadout name"` when starting OBS to select the startup loadout. If startup confirmation is enabled, this selection still asks for confirmation.

**Integrationen → OBS-Anwendungen** shows the active loadout on connected companions. Allow **Anwendungen anzeigen und steuern** on the paired device, enable **Remote control** for individual applications, and grant moderators the team permission **OBS-Anwendungen steuern**. Creatora receives the app’s display name, status, and an identifier. Executable paths stay local. Restart waits for the application to close normally before starting it again. The close-on-exit option applies to programs launched by this companion.

## Status

This is **source code, not a verified OBS 33 binary**. It was not compiled against OBS 33 here because the Windows OBS/Qt development toolchain is unavailable in this environment. Runtime compatibility, secure pairing, and command execution require integration testing with your actual Creatora server and OBS 33.


## Local builds for OBS 32 and OBS 33

Build against a separately prepared OBS source/development tree for the target release.
Each target uses a separate CMake build directory and ZIP name.

```powershell
.\scripts\build-obs32.ps1 -ObsRoot 'C:\OBS-Development\obs-studio-32' -Clean
.\scripts\build-obs33.ps1 -ObsRoot 'C:\OBS-Development\obs-studio-33' -Clean
```

The scripts use `Akurosia/creatora-obs-companion` as the release repository and
derive the plugin version from the most recent reachable `vMAJOR.MINOR.PATCH`
Git tag. Run `git fetch --tags` after cloning if needed, or pass
`-Version '1.2.3'` and `-GitHubRepository 'owner/repo'` explicitly.
If no tag is available, the version falls back to `0.0.0` with a warning.

To build using the existing OBS 33 script for OBS 32 directly, pass
`-ObsMajor 32`. The OBS development tree must match the selected major.
CI publishes separate OBS 32 and OBS 33 Windows archives.

## OBS 32.1.x compatibility

The Windows CI builds **separate OBS 32.1.2 (Qt 6.8.3)** and
**OBS 32.2.2 (Qt 6.11.1)** binaries, each compiled against the matching
OBS source and Qt runtime. Use the ZIP matching your installed OBS version;
these builds are not interchangeable. OBS logs now print compiled/runtime Qt versions and an
explicit reason when the plugin's dock initialization fails.

If OBS prints only `Module '../../obs-plugins/64bit/creatora-obs-companion.dll' not loaded`,
check dependencies using `dumpbin /dependents creatora-obs-companion.dll`
from a Visual Studio developer command prompt. Windows may be unable to find
Qt6WebSockets or a required Qt entry point, and an OBS module-load failure alone
does not identify the exact error.

## Windows ZIP layouts

The local build scripts, standalone OBS 33 packager, and CI release packager
produce the same three-DLL layouts. ZIPs have no extra root folder, install
file, or nested bin directory. The TLS plugin is under each plugin's `tls/`
subdirectory, not next to Qt6Network.dll.

OBS 33:
```text
plugins/
└── creatora-obs-companion/
    ├── creatora-obs-companion.dll
    ├── Qt6WebSockets.dll
    └── tls/
        └── qschannelbackend.dll
```

OBS 32:
```text
obs-plugins/
└── 64bit/
    ├── creatora-obs-companion.dll
    ├── Qt6WebSockets.dll
    └── tls/
        └── qschannelbackend.dll
```

### OBS-specific release archives

GitHub Actions now produces three distinct Windows archives for each version tag:

- `creatora-obs-companion-vVERSION-obs32.1.2-win64.zip` (OBS 32.1.2, Qt 6.8.3)
- `creatora-obs-companion-vVERSION-obs32.2.2-win64.zip` (OBS 32.2.2, Qt 6.11.1)
- `creatora-obs-companion-vVERSION-obs33.0.1-win64.zip` (OBS 33.0.1)

The archive's **internal folder layout** remains `obs-plugins/64bit` for both
OBS 32 versions and `plugins/creatora-obs-companion` for OBS 33. Each contains
the companion DLL, Qt WebSockets DLL, and Windows Schannel TLS backend DLL.
The build verifies Qt WebSockets and Schannel major/minor versions against
Qt6Core.dll from the matching official OBS runtime; release filenames include
the exact OBS version to avoid accidental ABI mismatches.

## OBS-managed companion settings and portable installations

Creatora stores its local configuration through OBS's module configuration path
(`obs_module_config_path("settings.ini")`), rather than writing to the global
Windows registry using Qt's organization/application settings.

- Normal OBS: inside OBS's per-user `obs-studio/plugin_config/creatora-obs-companion/` folder.
- Portable OBS: inside that portable OBS installation's own `config/obs-studio/plugin_config/creatora-obs-companion/` folder.
- Configuration includes server URL, auto-connect preference, allowed-file list,
  and Windows DPAPI-encrypted credentials. Independent portable OBS installations
  no longer share a global configuration.

**Upgrading from older Creatora builds:** If the OBS-specific `settings.ini`
is missing or empty on startup, the companion imports the existing legacy
global `Creatora/CreatoraObsCompanion` settings **once** into that OBS
installation. This includes server URL, auto-connect preference, allowed files,
and the encrypted pairing credentials. If local settings already exist, they
are never overwritten by the global settings. Existing global settings are left
untouched, and the migration logs success without logging any secrets.

**Portable-installation note:** Each new portable OBS installation with no
local configuration will import the same legacy global settings if they exist.
This includes the previous device pairing, so unpair/re-pair if you want unique
device credentials per portable OBS instance. Windows DPAPI encryption is still
bound to the Windows user: after moving a portable folder to another Windows
account or machine, existing credentials may not decrypt and re-pairing will
be necessary.

## OBS major-version compatibility

OBS 32.1.2 uses Qt 6.8.3, whereas OBS 32.2.2 uses Qt 6.11.1. Qt aims for
binary forward compatibility from older to newer Qt 6 runtimes; this does not
guarantee OBS module ABI compatibility or that a bundled Qt6WebSockets DLL
will load in a newer OBS runtime. The known v0.1.8 binary failed to load
under OBS 32.2.2, so the CI retains **separate OBS 32.1.2 and 32.2.2
artifacts** until a single OBS 32 DLL pair is tested successfully on both.
OBS 33 uses its own artifact. Do not rename an unverified OBS 32.1 binary
as a universal OBS 32 release.

## HTTPS/TLS support on Windows

Qt 6 loads its TLS implementation as a plugin. Windows packages now include
`tls/qschannelbackend.dll` from the exact matching Qt installation; it uses
the native Windows Schannel TLS implementation, not a separately supplied
OpenSSL library. Qt searches the plugin installation path because
`plugin.cpp` adds the Creatora binary directory via
`QApplication::addLibraryPath()` before initializing the companion.

This fixes the packaging omission behind `TLS backend unavailable` in clean
portable OBS 32.2.2 installations. Do not copy a TLS plugin from a different
Qt minor version or place it directly in `bin/64bit`; keep it in the packaged
`tls/` directory. A successful build must still be tested in portable OBS.
