#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-only
# DJI Assistant 2 on Linux, in a Wine prefix of its own. See README.md.
set -euo pipefail

usage() {
	cat <<-USAGE
		usage: dji-assistant.sh setup INSTALLER.exe   install DJI Assistant 2
		       dji-assistant.sh                       start it
		       dji-assistant.sh list                  show the DJI devices that Linux sees
		       dji-assistant.sh desktop               add it to the application menu
		       dji-assistant.sh desktop remove        take it out of the menu again
		setup --desktop INSTALLER.exe does both setup and desktop.
	USAGE
}

here=$(dirname "$(readlink -f "$0")")
bridge=$here/build/dji-usb-bridge
export WINEPREFIX=${DJI_ASSISTANT_PREFIX:-$HOME/.local/share/wineprefixes/dji-assistant2}
export WINEDEBUG=${WINEDEBUG:--all}
export WINEDLLOVERRIDES="winemenubuilder.exe=d"
app="$WINEPREFIX/drive_c/Program Files (x86)/DJI Product/DJI Assistant 2 (Consumer Drones Series)"
dll="$app/DJIEngine/libusb0_dji.dll"
data=${XDG_DATA_HOME:-$HOME/.local/share}
entry=$data/applications/dji-assistant-linux.desktop
icon=$data/icons/hicolor/256x256/apps/dji-assistant-linux.png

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

# Quotes a word for the Exec line of a desktop entry.
quote() {
	printf '"%s"' "$(sed 's/[\\"`$]/\\\\&/g; s/%/%%/g' <<<"$1")"
}

# The icon is the PNG in the installed program.
extract_icon() (
	exe="$app/DJI Assistant 2.exe"
	export LC_ALL=C
	# Every reader reads to the end: with pipefail a closed pipe would count as an error.
	start=$(grep -aobP '\x89PNG\r' "$exe" | sed -n '1s/:.*//p')
	[ -n "$start" ] || exit 1
	end=$(tail -c "+$((start + 1))" "$exe" | grep -aob IEND | sed -n '1s/:.*//p')
	[ -n "$end" ] || exit 1
	mkdir -p "$(dirname "$icon")"
	head -c "$((start + end + 8))" "$exe" | tail -c "$((end + 8))" >"$icon"
)

desktop() {
	[ -e "$dll" ] || { echo "DJI Assistant 2 is not installed yet." >&2; exit 1; }
	local command
	command=$(quote "$here/dji-assistant.sh")
	[ -z "${DJI_ASSISTANT_PREFIX:-}" ] ||
		command="env $(quote "DJI_ASSISTANT_PREFIX=$(readlink -f "$WINEPREFIX")") $command"
	extract_icon || echo "no icon found in the program, the entry has none" >&2
	mkdir -p "$(dirname "$entry")"
	cat >"$entry" <<-ENTRY
		[Desktop Entry]
		Type=Application
		Name=DJI Assistant 2
		Comment=Update DJI goggles and export their logs
		Exec=$command
		Icon=dji-assistant-linux
		Categories=Utility;
		StartupWMClass=djibrowser.exe
	ENTRY
	echo "Added to the application menu: $entry"
}

# Unpacks the packages in firmware/ to where libusb0_dji.dll looks for them, with a list of the versions
# for each product. The app then shows these instead of the ones on DJI's server.
firmware() {
	local target="$WINEPREFIX/drive_c/dji-firmware" package cfg release product version date dir
	local -A lists=()
	for package in "$here"/firmware/*.bin; do
		[ -e "$package" ] || continue
		cfg=$(tar -tf "$package" 2>/dev/null | grep -xE '[a-z0-9_]+\.cfg\.sig') || cfg=
		release=$(tar -xOf "$package" "$cfg" 2>/dev/null | LC_ALL=C grep -ao '<release version="[0-9.]*".*' | tr -d '\0') || release=
		version=$(sed -nE '1s/^<release version="([0-9.]+)".*/\1/p' <<<"$release")
		date=$(sed -nE '1s|.* from="([0-9]+)/([0-9]+)/([0-9]+)".*|\1-\2-\3|p' <<<"$release")
		if [ -z "$version" ]; then
			echo "not a firmware package, left out: $package" >&2
			continue
		fi
		product=${cfg%.cfg.sig}
		dir=$target/$product/$version
		if [ ! -e "$dir" ] || [ "$package" -nt "$dir/$cfg" ]; then
			echo "unpacking $product $version"
			rm -rf "$dir" "$target/unpacking"
			mkdir -p "$target/unpacking" "$target/$product"
			tar -xf "$package" -C "$target/unpacking" --no-same-owner --touch
			mv "$target/unpacking" "$dir"
		fi
		lists[$product]+=${lists[$product]:+,}$(printf '{"flow":"formal","product_version":"%s","release_note":{"en":"%s"},"released_time":"%s","roles":null,"sub_product_types":null}' \
			"$version" "From the firmware folder" "$date")
	done
	# Whatever has no package any more goes.
	for dir in "$target"/*/*/; do
		[ -e "$dir" ] || continue
		product=$(basename "$(dirname "$dir")")
		[[ ${lists[$product]:-} == *"\"$(basename "$dir")\""* ]] || rm -rf "$dir"
	done
	rm -f "$target"/*/list.json
	for product in "${!lists[@]}"; do
		echo "[${lists[$product]}]" >"$target/$product/list.json"
		echo "$product: the app shows the versions in $here/firmware only"
	done
	if [ ${#lists[@]} -gt 0 ]; then
		# The app continues an unfinished download, even one that turned out to be damaged.
		rm -f "$app"/DJIEngine/DJIData/firm_cache/*.sig
	else
		rm -rf "$target"
	fi
}

run() {
	[ -e "$dll" ] || { echo "DJI Assistant 2 is not installed yet." >&2; usage >&2; exit 1; }
	[ -e "$dll.orig" ] || cp "$dll" "$dll.orig"
	cmp -s "$here/build/libusb0_dji.dll" "$dll" || cp "$here/build/libusb0_dji.dll" "$dll"
	firmware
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
"setup 3")
	[ "$2" = --desktop ] || { usage >&2; exit 2; }
	mkdir -p "$(dirname "$WINEPREFIX")"
	setup "$3"
	desktop
	;;
"desktop 1") desktop ;;
"desktop 2")
	[ "$2" = remove ] || { usage >&2; exit 2; }
	rm -f "$entry" "$icon"
	;;
"list 1") exec "$bridge" --list ;;
*) usage >&2; exit 2 ;;
esac
