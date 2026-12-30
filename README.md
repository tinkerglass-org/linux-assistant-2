# DJI Assistant 2 on Linux

Runs DJI Assistant 2 (Consumer Drones Series) in Wine and connects it to goggles on USB. No root and no Windows needed.

This is not a DJI product. DJI Assistant 2 itself is not included: download the Windows installer from DJI's website.

## Status

| | |
|---|---|
| DJI Assistant 2 | 2.1.43 |
| Goggles N3 | detected |
| Unplugging, restarting the goggles | tested with an imitated device |
| Other devices | not tested. Devices that connect as a serial port will not be found |

The USB part comes from an earlier version of this bridge, with which a Goggles N3 exported its log (3.5 GB) and was updated
twice (01.00.0900 to 1000 to 1100). This version has not done either yet.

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

## Use

```sh
./dji-assistant.sh
```

`DJI_ASSISTANT_PREFIX` selects another folder for the installation. To uninstall, delete that folder.

| Problem | |
|---|---|
| The app keeps asking to connect a device | Switch the goggles on and wait until they have started: when switched off they are on USB, too, but do not answer |
| `./dji-assistant.sh list` shows nothing | Cable, or the device has no interface that the app could use |
| `cannot open the device` | The udev rule is missing, or the device was not plugged in again |
| `cannot claim interface` | Another program is using the device, for example a browser page with WebUSB |

## How it works

```
DJI Assistant 2 -> libusb0_dji.dll -> 127.0.0.1 -> dji-usb-bridge -> libusb -> USB
            in Wine                             on Linux
```

On Windows the app reaches the device through a kernel driver, which Wine cannot run. So its `libusb0_dji.dll` is replaced by
one that passes the calls to a program on Linux. The original stays next to it as `libusb0_dji.dll.orig`.

- `src/libusb0_dji.c`: the DLL. It also tells the app when a device comes or goes, which Wine does not.
- `src/bridge.c`: the program on Linux. It starts the app and ends with it. Only programs that it started know the token that it asks for.
- `src/usb_abi.h`: data structures that the app and the DLL share.
- `dji-assistant.sh setup` also removes DJI's Windows driver, which crashes Wine, and installs the Microsoft core fonts, without
  which the user interface crashes.

`make test` runs the DLL in Wine against an imitated device: data, timeouts, unplugging.
