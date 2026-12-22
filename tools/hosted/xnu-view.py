#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The hosted macOS in a window on the Linux desktop: its screen, and the keyboard and pointer while the window has them.

    xnu-view.py [--fb /var/tmp/xnu-fb.raw] [--input /var/tmp/xnu-input] [--fps 30] [--window]

The screen is xnu.ko's fb_dump file (raw BGRA, as fb2png.py reads it), read --fps times a second: xnu.ko writes it
every fb_dump_ms milliseconds, one second by default, so start it with a matching fb_dump_ms and the file where
writing it costs nothing (/dev/shm). The picture is in the display's mode, which the dump's last 16 bytes give (a
counter, odd while xnu.ko writes the rows, then the width and the height), and follows it when it changes (fb_mode,
xnu-vt --mode). Input goes where xnu-input.py's does: Linux evdev records appended to xnu.ko's
input_in, the keys by the keyboard's own codes (GTK's hardware keycode is the evdev code plus 8), the pointer as
absolute positions inside the picture.

Full screen unless --window; F11 changes it. On a desktop with workspaces the window is one more window: move it to
a workspace of its own and the desktop's shortcut for switching workspaces goes between the two systems. While the
window has the keyboard the desktop's shortcuts are the hosted system's (the Super key is its Command key), except
Super+Alt+Left and Super+Alt+Right, which give them back to the desktop: GNOME's shortcut to the next workspace.
"""
import argparse
import os
import struct
import sys

import gi
gi.require_version('Gdk', '4.0')
gi.require_version('Gtk', '4.0')
from gi.repository import Gdk, GLib, Gtk  # noqa: E402
import cairo  # noqa: E402

EV_SYN, EV_KEY, EV_REL, EV_ABS = 0, 1, 2, 3
BUTTONS = {1: 0x110, 2: 0x112, 3: 0x111}	# GDK's button numbers: left, middle, right


class View(Gtk.ApplicationWindow):
    def __init__(self, app, a):
        super().__init__(application=app, title='macOS (xnulinux)')
        self.w, self.h = 0, 0	# the display's mode, from the dump
        self.fb = open(a.fb, 'rb', buffering=0)
        self.out = open(a.input, 'ab', buffering=0)
        self.frame = None
        self.box = (0, 0, 1.0)	# where the picture is in the window: x, y, scale
        self.down = set()	# the keys and buttons held, released when the window loses the keyboard
        area = Gtk.DrawingArea(focusable=True, hexpand=True, vexpand=True)
        area.set_draw_func(self.draw)
        # the desktop's own cursor stays: the hosted system's is not in the picture xnu.ko writes
        self.set_child(area)
        self.area = area

        keys = Gtk.EventControllerKey()
        keys.connect('key-pressed', self.key, 1)
        keys.connect('key-released', self.key, 0)
        self.add_controller(keys)
        motion = Gtk.EventControllerMotion()
        motion.connect('motion', self.motion)
        area.add_controller(motion)
        click = Gtk.GestureClick(button=0)
        click.connect('pressed', self.button, 1)
        click.connect('released', self.button, 0)
        area.add_controller(click)
        scroll = Gtk.EventControllerScroll(flags=Gtk.EventControllerScrollFlags.VERTICAL)
        scroll.connect('scroll', self.scroll)
        area.add_controller(scroll)
        self.connect('notify::is-active', self.active)
        GLib.timeout_add(max(1000 // a.fps, 5), self.tick)
        if not a.window:
            self.fullscreen()

    # --- the screen
    def tick(self):
        fd = self.fb.fileno()
        size = os.fstat(fd).st_size
        if size < 16:
            return True		# no frame written yet
        seq, w, h = struct.unpack('<QII', os.pread(fd, 16, size - 16))
        if seq & 1 or not w or not h or w * h * 4 > size - 16:
            return True		# being written, or no mode yet
        data = os.pread(fd, w * h * 4, 0)
        if struct.unpack('<Q', os.pread(fd, 8, size - 16))[0] != seq:
            return True		# written over while it was read: the next tick
        if (w, h) != (self.w, self.h) or data != self.frame:
            self.w, self.h, self.frame = w, h, data
            self.area.queue_draw()
        return True

    def draw(self, area, cr, width, height):
        cr.set_source_rgb(0, 0, 0)
        cr.paint()
        if not self.frame:
            return
        scale = min(width / self.w, height / self.h)
        x, y = (width - self.w * scale) / 2, (height - self.h * scale) / 2
        self.box = (x, y, scale)
        # BGRA in memory is cairo's RGB24 on a little-endian machine (the alpha byte unused)
        surface = cairo.ImageSurface.create_for_data(bytearray(self.frame), cairo.FORMAT_RGB24, self.w, self.h, self.w * 4)
        cr.translate(x, y)
        cr.scale(scale, scale)
        cr.set_source_surface(surface, 0, 0)
        cr.get_source().set_filter(cairo.FILTER_BILINEAR)
        cr.paint()

    # --- input
    def ev(self, t, c, v):
        self.out.write(struct.pack('<HHi', t, c, v))

    def syn(self):
        self.ev(EV_SYN, 0, 0)

    def key(self, ctl, keyval, keycode, state, value):
        if value and keyval == Gdk.KEY_F11:
            self.unfullscreen() if self.is_fullscreen() else self.fullscreen()
            return True
        code = keycode - 8
        if code <= 0:
            return False
        both = Gdk.ModifierType.SUPER_MASK | Gdk.ModifierType.ALT_MASK
        if value and keyval in (Gdk.KEY_Left, Gdk.KEY_Right) and state & both == both:
            # the desktop's own way to another workspace: its shortcuts back (the next press, or this one's repeat,
            # is the desktop's), and the two keys held go up in the hosted system
            self.grab(False)
            self.release()
            return True
        (self.down.add if value else self.down.discard)(code)
        self.ev(EV_KEY, code, value)
        self.syn()
        return True

    def motion(self, ctl, px, py):
        if self.w < 2 or self.h < 2:
            return		# no picture yet: nowhere to point
        x, y, scale = self.box
        mx = min(max((px - x) / scale, 0), self.w - 1)
        my = min(max((py - y) / scale, 0), self.h - 1)
        self.ev(EV_ABS, 0, int(mx * 32767 / (self.w - 1)))
        self.ev(EV_ABS, 1, int(my * 32767 / (self.h - 1)))
        self.syn()

    def button(self, gesture, n, px, py, value):
        code = BUTTONS.get(gesture.get_current_button())
        if code is None:
            return
        self.area.grab_focus()
        self.motion(None, px, py)
        (self.down.add if value else self.down.discard)(code)
        self.ev(EV_KEY, code, value)
        self.syn()

    def scroll(self, ctl, dx, dy):
        step = int(max(-127, min(127, round(-dy))))	# XnuInput's wheel is one signed byte a report
        if step:
            self.ev(EV_REL, 8, step)
            self.syn()
        return True

    def grab(self, on):
        """The desktop's shortcuts (the Super key's among them) to this window while it has the keyboard, or back."""
        surface = self.get_surface()
        if surface is None:
            return
        if on:
            surface.inhibit_system_shortcuts(None)	# the desktop may ask once whether the window may
        else:
            surface.restore_system_shortcuts()

    def release(self):
        for code in sorted(self.down):	# keys held when the desktop takes the keyboard: the hosted system sees them go up
            self.ev(EV_KEY, code, 0)
        if self.down:
            self.syn()
        self.down.clear()

    def active(self, *_):
        self.grab(self.is_active())
        if not self.is_active():
            self.release()


def main():
    p = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    p.add_argument('--fb', default='/var/tmp/xnu-fb.raw')
    p.add_argument('--input', default='/var/tmp/xnu-input')
    p.add_argument('--fps', type=int, default=30)
    p.add_argument('--window', action='store_true')
    a = p.parse_args()
    app = Gtk.Application(application_id='org.xnulinux.view')
    app.connect('activate', lambda app: View(app, a).present())
    return app.run([sys.argv[0]])


if __name__ == '__main__':
    sys.exit(main())
