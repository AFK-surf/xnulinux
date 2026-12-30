# SPDX-License-Identifier: GPL-2.0-only
# The Linux end (xnudrmd); the macOS ends are kexts/XnuDrm and darwin/ (libxnudrm, built with Mesa).
# With libvirglrenderer installed (pkg-config), xnudrmd also serves a render node that is not virtio-gpu.
CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter
PKG_CONFIG ?= pkg-config
# Distros such as Arch and Fedora omit /usr/local/lib{,64}/pkgconfig from pkg-config's default search path; skip the
# host fallback when cross-compiling (PKG_CONFIG_LIBDIR or PKG_CONFIG_SYSROOT_DIR is set).
PKG_CONFIG_LOCAL ?= /usr/local/lib/pkgconfig:/usr/local/lib64/pkgconfig
ifeq ($(PKG_CONFIG_LIBDIR)$(PKG_CONFIG_SYSROOT_DIR),)
PKG_CONFIG_ENV = PKG_CONFIG_PATH="$(if $(PKG_CONFIG_PATH),$(PKG_CONFIG_PATH):,)$(PKG_CONFIG_LOCAL)"
endif
VIRGL ?= $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --exists virglrenderer && echo 1)
SRC = xnudrmd.c
ifeq ($(VIRGL),1)
SRC += xnudrmd_virgl.c
VIRGL_CFLAGS := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --cflags virglrenderer)
VIRGL_LIBS := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --libs virglrenderer)
VIRGL_LIBDIR := $(shell $(PKG_CONFIG_ENV) $(PKG_CONFIG) --variable=libdir virglrenderer)
# pkgconf prepends PKG_CONFIG_SYSROOT_DIR to --variable=libdir; strip it so rpath stays a target runtime path.
SYSROOT_STRIP := $(patsubst %/,%,$(PKG_CONFIG_SYSROOT_DIR))
VIRGL_RPATH := $(if $(SYSROOT_STRIP),$(patsubst $(SYSROOT_STRIP)/%,/%,$(VIRGL_LIBDIR)),$(VIRGL_LIBDIR))
# (override: these are needed to compile xnudrmd_virgl.c at all, also when CFLAGS comes from the command line)
override CFLAGS += -DXNUDRM_VIRGL $(VIRGL_CFLAGS)
LDLIBS += $(VIRGL_LIBS)
ifneq ($(VIRGL_RPATH),)
# Keep runtime resolution aligned with the libdir linked against (Arch/Fedora omit /usr/local/lib{,64} from ld.so).
LDLIBS += -Wl,-rpath,$(VIRGL_RPATH)
endif
endif
xnudrmd: $(SRC) xnudrm_proto.h xnudrmd.h .virgl
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDLIBS)
# with or without the backend (and which virglrenderer it resolves to) is part of what xnudrmd is made from: installing
# or switching virglrenderer builds xnudrmd again, where make saw nothing newer than it
VIRGL_STAMP = $(VIRGL)|$(VIRGL_CFLAGS)|$(VIRGL_LIBS)|$(VIRGL_RPATH)
.virgl: FORCE
	@printf '%s\n' '$(VIRGL_STAMP)' | cmp -s - $@ || printf '%s\n' '$(VIRGL_STAMP)' > $@
FORCE:
# xnudrmd with the backend, as a Venus client meets it, on the host's Vulkan drivers (no fki, no hosted system)
ifeq ($(VIRGL),1)
test-virgl: test/virgl.c $(SRC) xnudrm_proto.h xnudrmd.h
	$(CC) $(CFLAGS) -I. -o test/virgl test/virgl.c xnudrmd_virgl.c $(LDLIBS)
	test/virgl
else
test-virgl:
	@echo "xnudrmd's virglrenderer backend: NOT TESTED: no virglrenderer to build it with (pkg-config virglrenderer)"
endif
clean:
	rm -f xnudrmd test/virgl .virgl
