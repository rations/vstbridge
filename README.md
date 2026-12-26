# vstbridge

vstbridge is a fork of [yabridge](https://github.com/robbert-vdh/yabridge) by Robbert van der Helm — a Wine-based bridge that allows Linux DAWs to load Windows VST®2, VST3, and CLAP plugins as if they were native plugins.

Yabridge is an excellent project and this fork would not exist without it. All credit for the core bridging architecture, the IPC design, the chainloader system, and the VST3/CLAP compatibility work belongs to Robbert and the yabridge contributors. If you are on a distro with yabridge packages (Arch, Manjaro, etc.) and do not need the fixes below, use upstream yabridge.

---

## What vstbridge adds

### Wine ≥ 9.21 plugin GUI fix

Upstream yabridge 5.1.1 breaks with Wine ≥ 9.21: plugins render their GUI but are completely non-interactive. Knobs, buttons, and sliders do not respond to mouse input at all.

**Root cause:** When a plugin window is embedded via XEmbed, Wine's `make_window_embedded()` sets an internal `wm_state_serial` field and waits for a `WM_STATE` PropertyNotify from the window manager. For embedded (non-root) windows the window manager never sees the window, so `wm_state_serial` is never cleared. This permanently blocks `window_update_client_config` — the function that updates the Win32 HWND's screen position. The HWND stays at `{0, 0, w, h}` instead of its true screen position `{abs_x, abs_y, abs_x+w, abs_y+h}`. When the user clicks at `(abs_x+dx, abs_y+dy)`, Wine translates it to client coordinates relative to `(0, 0)`, producing `(abs_x+dx, abs_y+dy)` — coordinates outside the plugin window — so the click is discarded.

**The fix** (`src/wine-host/editor.cpp`): In XEmbed mode, `fix_local_coordinates()` calls `SetWindowPos()` directly instead of sending a `ConfigureNotify` event. `SetWindowPos()` updates the Win32 HWND rect without going through the `wm_state_serial`-gated path. Wine's embedded-window guard in `window_set_config` then prevents the actual X11 window from being moved visually, so the window stays correctly positioned on screen. Mouse coordinates are translated correctly and input works.

XEmbed is also enabled by default in this fork (`editor_xembed = true` in `src/common/configuration.h`).

For the full technical analysis see [readme-fixes.md](https://github.com/rations/vstbridge/blob/master/readme-fixes.md).

### GTK3 GUI for vstbridgectl

The upstream yabridgectl management tool is command-line only. vstbridge adds a GTK3 graphical interface (`vstbridgectl-gtk`) for users who prefer not to use the terminal.

The GUI has these tabs:

- **Directories** — add and remove the directories vstbridge scans for Windows plugins
- **Sync** — run a sync with options for force, prune, verbose output, and skipping the compatibility check; live output is shown in the window
- **Status** — show the current vstbridge installation status and detected Wine version
- **Settings** — set the vstbridge installation path, choose between centralized and inline VST2 install modes, and toggle the Wine/vstbridge compatibility check
- **Blacklist** — exclude paths from the plugin scan
- **Plugins** — change per-plugin settings, such as Wine DLL overrides and editor options, without editing `vstbridge.toml` by hand

The Plugins tab also has **Fix popup menus that close immediately**, for JUCE plugins such as Superior Drummer 3, EZdrummer 3 and Hofa whose menus open and close again with Wine 10 and later. It's off by default and only needed for plugins with that problem (`editor_popup_fix = true` in `vstbridge.toml`). Root cause analysis and the original patch by singularity098.

### Per-plugin Wine environment

yabridge starts every plugin's Wine host with the same environment, so all plugins in a prefix share the same Wine settings. Plugins from different vendors don't always agree: one may need DXVK's `d3d11` and `dxgi` while another only draws with Wine's built-in versions. Until now the only way around that was a separate Wine prefix for each set of plugins.

vstbridge adds an `environment` option to `vstbridge.toml`. It sets extra environment variables for one plugin's Wine host process, such as its own `WINEDLLOVERRIDES`, so plugins with different needs can share one prefix. Set it in vstbridgectl's Plugins tab (one `KEY=VALUE` per line under **Wine environment variables**) or in `vstbridge.toml`:

```toml
["SSL Native*.vst3"]
environment = ["WINEDLLOVERRIDES=d3d11,dxgi=n,b"]
```

The variables are listed in the plugin's startup log, and changes apply the next time the plugin is loaded. The settings are per plugin, not per instance, and in a plugin group the plugin that starts the group decides the environment. See [Configuration](#configuration) for the details.

### ARA 2 (Melodyne and similar)

ARA lets a plugin such as Melodyne work on the audio of a clip directly, so it shows and edits the notes of the whole clip without first playing it back to "transfer" the audio. vstbridge bridges ARA 2 for 64-bit Windows VST3 plugins. Your DAW needs to support ARA in Linux VST3 plugins, as REAPER does.

ARA support is new and experimental. It has been tested with the Melodyne 5.4.2 demo in REAPER (analysis, note editing, several tracks, saving and reopening a project, offline render) and with Celemony's ARA test suite. Other ARA plugins, such as VocAlign or RePitch, haven't been tested yet. Reports are welcome.

To use it in REAPER:

1. Make sure **Enable ARA for plug-ins that support it** is ticked in REAPER's Preferences, under Plug-ins. It needs a REAPER restart.
2. Select an audio item and open its take FX chain (Shift+E, or right-click the item > Take > Show FX chain for active take), then add the plugin. Melodyne shows the item's notes straight away.

If Melodyne asks you to play the audio to transfer it, REAPER is still using what it saved when it last scanned the plugin. Clear the cache and re-scan in Preferences > Plug-ins > VST.

To use a plugin without ARA, tick **Disable ARA** for it in vstbridgectl's Plugins tab, or set `vst3_disable_ara = true` in `vstbridge.toml`. The DAW then sees it as a plain VST3 plugin, as in earlier versions of vstbridge. 32-bit plugins are always loaded without ARA.

---

## Requirements

- Wine Staging. This fork is tested with Wine Staging 12.0-rc1.
- Winetricks for DXVK
- A 64-bit Linux DAW (REAPER, Ardour etc.)
- GTK3 (for the vstbridgectl-gtk GUI only)

### Compatibility

Release binaries require glibc ≥ 2.34 and libstdc++ ≥ GCC 11 (built on Devuan 5 Daedalus / Debian 12 Bookworm).

| Distro | Status |
|--------|--------|
| Debian 12 Bookworm / Devuan Daedalus | ✓ |
| Debian 13 Trixie / Devuan Excalibur | ✓ |
| Ubuntu 22.04 LTS and newer | ✓ |
| Linux Mint 21+ | ✓ |
| Pop!_OS 22.04+ | ✓ |
| Fedora 35+ | ✓ |
| RHEL 9 / AlmaLinux 9 / Rocky Linux 9 | ✓ |
| openSUSE Leap 15.6 / Tumbleweed | ✓ |
| Arch Linux / Manjaro / EndeavourOS | ✓ |
| Void Linux (glibc variant) | ✓ |
| Ubuntu 20.04 LTS | ✗ glibc 2.31 |
| Debian 11 Bullseye | ✗ glibc 2.31 |
| RHEL 8 / AlmaLinux 8 / Rocky Linux 8 | ✗ glibc 2.28 |

---

## Installation

Download the latest release tarball from the [releases page](https://github.com/rations/vstbridge/releases), then extract and run the installer:

```bash
tar -xf vstbridge-<version>-x86_64.tar.gz
cd vstbridge
./install.sh
```

Each tarball comes with a `.sha256` file. You can check the download with `sha256sum -c vstbridge-<version>-x86_64.sha256`.

The installer copies everything to `~/.local/share/vstbridge/` and adds `vstbridgectl-gtk` to your application menu. No root or sudo is required.

At the end, the installer asks whether to install the iLok fix; see [iLok](#ilok). Answer no if you don't use iLok.

After installing, open **vstbridgectl** from your application menu, or run it directly:

```bash
~/.local/share/vstbridge/vstbridgectl-gtk
```

### Directories tab

Add the folders on your system that contain Windows VST2, VST3, or CLAP plugin files. Typical locations inside a Wine prefix are:

- `~/.wine/drive_c/Program Files/VstPlugins` — VST2 plugins
- `~/.wine/drive_c/Program Files/Common Files/VST3` — VST3 plugins
- `~/.wine/drive_c/Program Files/Common Files/CLAP` — CLAP plugins

Click **+ Add Directory** to open a folder browser. Hidden directories such as `.wine` are visible in the browser, and it opens in the folder typed in the field above the list. Or type or paste a path into the field above the list and press Enter or **Add**. That field takes `~/...` paths, `file://` links copied from a file manager, and several paths on separate lines. To copy a path out of the list, right click it and choose **Copy Path**, or select it and press Ctrl+C. The Blacklist tab works the same way. Add as many directories as needed, then move to the Sync tab.

### Sync tab

Click **Sync** to create the bridge `.so` files for every plugin found in your directories. The output log shows what was added, skipped, or failed. The available options are:

- **Force** — recreate all bridges even if they are already up to date
- **Prune** — remove bridges for plugins that no longer exist
- **Verbose** — show detailed output for every plugin processed
- **No verify** — skip the Wine/vstbridge compatibility check (useful if the check gives a false warning)

Run a sync whenever you install or remove Windows plugins. If the output says "found N leftover files", tick **Prune** and sync again to remove old bridge files that no longer correspond to any plugin.

### Status tab

Shows the currently installed vstbridge version, the detected Wine version, and whether the bridge files are found at the configured path. Use this to confirm everything is set up correctly.

### Settings tab

The vstbridge path is pre-configured to `~/.local/share/vstbridge` by the installer and does not need to be changed. You would only use this tab if you have moved the bridge files to a different location.

VST2 plugins are installed in centralized mode — vstbridgectl creates `~/.vst/vstbridge/` and mirrors your plugin directory structure inside it, placing the bridge `.so` alongside a copy of the Windows `.dll`. For example, a plugin at `~/.wine/drive_c/Program Files/VstPlugins/Toontrack/Superior Drummer.dll` becomes `~/.vst/vstbridge/Toontrack/Superior Drummer.so`.

### Plugins tab

Lists every plugin found in your plugin directories. Double-click a plugin, or select it and click **Configure...**, to change its settings:

- the plugin group
- the editor and compatibility options
- for VST3 plugins, **Disable ARA**
- the editor frame rate
- extra Wine environment variables, one `KEY=VALUE` per line, for example `WINEDLLOVERRIDES=d3d11,dxgi=n,b`

These are the same options described under [Configuration](#configuration).

The settings are saved as a section for that plugin in the `vstbridge.toml` that vstbridge reads for it, usually `~/.vst3/vstbridge/vstbridge.toml` (or `~/.vst/…`, `~/.clap/…`). The rest of the file, including comments, is left untouched. The section is placed above any broader patterns so it takes precedence. **Reset to Defaults** removes the section again. Plugins with their own section are marked "custom settings" in the list. Changes apply the next time the plugin is loaded.

### Configuring your DAW

After syncing, point your DAW at the vstbridge output directories so it can find the bridge plugins:

| Plugin format | DAW scan path |
|---------------|--------------|
| VST2 | `~/.vst/vstbridge/` |
| VST3 | `~/.vst3/vstbridge/` |
| CLAP | `~/.clap/vstbridge/` |

Add whichever paths apply to your plugin formats, then do a full plugin rescan in your DAW.

If you are migrating from yabridge, update your DAW's scan paths from `~/.vst/yabridge/`, `~/.vst3/yabridge/`, and `~/.clap/yabridge/` to the vstbridge equivalents above.

### iLok

iLok's installer (PACE License Support, `LicenseSupport.exe`) fails under Wine. The x86_64 release includes a script that fixes this by patching the copies of Wine's files in your Wine prefix. `install.sh` offers to run it, and if the fix is already there, to update or remove it. Close all Windows programs first, including audio programs that use Windows plugins, because Wine only starts using the patched files after they have ended. You can also run the script yourself:

```bash
cd ~/.local/share/vstbridge
bash ilok-wine-fix.sh apply    # patch ~/.wine, or the prefix in WINEPREFIX
bash ilok-wine-fix.sh status   # show what is patched, and whether it is up to date
bash ilok-wine-fix.sh undo     # restore Wine's own files and settings
```

Then download the iLok installer from [ilok.com](https://www.ilok.com) and run it with `wine LicenseSupport.exe`. It is not included with vstbridge. It also needs Wine Mono, which Wine normally offers to install.

Keep the fix if you want to update iLok from within iLok License Manager: updates need it too. You can also undo it once iLok is installed, and apply it again before you update or reinstall iLok. If you keep it, run `apply` again after upgrading Wine: Wine doesn't update the patched files.

With the fix from vstbridge 0.0.7, iLok updates fail with error `0x80070643`, and iLok License Manager is gone afterwards. To repair that, close all Windows programs, update the fix by running `install.sh` or `ilok-wine-fix.sh apply` from a newer release, and run the iLok installer again.

The fix is for iLok's installer, which all iLok-protected plugins share. Whether a plugin itself works under Wine depends on the plugin. iLok treats every Wine prefix as a separate computer, so install your plugins in the same prefix, and deactivate your licenses before deleting it.

---

## Uninstalling

From the extracted release directory, run:

```bash
chmod +x uninstall.sh
./uninstall.sh
```

This removes all files from `~/.local/share/vstbridge/` and the desktop entry. Your plugin configuration (`~/.config/vstbridgectl/config.toml`) and any per-plugin `vstbridge.toml` files are left untouched. If the [iLok fix](#ilok) is installed, the uninstaller asks whether to remove it too.

---

## Building from source

vstbridge uses Meson + Ninja and cross-compiles the Wine-side host binary with `winegcc-stable`/`wineg++-stable`.

### Prerequisites — Debian/Ubuntu/Devuan (WineHQ packages)

You need the WineHQ apt repository configured with both `winehq-staging` (for the Wine runtime) and the following packages:

```bash
sudo apt install meson ninja-build pkg-config g++ libxcb1-dev uuid-dev wine-stable-dev wine-staging-dev
```

- `wine-stable-dev` provides the Wine development headers used during compilation.
- `wine-staging-dev` provides the version-matched Wine import libraries that the linker needs.

`winegcc-stable`/`wineg++-stable` do not exist as standalone binaries in the WineHQ packages. Create them as symlinks to the staging compiler, then create the include directory and link the headers into it:

```bash
sudo ln -s /usr/bin/winegcc /usr/local/bin/winegcc-stable
sudo ln -s /usr/bin/wineg++ /usr/local/bin/wineg++-stable
sudo mkdir -p /opt/wine-staging/include
sudo ln -s /opt/wine-stable/include/wine /opt/wine-staging/include/wine
```

On Arch Linux, install `wine-staging` from the AUR; the compiler is named differently there. On Fedora, use `dnf`.

**32-bit host prerequisites — Debian/Ubuntu/Devuan**

The release's 32-bit host is a PE program (`-Dpe-bitbridge=true`), so it also runs on a WoW64 Wine such as Arch's `wine-staging`, which can't run a 32-bit Winelib host. It needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) with its `bin/` directory on your `PATH`, plus the i386 toolchain for its i386 unixlib:

```bash
sudo apt install g++-multilib libxcb1-dev:i386
```

The older 32-bit Winelib host (`-Dbitbridge=true`) only runs on a Wine with a 32-bit Unix side, and needs `g++-multilib libxcb1-dev:i386 uuid-dev:i386`.

### Building
```bash
git clone https://github.com/rations/vstbridge
cd vstbridge

# Configure
meson setup build --buildtype=release --cross-file=cross-wine.conf

# Build
ninja -C build
```

### Build options

| Option | Default | Description |
|--------|---------|-------------|
| `bitbridge` | false | Build a 32-bit Winelib host for 32-bit Windows plugins |
| `pe-bitbridge` | false | Use a 32-bit PE host built separately (see below) instead. Can't be combined with `bitbridge` |
| `clap` | true | Build CLAP plugin support |
| `vst3` | true | Build VST3 plugin support |
| `system-asio` | false | Use the system `<asio.hpp>` instead of the bundled subproject |
| `winedbg` | false | Run the Wine host under winedbg |

Example with all plugin formats and the 32-bit PE host, which is built in a second build directory with llvm-mingw:

```bash
meson setup build --buildtype=release --cross-file=cross-wine.conf \
  -Dclap=true -Dvst3=true -Dpe-bitbridge=true
ninja -C build

meson setup build-32 --buildtype=release --cross-file=cross-mingw-i686.conf -Dwine-host=pe
ninja -C build-32
```

Install `vstbridge-host-32.exe`, `vstbridge-host-32-unixlib.so` and `vstbridge-host-32-unixlib-i386.so` from `build-32` next to the files from `build`.

### Build outputs

| File | Description |
|------|-------------|
| `libvstbridge-vst2.so` | Native .so loaded by the DAW for VST2 plugins |
| `libvstbridge-vst3.so` | Native .so loaded by the DAW for VST3 plugins |
| `libvstbridge-clap.so` | Native .so loaded by the DAW for CLAP plugins |
| `libvstbridge-chainloader-vst2.so` | Tiny stub copied per-plugin (VST2) |
| `libvstbridge-chainloader-vst3.so` | Tiny stub copied per-plugin (VST3) |
| `libvstbridge-chainloader-clap.so` | Tiny stub copied per-plugin (CLAP) |
| `vstbridge-host.exe` | Wine 64-bit plugin host process |
| `vstbridge-host-32.exe` | Wine 32-bit plugin host process (`bitbridge` or `pe-bitbridge`) |
| `vstbridge-host-32-unixlib.so` | The 32-bit PE host's Linux side on a WoW64 Wine (`pe-bitbridge`) |
| `vstbridge-host-32-unixlib-i386.so` | The 32-bit PE host's Linux side on a Wine with a 32-bit Unix side (`pe-bitbridge`) |
| `vstbridge-host-arm64.exe` | Wine plugin host for pure ARM64 plugins on aarch64 (built with `cross-mingw-aarch64.conf`, see [aarch64/README.md](https://github.com/rations/vstbridge/blob/master/aarch64/README.md)) |
| `vstbridge-host-arm64-unixlib.so` | The ARM64 host's Linux side |

### Building vstbridgectl

```bash
cd tools/vstbridgectl

# Fetch dependencies and build both CLI and GUI
make
```

### Making a release tarball

`make-release.sh` builds vstbridge (with the 32-bit PE host, so llvm-mingw has to be on your `PATH`) and vstbridgectl from scratch in a temporary directory, then packages them with the installer:

```bash
./make-release.sh                    # writes dist/vstbridge-<version>-x86_64.tar.gz and .sha256
./make-release.sh --max-glibc 2.34   # also fail if the binaries need a newer glibc
```

The version comes from `git describe`. On a tagged commit (`v0.0.3`) you get `vstbridge-0.0.3-x86_64.tar.gz`. On any other commit you get a test build named after that commit, such as `vstbridge-0.0.2-16-gc41c2b1-x86_64.tar.gz`. The tracked files must be committed first.

Before writing the archive, the script checks that:

- it contains exactly the expected files
- the binaries contain no paths from the build machine
- the binaries only link expected libraries

It also prints the minimum glibc the binaries need. It then unpacks the archive, installs it into a scratch home directory, checks that vstbridgectl finds the installed files, and uninstalls it again. Published releases are built on Devuan Daedalus so they run on older distributions.

---

## Configuration

Plugin-level configuration is done via a `vstbridge.toml` file placed alongside plugin files or in a parent directory. See the upstream [yabridge configuration documentation](https://github.com/robbert-vdh/yabridge#configuration) for the available options — the TOML structure is unchanged.

vstbridge adds a few options on top of yabridge's:

| Option | Values | Description |
|--------|--------|-------------|
| `editor_xembed` | `{true,false}` | Embed the editor with XEmbed. Defaults to `true`. Set it to `false` to use yabridge's reparenting method instead. |
| `editor_coordinate_hack` | `{true,false}` | Move the Wine window back to `(0, 0)` after every resize. This helps plugins that draw their GUI offset by the window's screen position. Defaults to `false`. |
| `editor_popup_fix` | `{true,false}` | Fix JUCE popup menus that close as soon as they open with Wine 10.x and later (Superior Drummer 3, EZdrummer 3, Hofa). Defaults to `false`. |
| `environment` | `["KEY=VALUE", ...]` | Extra environment variables for this plugin's Wine host process. They override vstbridge's own settings, including `WINEPREFIX`. Defaults to none. |
| `vst3_disable_ara` | `{true,false}` | Load this VST3 plugin without ARA, so the DAW sees a plain VST3 plugin. See [ARA 2](#ara-2-melodyne-and-similar). Defaults to `false`. |

`environment` lets plugins with different Wine requirements share one prefix. For example, you can give one plugin its own DLL overrides:

```toml
# ~/.vst3/vstbridge/vstbridge.toml
["SSL Native*.vst3"]
environment = ["WINEDLLOVERRIDES=d3d11,dxgi=n,b"]

["Roland Cloud/*"]
editor_xembed = false
```

A few things to keep in mind:

- The settings apply per plugin, not per instance. VST3 and CLAP host every instance of a plugin in a single process.
- In a plugin group, all plugins share one process. The `environment` of the plugin that started the group is the one that's used.
- vstbridge uses the first section whose pattern matches the plugin, and sections don't merge. Put specific patterns above broad ones like `["*"]`.
- `WINELOADER` can't be set through `environment`, because vstbridge reads it before the host process starts. Set it in your DAW's environment instead.

### Environment variables

| Variable | Description |
|----------|-------------|
| `VSTBRIDGE_DEBUG_FILE` | Redirect log output to a file |
| `VSTBRIDGE_DEBUG_LEVEL` | Log verbosity: 0 (default) to 3 |
| `VSTBRIDGE_NO_WATCHDOG` | Disable the watchdog timer |
| `VSTBRIDGE_TEMP_DIR` | Override the temp directory used for sockets |

---

## License

GPL-3.0 — same as upstream yabridge. Copyright in individual source files is retained by the original author, Robbert van der Helm.

VST3 support is built with the Steinberg VST3 SDK 3.7.7, used under the terms of the GPL-3.0. ARA support uses Celemony's ARA API 2.3.0 headers, under the Apache License 2.0. VST2 support uses the VeSTige headers from LMMS and contains no code from Steinberg's VST2 SDK.

VST is a trademark of Steinberg Media Technologies GmbH, registered in Europe and other countries. vstbridge is not affiliated with or endorsed by Steinberg.
