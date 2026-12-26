#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Build and run deterministic host-side unit tests for xnudrmd_virgl.c (low-RAM heap cap,
# progressive fence backoff, dma-buf guest blob import, and map/pin error paths) with ASan + UBSan.
# Requires no virglrenderer installation and performs no real sleeps.
set -euo pipefail
cd "$(dirname "$0")"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
cat > "$T/virglrenderer.h" <<'EOF'
/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef VIRGLRENDERER_H
#define VIRGLRENDERER_H
#include <stdint.h>
#define VIRGL_RENDERER_VENUS         (1 << 10)
#define VIRGL_RENDERER_RENDER_SERVER (1 << 11)
#define VIRGL_RENDERER_NO_VIRGL      (1 << 12)
#define VIRGL_RENDERER_BLOB_MEM_GUEST_VRAM 3
#define VIRGL_RENDERER_BLOB_FD_TYPE_DMABUF 1
#define VIRGL_RENDERER_BLOB_FD_TYPE_SHM    2
struct virgl_renderer_callbacks {
	int version;
	void (*write_fence)(void *cookie, uint32_t fence);
	void (*write_context_fence)(void *cookie, uint32_t ctx_id, uint32_t ring_idx, uint64_t fence_id);
};
struct virgl_renderer_resource_create_blob_args {
	uint32_t res_handle, ctx_id, blob_mem, blob_flags;
	uint64_t blob_id, size;
};
struct virgl_renderer_resource_import_blob_args {
	uint32_t res_handle, blob_mem, fd_type;
	int fd;
	uint64_t size;
};
int virgl_renderer_init(void *cookie, int flags, struct virgl_renderer_callbacks *cb);
void virgl_renderer_get_cap_set(uint32_t set, uint32_t *max_ver, uint32_t *max_size);
void virgl_renderer_fill_caps(uint32_t set, uint32_t version, void *caps);
int virgl_renderer_context_create_with_flags(uint32_t ctx_id, uint32_t ctx_flags, uint32_t nlen, const char *name);
void virgl_renderer_context_destroy(uint32_t ctx_id);
int virgl_renderer_submit_cmd(void *buffer, int ctx_id, int ndw);
int virgl_renderer_resource_create_blob(const struct virgl_renderer_resource_create_blob_args *args);
int virgl_renderer_resource_import_blob(const struct virgl_renderer_resource_import_blob_args *args);
void virgl_renderer_ctx_attach_resource(int ctx_id, int res_handle);
void virgl_renderer_ctx_detach_resource(int ctx_id, int res_handle);
void virgl_renderer_resource_unref(uint32_t res_handle);
int virgl_renderer_resource_map(uint32_t res_handle, void **map, uint64_t *out_size);
int virgl_renderer_resource_unmap(uint32_t res_handle);
int virgl_renderer_context_create_fence(uint32_t ctx_id, uint32_t flags, uint32_t ring_idx, uint64_t fence_id);
void virgl_renderer_context_poll(uint32_t ctx_id);
#endif
EOF
${CC:-cc} -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -Wall -Wextra -Wno-unused-parameter \
	-I"$T" -I.. virgl_unit.c -o "$T/virgl_unit" > "$T/build.log" 2>&1 || { head -60 "$T/build.log"; exit 1; }
[ ! -s "$T/build.log" ] || { head -60 "$T/build.log"; exit 1; }
"$T/virgl_unit"
