# DJI Assistant 2 on Linux

Runs DJI Assistant 2 (Consumer Drones Series) in Wine and connects it to goggles on USB. No root and no Windows needed.

This is an independent project, not made, endorsed or supported by DJI. "DJI" and "DJI Assistant 2" are trademarks of their owner
and only say what it works with. No DJI software or firmware is included: download the Windows installer from DJI's website.

## Status

| | |
|---|---|
| DJI Assistant 2 | 2.1.43 |
| Goggles N3 | detected, updated to 01.00.1500 from DJI's server |
| Versions from the firmware folder | tested up to the start of the transfer, with imitated N3 and Goggles 3 |
| Unplugging, restarting the goggles | tested with an imitated device |
| Other devices | not tested. Devices that connect as a serial port will not be found |

**A firmware update is at your own risk.** Upgrade, Refresh and Downgrade in the app all write to the device.

## Install

You need Wine (tested: 12.0), winetricks, and one of these to build:

- Docker or Podman: `make container`
- or compilers: `make`

  ```sh
  # Debian, Ubuntu
  sudo apt install wine winetricks gcc make pkg-config libusb-1.0-0-dev gcc-mingw-w64-i686
  # Fedora
  sudo dnf install wine winetricks gcc make pkgconf libusb1-devel mingw32-gcc
  ```

Allow access to the device without root, then plug it in again:

```sh
sudo cp udev/70-dji-usb.rules /etc/udev/rules.d/
sudo udevadm control --reload
```

Install the app (about 3 minutes and 2.6 GB, in `~/.local/share/wineprefixes/dji-assistant2`):

```sh
./dji-assistant.sh setup "DJI Assistant 2(Consumer Drones Series) 2.1.43.exe"
```

With `setup --desktop` it is added to the application menu, too. `./dji-assistant.sh desktop` does that later (also after moving
this folder), and `./dji-assistant.sh desktop remove` takes it out again.

## Use

```sh
./dji-assistant.sh
```

`DJI_ASSISTANT_PREFIX` selects another folder for the installation. To uninstall, run `./dji-assistant.sh desktop remove` and delete
that folder.

| Problem | |
|---|---|
| The app keeps asking to connect a device | Switch the goggles on and wait until they have started: when switched off they are on USB, too, but do not answer |
| `./dji-assistant.sh list` shows nothing | Cable, or the device has no interface that the app could use |
| `cannot open the device` | The udev rule is missing, or the device was not plugged in again |
| `cannot claim interface` | Another program is using the device, for example a browser page with WebUSB |

### Firmware

The app downloads the firmware itself and offers the versions that DJI's server lists for the device, older ones included.

To install a version that DJI no longer lists, put its package into the folder `firmware` and start the app. For a device with
packages there, the app shows only those, and needs no internet for them. Without packages it shows DJI's versions again.

- A package is DJI's own `V01.00.0112_zv300_dji_system.bin` (N3): a tar archive with `zv300.cfg.sig` and the files named in it.
  None are included here.
- Other product codes: `zv902` Goggles 3, `wm1695` O3 Air Unit, `za530` O4 Air Unit, `za5305` O4 Air Unit Pro.
- Packages are unpacked into the Wine folder, so they take their size (150 to 300 MB) twice.
- Nothing is bypassed: the app checks DJI's signature and the checksums, and the device decides whether it accepts an older version.
- The app keeps every download in `DJIEngine/DJIData/firm_cache` in its folder and does not use it again. You can delete the files there.

### Network address

The goggles also appear as a network interface. In zoladkow's updates of the N3 the firmware went over the USB bridge, not over
this network, so no address should be needed. But the computer had one (192.168.60.1/24) in those updates, so an update without it
is untested. To be on the safe side, zoladkow's udev rule sets it on every connection, also when the goggles restart during an
update. Save it as `/etc/udev/rules.d/71-dji-network.rules` (`2ca3:0020` is the N3):

```
ACTION=="add", SUBSYSTEM=="net", ATTRS{idVendor}=="2ca3", ATTRS{idProduct}=="0020", RUN+="/usr/sbin/ip address replace 192.168.60.1/24 dev $name", RUN+="/usr/sbin/ip link set dev $name up"
```

A setting for a fixed interface name does not work: the goggles have a new MAC address, and so a new name, on every connection.

## How it works

```
DJI Assistant 2 -> libusb0_dji.dll -> 127.0.0.1 -> dji-usb-bridge -> libusb -> USB
            in Wine                             on Linux
```

On Windows the app reaches the device through a kernel driver, which Wine cannot run. So its `libusb0_dji.dll` is replaced by
one that passes the calls to a program on Linux. The original stays next to it as `libusb0_dji.dll.orig`.

- `src/libusb0_dji.c`: the DLL. It also tells the app when a device comes or goes, which Wine does not.
- `src/firmware.c`: part of the DLL, for the firmware folder. It redirects the app's requests for the version list and the firmware
  files to the unpacked packages, inside the app: no proxy, no certificates.
- `src/bridge.c`: the program on Linux. It starts the app and ends with it. Only programs that it started know the token that it asks for.
- `src/usb_abi.h`: data structures that the app and the DLL share.
- `dji-assistant.sh setup` also removes DJI's Windows driver, which crashes Wine, and installs the Microsoft core fonts, without
  which the user interface crashes.

`make test` runs the DLL in Wine against an imitated device: data, timeouts, unplugging.

## Credits

[zoladkow](https://github.com/zoladkow) wrote the original USB bridge and DLL, worked out how the app uses the USB driver, and
tested log export and updates on a Goggles N3. Published as [dji-linux-assistant](https://github.com/zoladkow/dji-linux-assistant)
(GPLv3), which uses Bottles instead of the system's Wine.

`src/bridge.c`, `src/libusb0_dji.c`, `src/protocol.h`, `src/usb_abi.h` and `test/test-dll.c` are derived from it and were rewritten in
December 2026: other names and structure, an access token, a free port, starting and ending with the app.

## License

[GNU General Public License, version 3](LICENSE). It covers the files in this repository, not DJI's software or firmware.
