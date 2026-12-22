// SPDX-License-Identifier: GPL-2.0-only
/* PID 1 of run-iface.sh's guest: fki.ko, then fki-ko/test/iface's module once per group (GROUPS), then power off. */
#include "sys.h"

void _start(void)
{
	static const char *groups[] = { GROUPS, 0 };
	long r;

	init_console();
	r = load("/fki.ko", "");
	report("fki.ko", r);
	for (int i = 0; groups[i] && r == 0; i++)
		report(groups[i], load("/ifacetest.ko", groups[i]));	/* the test module never stays loaded */
	power_off();
}
