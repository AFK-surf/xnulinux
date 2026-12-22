# SPDX-License-Identifier: GPL-2.0-only
CFLAGS ?= -O2

xnu-usb: xnu-usb.c
	$(CC) -Wall -Wextra -Werror $(CFLAGS) -o $@ xnu-usb.c

clean:
	rm -f xnu-usb
