# SPDX-License-Identifier: GPL-2.0-only
CFLAGS ?= -O2

xnu-sound-play: xnu-sound-play.c xnu-sound.h
	$(CC) -Wall -Wextra -Werror $(CFLAGS) -o $@ xnu-sound-play.c

clean:
	rm -f xnu-sound-play
