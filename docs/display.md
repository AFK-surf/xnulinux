<!-- SPDX-License-Identifier: GPL-2.0-only -->
# The hosted display

The hosted system has one display, `kexts/XnuDisplay`. Its framebuffer is memory `xnu.ko` reserves in XNU's boot data;
WindowServer's frames reach the host in one of two ways, and the display's mode can be changed while the system runs.

## Modes

`xnu.ko` starts the display at `fb_width` x `fb_height` (1280 x 800), at twice the density with `fb_density=2`, and reserves room for modes up to `fb_max_width` x
`fb_max_height`. A mode is asked for by writing it to the module's `fb_mode` parameter, as root:

    echo 1920x1200 > /sys/module/xnu/parameters/fb_mode
    echo 3840x2400@2 > /sys/module/xnu/parameters/fb_mode

`@2` is a display of twice the pixel density: macOS draws at 2x, and System Settings names the mode by its size in
points (1920 x 1200). A mode is at least 640 x 480 and no larger than the room; anything else is ignored.

To WindowServer a new mode is a new display: XnuDisplay unplugs the display, publishes the new timing and plugs it in a
second later. Windows keep their place in points. The display has no scaler, so
System Settings offers the current mode only.

With `notched_panel=` the display is macOS's built-in one, and it keeps the mode it started with: WindowServer does not
follow a built-in display that is plugged in again. In the first boot with a notch the mode was changed so, WindowServer
stayed at 1280 x 800 and nothing was shown. XnuDisplay logs another mode that is asked for and leaves it, so such a run
starts in the panel's mode (`tools/asahi/host/run.sh` does).

For a built-in display macOS also offers modes of its own, such as 1512 x 945 points on a panel of 1512 x 982: the
desktop without the rows beside the notch. The panel's mode stays; WindowServer's frame is of another size, and its swap
says which part of the display it takes. XnuDisplay passes that on, and the viewers draw the frame there, scaled if it has
to be, and send the pointer's positions as parts of the desktop, which is how macOS takes them. (Drawn at the display's
top left corner, with positions as parts of the display, every click landed above the arrow, more so further down.)

## The frames on the host

- **The dump.** With `fb_dump=FILE` and `fb_dump_ms=N`, XnuDisplay copies each frame into the framebuffer and a thread
  of `xnu.ko` writes it to the file every N milliseconds: the raw BGRA rows of the current mode at offset 0, and in the
  file's last 16 bytes a 64-bit counter (odd while the rows are written), the mode's width and its height.
  `tools/hosted/fb2png.py` and `tools/hosted/xnu-stream.py` read it. It is no way to show motion: the timer has nothing
  to do with the frames, and one that is copied while the rows are written is torn, at 3024 x 1964 most of them once
  macOS draws 120 a second.
- **The surfaces themselves.** A host program that shows the frames maps the hosted system's memory through fki
  (`/dev/xnu-hostcall`, `XNU_HOSTCALL_FOREIGN`), starting at the control words at `fb_pa` (another parameter of the
  module, root only), and counts its frames there. While it does, XnuDisplay copies nothing: it names the pages of the
  surface WindowServer swapped, and the dump stands still. `FramebufferControl` in `kexts/XnuDisplay/XnuDisplay.cpp` is
  the layout and says when a reader has a whole frame. Surfaces that are not 8-bit BGRA (a deep
  framebuffer) or larger than the room are still copied, and named as the framebuffer.

While protected video plays (Widevine in a browser), WindowServer does not draw the video into the desktop: it swaps
the video's own surface ('420v') as a layer under a desktop surface that is transparent there, and its framebuffers
are protected surfaces. XnuDisplay converts and scales the video into the framebuffer under the desktop's pixels, for
the dump and for a host program alike (about 10 ms a frame for a full-screen video at 3840x2160). A process gets no
address for a protected surface from IOSurface; the Metal device takes its pages from the kernel (`kexts/XnuDrm`).

## On a virtual terminal: `tools/hosted/xnu-vt`

`xnu-vt` gives the hosted system one of the host's virtual terminals: while that VT is the active one, the host's
display shows macOS and its keyboards and pointers go to XnuInput. Ctrl-Alt-F<n> leaves, like from any VT.

    make -C tools/hosted/xnu-vt
    sudo tools/hosted/xnu-vt/xnu-vt --tty /dev/tty8 --card /dev/dri/card1 --output gpu --mode native@2
    sudo chvt 8

- `--output kms` copies the surfaces on the CPU into two KMS dumb buffers that take turns on the screen, flipped at the
  vertical sync; any KMS driver will do.
- `--output gpu` shows the surfaces themselves: the output is taken as a Vulkan display (`VK_KHR_display`,
  `VK_EXT_acquire_drm_display`) and each frame is copied on the GPU from the hosted system's pages
  (`VK_EXT_external_memory_host`, or, on a driver without it such as Asahi's Honeykrisp, as a dma-buf fki makes of
  them, `XNU_HOSTCALL_FOREIGN_DMABUF`) at the output's vertical sync.
- `--mode` asks for a display mode each time the VT is entered: `native` is the output's own, `WIDTHxHEIGHT[@2]` any
  other. A mode smaller than the output is shown at the largest whole factor that fits, centred.

A multi-touch pad (a MacBook's under Asahi) is a pointer too: one finger moves it, two scroll, pressing the pad clicks,
with two fingers on it the right button, as is a tap of two fingers (off the pad within 250 ms, less than 2 mm
of travel, no press). The input devices stay open while the desktop has the screen (only not
grabbed): the MacBook's pad refuses an open that comes after the compositor closed it.

The pointer's positions go to XnuInput every 2 ms on the path between the devices' reports, 5 ms behind it: with the
reports as they come (every 8 ms from a MacBook's pad) a frame at 120 Hz had one, two or no new position, and a dragged
window went unevenly. Scrolling with two fingers goes the same way, in whole pixels.

While macOS's screen moves, `xnu-vt` keeps the host's CPUs at their highest clock (`scaling_min_freq`), and
gives them back a second after it stopped: at the clocks Linux's governor chose, a large window dragged on a 120 Hz
MacBook missed one vertical sync in four. macOS moves WindowServer's one busy thread between the hosted CPUs, and the
governor sees a load on each of them, not that thread.

An Apple keyboard has its own modifiers on the VT: what `hid_apple` was told to swap for the desktop
(`swap_fn_leftctrl`, `swap_opt_cmd`, `swap_ctrl_cmd`) is written 0 when the VT is entered and written back when it is
left or `xnu-vt` ends, each time once every key is up. The chord that leaves is Ctrl-Option-F<n> as the keys are
printed, and also the keys that are Ctrl-Alt-F<n> on the desktop: with fn and Control, and Option and Command swapped
there, fn-Command-F<n>, which macOS then does not get (Command-F<n> without fn it does). fn may be held with the first
or not: `hid_apple`'s `fnmode`, which is left as it is, decides what the top row sends, and `xnu-vt` goes by the key.
An `xnu-vt` that crashed or was killed (`SIGKILL`) on the VT leaves the swaps off: write them to
`/sys/module/hid_apple/parameters` again. A swap made elsewhere (keyd, a udev hwdb) is not undone.

## In a window: `xnu-vt --serve` and `tools/hosted/xnu-view.py`

The window is a program of the desktop's user, and `/dev/xnu-hostcall` and the hosted memory behind it are root's. So
`xnu-vt --serve SOCKET`, as root, copies the surfaces into memory the window can only read, and the window draws them on
the desktop's GPU:

    sudo tools/hosted/xnu-vt/xnu-vt --serve $XDG_RUNTIME_DIR/xnu-frames &
    python3 tools/hosted/xnu-view.py --frames $XDG_RUNTIME_DIR/xnu-frames --input /var/tmp/xnu-input

The socket belongs to the owner of the directory it is in, here the user. The window asks for the next frame each time it has drawn one:
it gets each new one at the desktop's own refresh, and while it is not seen (another workspace, another VT) none is copied.
`--mode` asks for a display mode as `xnu-vt`'s does; `native` is the size of the full-screen window in the monitor's
pixels, so that macOS's are not scaled.

## Both

With NVIDIA's driver both outputs need `nvidia-drm` loaded with `modeset=1`. The hosted pointer's image is a layer of
its own that is in neither the dump nor the surfaces: `xnu-vt` draws an arrow where it sent the pointer.
A wheel scrolls by pixels through XnuInput's scroll service (40 pixels a notch, in the direction macOS's natural scrolling
setting gives a mouse): macOS scales a HID wheel by how fast its reports come, which a pointer that sends many small steps
turns into scrolling too fast to control.
