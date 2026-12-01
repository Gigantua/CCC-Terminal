#!/bin/sh
# Installs ccc for the current user: bin/ccc to ~/.local/bin, a menu entry and the icon. Builds first if needed.
# PREFIX=/usr/local sh install.sh installs elsewhere (with sudo for a system folder).
set -e
cd "$(dirname "$0")"
[ -x bin/ccc ] || sh build.sh
prefix=${PREFIX:-$HOME/.local}
data=$prefix/share
[ -z "$PREFIX" ] && [ -n "$XDG_DATA_HOME" ] && data=$XDG_DATA_HOME
install -Dm755 bin/ccc "$prefix/bin/ccc"
# SwiftShader (build_swiftshader.sh) is found next to the executable.
if [ -f bin/libvk_swiftshader.so ]; then
    install -m644 bin/libvk_swiftshader.so bin/vk_swiftshader_icd.json bin/swiftshader-LICENSE.txt "$prefix/bin/"
fi
# The full path: a desktop session's PATH often lacks ~/.local/bin.
mkdir -p "$data/applications"
sed "s|^Exec=.*|Exec=$prefix/bin/ccc|; s|^TryExec=.*|TryExec=$prefix/bin/ccc|" ccc.desktop > "$data/applications/ccc.desktop"
chmod 644 "$data/applications/ccc.desktop"
install -Dm644 icons/ccc.png "$data/icons/hicolor/256x256/apps/ccc.png"
command -v update-desktop-database > /dev/null && update-desktop-database -q "$data/applications" || true
touch "$data/icons/hicolor"
echo "installed $prefix/bin/ccc, $data/applications/ccc.desktop, $data/icons/hicolor/256x256/apps/ccc.png"
