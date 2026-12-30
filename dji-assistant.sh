#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# DJI Assistant 2 on Linux, in a Wine prefix of its own. See README.md.
set -euo pipefail

usage() {
	cat <<-USAGE
		usage: dji-assistant.sh setup INSTALLER.exe   install DJI Assistant 2
		       dji-assistant.sh                       start it
		       dji-assistant.sh list                  show the DJI devices that Linux sees
	USAGE
}

here=$(dirname "$(readlink -f "$0")")
bridge=$here/build/dji-usb-bridge
export WINEPREFIX=${DJI_ASSISTANT_PREFIX:-$HOME/.local/share/wineprefixes/dji-assistant2}
export WINEDEBUG=${WINEDEBUG:--all}
export WINEDLLOVERRIDES="winemenubuilder.exe=d"
app="$WINEPREFIX/drive_c/Program Files (x86)/DJI Product/DJI Assistant 2 (Consumer Drones Series)"
dll="$app/DJIEngine/libusb0_dji.dll"

need() {
	command -v "$1" >/dev/null || { echo "$1 is missing: install it first" >&2; exit 1; }
}

# The installer sets up DJI's Windows USB driver, which crashes Wine at every start. Without its .inf
# Wine does not install it again when a device is plugged in.
remove_driver() {
	local key='HKLM\System\CurrentControlSet' windows="$WINEPREFIX/drive_c/windows" name
	for name in 'Enum\ROOT\LIBUSB-WIN32 DEVICES' 'Enum\USB' 'Services\libusb0_device'; do
		wine reg delete "$key\\$name" /f >/dev/null 2>&1 || true
	done
	wineserver -k || true
	rm -rf "$windows"/inf/DEVICE_BULK.* "$windows"/system32/driverstore/filerepository/DEVICE_BULK.inf_*
}

setup() {
	local installer
	installer=$(readlink -e "$1") || { echo "no such file: $1" >&2; exit 1; }
	need winetricks
	WINEDLLOVERRIDES="$WINEDLLOVERRIDES;mshtml=;mscoree=" wineboot -i
	if [ ! -e "$app/DJI Assistant 2.exe" ]; then
		wine "$installer" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /SP- /LANG=english
		wineserver -w
	fi
	[ -e "$dll" ] || { echo "the installer did not install DJI Assistant 2 (Consumer Drones Series)" >&2; exit 1; }
	remove_driver
	# The user interface crashes without Arial and Times New Roman.
	[ -e "$WINEPREFIX/drive_c/windows/Fonts/arial.ttf" ] || winetricks -q corefonts
	wineserver -w
	echo "Installed. Start it with: $0"
}

run() {
	[ -e "$dll" ] || { echo "DJI Assistant 2 is not installed yet." >&2; usage >&2; exit 1; }
	[ -e "$dll.orig" ] || cp "$dll" "$dll.orig"
	cmp -s "$here/build/libusb0_dji.dll" "$dll" || cp "$here/build/libusb0_dji.dll" "$dll"
	cd "$app"
	# The first program ends at once. The bridge has to stay until the last one has.
	exec "$bridge" sh -c 'wine "DJI Assistant 2.exe"; wineserver -w'
}

[ -x "$bridge" ] || { echo "Not built yet: run 'make' or 'make container' in $here" >&2; exit 1; }
need wine
need wineserver
case "${1:-run} $#" in
"run "[01]) run ;;
"setup 2") mkdir -p "$(dirname "$WINEPREFIX")"; setup "$2" ;;
"list 1") exec "$bridge" --list ;;
*) usage >&2; exit 2 ;;
esac
