# USB devices

The hosted macOS drives a USB device of the Linux host's with its own drivers. Linux keeps the host controller; the
device's transfers go through a byte channel.

- `kexts/XnuUsb` subclasses Apple's virtual host controller (`AppleUSBVHCI`), so it is only in a collection linked
  with Apple's kexts. The controller speaks 16-byte messages to a device side; XnuUsb carries them, and the endpoints'
  data, over byte channel 2. The class declarations (`USBVHCIABI.h`) are those of macOS 27.3's kernelcache: `kclink`
  checks every vtable slot against the collection it links.
- `tools/hosted/xnu-usb/xnu-usb` is the device side: it holds one device through usbfs, taking it from Linux's own
  drivers, and answers the controller for one port with that device on it.

## Setting it up

The controller is off unless the hosted system starts with the boot-arg `xnuusb=1` (`BOOTARGS` of
`scripts/xnulinux-boot.sh`). On the host, with the hosted system running, name the device as `/sys/bus/usb/devices`
does:

    make -C tools/hosted/xnu-usb
    sudo tools/hosted/xnu-usb/xnu-usb 1-1

The device appears in the hosted system when the program starts, leaves when it ends, and comes back when it is
plugged in again at the same port. Eject its volumes in the hosted system before ending the program. Linux's own
drivers do not get the device back when the program ends: they bind again when it is plugged in again.

## What it does not do

- One device at a time, on a link of 480 Mbit/s at most: the controller is a high-speed one, and the program does
  not take a device on a SuperSpeed link.
- No isochronous endpoints.
- A bulk endpoint's stall is not shown to the hosted system: the program clears the halt and ends the transfer short,
  which is what a mass-storage driver expects and not what every class does.
- `/dev/xnu-chan2` is root's and carries the raw device with no authentication.
