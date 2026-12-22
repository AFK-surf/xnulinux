#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""A window for the hosted macOS's screen, with its keyboard and mouse: the display and input on the host's desktop.

    xnu-viewer.py [--fb /var/tmp/xnu-fb] [--input /var/tmp/xnu-input] [--screen 1280x800] [--fps 30]

xnu.ko writes the screen to its fb_dump file (raw 32-bit BGRA rows, then a 64-bit sequence counter: odd while a frame is
being written); this shows it. The window's keys and mouse go to the system as Linux evdev records appended to xnu.ko's
input_in file, as xnu-input.py does. Both files must exist before xnu.ko is loaded with fb_width, fb_height, fb_dump and
input_in. Needs Tk (python3-tk). Keys are sent as X11 keycodes minus 8, which are Linux's key codes on an evdev X server
(X11 and XWayland on Linux).
"""
import argparse, base64, os, socket, stat, struct, sys, time, tkinter, zlib

EV_SYN, EV_KEY, EV_ABS = 0, 1, 3
BTN_LEFT, BTN_RIGHT, BTN_MIDDLE = 0x110, 0x111, 0x112


def frame(path, w, h):
    """The screen as a PNG, or None when no complete new frame is there."""
    size = w * h * 4
    with open(path, 'rb') as f:
        f.seek(size)
        a = f.read(8)
        if len(a) < 8:
            return None, 0
        seq = struct.unpack('<Q', a)[0]
        if seq & 1 or seq == 0:
            return None, seq
        f.seek(0)
        d = f.read(size)
        f.seek(size)
        if f.read(8) != a:
            return None, seq
    rows = bytearray()
    for y in range(h):
        row = d[y * w * 4:(y + 1) * w * 4]
        rgb = bytearray(w * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = row[2::4], row[1::4], row[0::4]
        rows += b'\0' + rgb

    def chunk(t, b):
        return struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(bytes(rows), 1)) + chunk(b'IEND', b'')), seq


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--fb', default='/var/tmp/xnu-fb')
    ap.add_argument('--input', default='/var/tmp/xnu-input')
    ap.add_argument('--screen', default='1280x800')
    ap.add_argument('--fps', type=int, default=30)
    ap.add_argument('--png', help='write one frame to this PNG and exit (no window)')
    a = ap.parse_args()
    w, h = map(int, a.screen.split('x'))
    if a.png:
        png, seq = frame(a.fb, w, h)
        if png is None:
            sys.exit('xnu-viewer: no complete frame in ' + a.fb)
        open(a.png, 'wb').write(png)
        return

    if stat.S_ISSOCK(os.stat(a.input).st_mode):     # the test VM's serial port
        sock = socket.socket(socket.AF_UNIX)
        sock.connect(a.input)
        put = sock.sendall
    else:
        put = open(a.input, 'ab', buffering=0).write

    def send(*events):
        put(b''.join(struct.pack('<HHi', t, c, v) for t, c, v in events) + struct.pack('<HHi', EV_SYN, 0, 0))

    root = tkinter.Tk()
    root.title('XNU')
    label = tkinter.Label(root, borderwidth=0, highlightthickness=0, cursor='none')
    label.pack()
    state = {'seq': -1, 'img': None}

    def pointer(e):
        send((EV_ABS, 0, min(max(e.x, 0), w - 1) * 32767 // (w - 1)), (EV_ABS, 1, min(max(e.y, 0), h - 1) * 32767 // (h - 1)))

    def button(e, down):
        code = {1: BTN_LEFT, 2: BTN_MIDDLE, 3: BTN_RIGHT}.get(e.num)
        if code:
            pointer(e)
            send((EV_KEY, code, down))

    def key(e, down):
        if e.keycode >= 8:
            send((EV_KEY, e.keycode - 8, down))
        return 'break'

    label.bind('<Motion>', pointer)
    label.bind('<ButtonPress>', lambda e: button(e, 1))
    label.bind('<ButtonRelease>', lambda e: button(e, 0))
    root.bind('<KeyPress>', lambda e: key(e, 1))
    root.bind('<KeyRelease>', lambda e: key(e, 0))
    label.focus_set()

    def refresh():
        t0 = time.time()
        try:
            png, seq = frame(a.fb, w, h)
        except OSError as e:
            sys.exit('xnu-viewer: %s' % e)
        if png is not None and seq != state['seq']:
            state['seq'] = seq
            state['img'] = tkinter.PhotoImage(data=base64.b64encode(png))
            label.configure(image=state['img'])
        root.after(max(1, int(1000 / a.fps - (time.time() - t0) * 1000)), refresh)

    refresh()
    root.mainloop()


main()
