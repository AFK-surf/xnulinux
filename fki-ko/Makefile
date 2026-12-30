# SPDX-License-Identifier: GPL-2.0-only
obj-m += fki.o
fki-y := fki_common.o fki_hostcall.o fki_chan.o fki_shm.o
fki-$(CONFIG_ARM64) += fki_arm64.o

ifneq ($(filter 1,$(CONFIG_POCKET_ARM) $(CONFIG_XNU_NO_PAC)),)
ifneq ($(CONFIG_POCKET_ARM)$(CONFIG_XNU_NO_PAC),11)
$(error CONFIG_POCKET_ARM=1 and CONFIG_XNU_NO_PAC=1 must be set together)
endif
ccflags-y += -DCONFIG_POCKET_ARM -DCONFIG_XNU_NO_PAC -mbranch-protection=none
endif
