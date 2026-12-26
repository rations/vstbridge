#!/bin/sh
# vstbridge installer — installs pre-built binaries from a release tarball.
#
# Usage:
#   ./install.sh              # user install (~/.local/share/vstbridge, ~/.local/share/applications)
#   ./install.sh --uninstall  # remove installed files

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

# ── Parse arguments ──────────────────────────────────────────────────────────

UNINSTALL=0

for arg in "$@"; do
    case "$arg" in
        --uninstall) UNINSTALL=1 ;;
        --help|-h)
            echo "Usage: $0 [--uninstall]"
            echo "  (no flags)   Install for the current user"
            echo "  --uninstall  Remove installed files"
            exit 0
            ;;
    esac
done

DATA_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/vstbridge"
APPS_DIR="${XDG_DATA_HOME:-$HOME/.local/share}/applications"

# ── Uninstall ────────────────────────────────────────────────────────────────

if [ "$UNINSTALL" -eq 1 ]; then
    # The script that undoes the iLok fix stays if the user keeps the fix
    FIX="$DATA_DIR/ilok-wine-fix.sh"
    if [ -f "$FIX" ]; then
        if bash "$FIX" ask-undo; then
            rm -f "$FIX"
        else
            echo "Kept the iLok fix. To remove it later:  bash \"$FIX\" undo"
        fi
    fi

    echo "Removing bridge and tool files from $DATA_DIR"
    rm -f \
        "$DATA_DIR"/libvstbridge-vst2.so \
        "$DATA_DIR"/libvstbridge-vst3.so \
        "$DATA_DIR"/libvstbridge-clap.so \
        "$DATA_DIR"/libvstbridge-chainloader-vst2.so \
        "$DATA_DIR"/libvstbridge-chainloader-vst3.so \
        "$DATA_DIR"/libvstbridge-chainloader-clap.so \
        "$DATA_DIR"/vstbridge-host.exe \
        "$DATA_DIR"/vstbridge-host.exe.so \
        "$DATA_DIR"/vstbridge-host-unixlib.so \
        "$DATA_DIR"/vstbridge-host-32.exe \
        "$DATA_DIR"/vstbridge-host-32.exe.so \
        "$DATA_DIR"/vstbridge-host-32-unixlib.so \
        "$DATA_DIR"/vstbridge-host-32-unixlib-i386.so \
        "$DATA_DIR"/vstbridge-host-arm64.exe \
        "$DATA_DIR"/vstbridge-host-arm64-unixlib.so \
        "$DATA_DIR"/vstbridgectl \
        "$DATA_DIR"/vstbridgectl-gtk

    echo "Removing $APPS_DIR/vstbridgectl-gtk.desktop"
    rm -f "$APPS_DIR/vstbridgectl-gtk.desktop"

    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database "$APPS_DIR" 2>/dev/null || true
    fi
    echo "Done."
    exit 0
fi

# ── Verify we are running from the extracted tarball ─────────────────────────

for f in \
    libvstbridge-vst2.so \
    libvstbridge-chainloader-vst2.so \
    vstbridge-host.exe \
    vstbridgectl \
    vstbridgectl-gtk
do
    if [ ! -f "$SCRIPT_DIR/$f" ]; then
        echo "Error: $f not found in $SCRIPT_DIR" >&2
        echo "Run this script from the extracted vstbridge release directory." >&2
        exit 1
    fi
done

# ── Install all files to ~/.local/share/vstbridge/ ───────────────────────────

mkdir -p "$DATA_DIR"

# The 32-bit host is a PE program with unixlibs since 0.0.4. vstbridgectl would still pick up
# the Winelib host's .exe.so from an older install, so remove it.
if [ -f "$SCRIPT_DIR/vstbridge-host-32-unixlib.so" ]; then
    rm -f "$DATA_DIR/vstbridge-host-32.exe.so"
fi

for f in \
    libvstbridge-vst2.so \
    libvstbridge-vst3.so \
    libvstbridge-clap.so \
    libvstbridge-chainloader-vst2.so \
    libvstbridge-chainloader-vst3.so \
    libvstbridge-chainloader-clap.so \
    vstbridge-host.exe \
    vstbridge-host.exe.so \
    vstbridge-host-unixlib.so \
    vstbridge-host-32.exe \
    vstbridge-host-32.exe.so \
    vstbridge-host-32-unixlib.so \
    vstbridge-host-32-unixlib-i386.so \
    vstbridge-host-arm64.exe \
    vstbridge-host-arm64-unixlib.so \
    vstbridgectl \
    vstbridgectl-gtk \
    ilok-wine-fix.sh
do
    if [ -f "$SCRIPT_DIR/$f" ]; then
        cp "$SCRIPT_DIR/$f" "$DATA_DIR/$f"
        chmod 755 "$DATA_DIR/$f"
    fi
done

echo "Installed files to: $DATA_DIR"

# ── Install desktop entry (with full path to binary) ─────────────────────────

mkdir -p "$APPS_DIR"
cat > "$APPS_DIR/vstbridgectl-gtk.desktop" << EOF
[Desktop Entry]
Version=1.0
Type=Application
Name=vstbridgectl
GenericName=Wine Plugin Manager
Comment=Manage vstbridge Wine plugin installations
Exec=$DATA_DIR/vstbridgectl-gtk
Icon=preferences-system
Categories=AudioVideo;Audio;Multimedia;
Terminal=false
Keywords=vst;vst3;clap;wine;vstbridge;plugin;audio;
EOF

echo "Installed desktop entry: $APPS_DIR/vstbridgectl-gtk.desktop"

if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database "$APPS_DIR" 2>/dev/null || true
fi

# ── Done ──────────────────────────────────────────────────────────────────────

echo ""
echo "vstbridge installed successfully."
echo ""
echo "Next steps:"
echo "  1. Open vstbridgectl from your application menu, or run:"
echo "     $DATA_DIR/vstbridgectl-gtk"
echo ""
echo "  2. Go to the Directories tab and click Add to add the folders"
echo "     that contain your Windows VST2, VST3, or CLAP plugins."
echo "     Typical locations inside a Wine prefix:"
echo "       ~/.wine/drive_c/Program Files/Common Files/VstPlugins         (VST2)"
echo "       ~/.wine/drive_c/Program Files/Common Files/VST3  (VST3)"
echo "       ~/.wine/drive_c/Program Files/Common Files/CLAP  (CLAP)"
echo ""
echo "  3. Go to the Sync tab and click Sync to create the bridge files."
echo ""
echo "  4. Point your DAW at the vstbridge output directories:"
echo "       VST2:  ~/.vst/vstbridge/"
echo "       VST3:  ~/.vst3/vstbridge/"
echo "       CLAP:  ~/.clap/vstbridge/"
# The aarch64 build's Wine has the dxgi fix that makes DXVK unnecessary, and DXVK
# doesn't run on the Raspberry Pi 5's GPU
if [ ! -f "$SCRIPT_DIR/vstbridge-host-unixlib.so" ]; then
    echo ""
    echo " Note: some plugins require DXVK to render their GUI inside a DAW."
    echo " Install DXVK via winetricks:  winetricks dxvk - for older hardware try dxvk1092"
    echo " as the latest dxvk can cause your DAW to freeze."
fi 

# ── Optional: let the iLok installer run under Wine ───────────────────────────

# Only asked in a terminal, so that scripted installs don't wait for an answer. The aarch64
# build doesn't come with this script, because its Wine already has these fixes.
if [ -f "$SCRIPT_DIR/ilok-wine-fix.sh" ] && [ -t 0 ] && [ -t 1 ]; then
    # The installed copy, so that the commands shown below keep working when this directory is gone
    ILOK_FIX="$DATA_DIR/ilok-wine-fix.sh"
    PREFIX="${WINEPREFIX:-$HOME/.wine}"
    state=$(bash "$ILOK_FIX" state 2>/dev/null) || state=

    echo ""
    echo "Optional: iLok fix"
    case "$state" in
        current)
            echo "  The iLok fix is already installed in $PREFIX and up to date."
            echo ""
            printf "Press Enter to keep it, or type r to remove it: "
            ;;
        outdated)
            echo "  The iLok fix in $PREFIX is out of date: it comes from an older vstbridge,"
            echo "  was made for another version of Wine, or is incomplete. Close any running"
            echo "  Windows programs before updating or removing it."
            echo ""
            printf "Update the iLok fix? [y/N], or type r to remove it: "
            ;;
        *)
            echo "  The iLok installer (LicenseSupport.exe) fails under Wine. This fix patches the"
            echo "  copies of Wine's files in $PREFIX so that it can run."
            echo "  The iLok installer is not included: download it from https://www.ilok.com and"
            echo "  run it yourself afterwards. Close any running Windows programs first."
            echo ""
            printf "Install the iLok fix? [y/N] "
            ;;
    esac
    read -r answer || answer=

    action=
    case "$state:$answer" in
        current:[Rr]|outdated:[Rr]) action=undo ;;
        current:*) ;;
        *:[Yy]|*:[Yy][Ee][Ss]) action=apply ;;
    esac
    if [ -n "$action" ]; then
        echo ""
        if ! bash "$ILOK_FIX" "$action"; then
            echo ""
            echo "vstbridge is installed, but changing the iLok fix failed. To try it again:"
            echo "  bash \"$ILOK_FIX\" $action"
        elif [ "$action" = apply ]; then
            echo "To undo the fix:  bash \"$ILOK_FIX\" undo"
        fi
    fi
fi
