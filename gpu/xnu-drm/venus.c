/* SPDX-License-Identifier: GPL-2.0-only */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/virtgpu_drm.h>
#include <virglrenderer.h>

#include "venus.h"
#include "xnudrm_proto.h"

#define CLIENTS 256
#define RINGS 64
#define RESOURCES 4096
#define FENCES 4096

struct context {
	bool live;
	uint32_t rings;
	uint64_t completed[RINGS];
};

struct resource {
	uint32_t id;
	uint32_t client;
	bool open;
	uint64_t size;
	unsigned int maps;
	void *address;
	uint64_t mapped_size;
	uint64_t cache;
	uint64_t busy[RINGS];
};

struct fence {
	uint64_t serial;
	uint32_t client;
	int fd;
};

static const char *node;
static struct context contexts[CLIENTS];
static struct resource resources[RESOURCES];
static struct fence fences[FENCES];
static uint32_t next_resource;
static uint64_t next_fence;

static int get_drm_fd(void *unused)
{
	return open(node, O_RDWR | O_CLOEXEC);
}

/* Renderer callbacks run when the bridge polls the context. */
static void retire_fence(void *unused, uint32_t client, uint32_t ring, uint64_t serial)
{
	struct context *ctx = &contexts[client];
	if (serial > ctx->completed[ring])
		ctx->completed[ring] = serial;
	struct fence *f = &fences[serial % FENCES];
	if (f->serial == serial) {
		if (eventfd_write(f->fd, 1) < 0)
			perror("xnudrmd: signal Venus fence");
		close(f->fd);
		*f = (struct fence){0};
	}
}

static struct virgl_renderer_callbacks callbacks = {
	.version = VIRGL_RENDERER_CALLBACKS_VERSION,
	.get_drm_fd = get_drm_fd,
	.write_context_fence = retire_fence,
};

int venus_init(const char *render_node)
{
	uint32_t version, size;
	node = render_node;
	int err = virgl_renderer_init(&callbacks, VIRGL_RENDERER_NO_VIRGL |
		VIRGL_RENDERER_VENUS | VIRGL_RENDERER_RENDER_SERVER | VIRGL_RENDERER_THREAD_SYNC,
		&callbacks);
	if (err)
		return err < 0 ? err : -err;
	virgl_renderer_get_cap_set(VIRTGPU_DRM_CAPSET_VENUS, &version, &size);
	return size ? 0 : -ENODEV;
}

static struct resource *lookup(uint32_t client, uint32_t id)
{
	struct resource *r = &resources[id % RESOURCES];
	return id && r->id == id && r->client == client ? r : NULL;
}

static struct resource *open_resource(uint32_t client, uint32_t id)
{
	struct resource *r = lookup(client, id);
	return r && r->open ? r : NULL;
}

static struct resource *allocate_resource(uint32_t client, uint64_t size)
{
	for (unsigned int i = 0; i < RESOURCES && next_resource < INT_MAX; i++) {
		uint32_t id = ++next_resource;
		struct resource *r = &resources[id % RESOURCES];
		if (!r->id) {
			*r = (struct resource){ .id = id, .client = client, .size = size, .open = true };
			return r;
		}
	}
	return NULL;
}

static void release_resource(struct resource *r)
{
	virgl_renderer_ctx_detach_resource(r->client, r->id);
	virgl_renderer_resource_unref(r->id);
	*r = (struct resource){0};
}

static int query_param(struct drm_virtgpu_getparam *a)
{
	uint32_t value;
	switch (a->param) {
	case VIRTGPU_PARAM_3D_FEATURES:
	case VIRTGPU_PARAM_CAPSET_QUERY_FIX:
	case VIRTGPU_PARAM_RESOURCE_BLOB:
	case VIRTGPU_PARAM_HOST_VISIBLE:
	case VIRTGPU_PARAM_CONTEXT_INIT:
		value = 1;
		break;
	case VIRTGPU_PARAM_SUPPORTED_CAPSET_IDs:
		value = 1ULL << VIRTGPU_DRM_CAPSET_VENUS;
		break;
	case VIRTGPU_PARAM_CROSS_DEVICE:
	case VIRTGPU_PARAM_EXPLICIT_DEBUG_NAME:
		value = 0;
		break;
	default:
		return -EINVAL;
	}
	memcpy((void *)(uintptr_t)a->value, &value, sizeof(value));
	return 0;
}

static int query_caps(struct drm_virtgpu_get_caps *a)
{
	uint32_t version, size;
	if (a->cap_set_id != VIRTGPU_DRM_CAPSET_VENUS)
		return -EINVAL;
	virgl_renderer_get_cap_set(a->cap_set_id, &version, &size);
	if (!size || a->cap_set_ver > version || a->size < size)
		return -EINVAL;
	memset((void *)(uintptr_t)a->addr, 0, a->size);
	virgl_renderer_fill_caps(a->cap_set_id, a->cap_set_ver, (void *)(uintptr_t)a->addr);
	return 0;
}

static int create_context(uint32_t client, struct drm_virtgpu_context_init *a)
{
	static const char name[] = "xnulinux";
	const struct drm_virtgpu_context_set_param *p = (const void *)(uintptr_t)a->ctx_set_params;
	uint64_t rings = 1, capset = 0;
	if (contexts[client].live)
		return -EEXIST;
	for (uint32_t i = 0; i < a->num_params; i++) {
		switch (p[i].param) {
		case VIRTGPU_CONTEXT_PARAM_CAPSET_ID:
			capset = p[i].value;
			break;
		case VIRTGPU_CONTEXT_PARAM_NUM_RINGS:
			rings = p[i].value;
			break;
		case VIRTGPU_CONTEXT_PARAM_POLL_RINGS_MASK:
			if (p[i].value)
				return -EOPNOTSUPP;
			break;
		default:
			return -EINVAL;
		}
	}
	if (capset != VIRTGPU_DRM_CAPSET_VENUS || !rings || rings > RINGS)
		return -EINVAL;
	int err = virgl_renderer_context_create_with_flags(client, capset, sizeof(name) - 1, name);
	if (err)
		return err < 0 ? err : -err;
	contexts[client] = (struct context){ .live = true, .rings = rings };
	return 0;
}

static int submit(uint32_t client, uint64_t command, uint32_t size)
{
	if (!size || size % 4)
		return -EINVAL;
	int err = virgl_renderer_submit_cmd((void *)(uintptr_t)command, client, size / 4);
	return err > 0 ? -err : err;
}

static int create_blob(uint32_t client, struct drm_virtgpu_resource_create_blob *a)
{
	if (!a->size || a->size > SIZE_MAX - 4095 || (a->blob_flags & ~(VIRTGPU_BLOB_FLAG_USE_MAPPABLE |
	    VIRTGPU_BLOB_FLAG_USE_SHAREABLE)))
		return -EINVAL;
	if (a->blob_mem != VIRTGPU_BLOB_MEM_HOST3D)
		return -EOPNOTSUPP;
	struct resource *r = allocate_resource(client, a->size);
	if (!r)
		return -ENOSPC;
	int err;
	if (a->cmd_size && (err = submit(client, a->cmd, a->cmd_size)))
		goto fail;
	struct virgl_renderer_resource_create_blob_args args = {
		.res_handle = r->id, .ctx_id = client, .blob_mem = a->blob_mem,
		.blob_flags = a->blob_flags, .blob_id = a->blob_id, .size = a->size,
	};
	err = virgl_renderer_resource_create_blob(&args);
	if (err)
		goto fail;
	virgl_renderer_ctx_attach_resource(client, r->id);
	a->bo_handle = r->id;
	a->res_handle = r->id;
	return 0;

fail:
	*r = (struct resource){0};
	return err < 0 ? err : -err;
}

static int execute(uint32_t client, struct drm_virtgpu_execbuffer *a)
{
	const uint32_t *ids = (const void *)(uintptr_t)a->bo_handles;
	uint32_t ring = a->flags & VIRTGPU_EXECBUF_RING_IDX ? a->ring_idx : 0;
	uint64_t serial = ++next_fence;
	struct fence *f = &fences[serial % FENCES];
	int signal_fd = -1, guest_fd = -1;
	int err;
	if (ring >= contexts[client].rings ||
	    (a->flags & ~(VIRTGPU_EXECBUF_RING_IDX | VIRTGPU_EXECBUF_FENCE_FD_OUT)))
		return -EINVAL;
	for (uint32_t i = 0; i < a->num_bo_handles; i++)
		if (!open_resource(client, ids[i]))
			return -ENOENT;
	virgl_renderer_context_poll(client);
	if (a->flags & VIRTGPU_EXECBUF_FENCE_FD_OUT) {
		if (f->serial)
			return -ENOSPC;
		signal_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
		if (signal_fd < 0)
			return -errno;
		guest_fd = fcntl(signal_fd, F_DUPFD_CLOEXEC, 0);
		if (guest_fd < 0) {
			err = -errno;
			goto fail;
		}
	}
	err = submit(client, a->command, a->size);
	if (err)
		goto fail;
	if (signal_fd >= 0)
		*f = (struct fence){ serial, client, signal_fd };
	err = virgl_renderer_context_create_fence(client, 0, ring, serial);
	if (err) {
		if (signal_fd >= 0)
			*f = (struct fence){0};
		goto fail;
	}
	for (uint32_t i = 0; i < a->num_bo_handles; i++)
		open_resource(client, ids[i])->busy[ring] = serial;
	a->fence_fd = guest_fd;
	return 0;
fail:
	if (signal_fd >= 0)
		close(signal_fd);
	if (guest_fd >= 0)
		close(guest_fd);
	return err < 0 ? err : -err;
}

static int poll_context(uint32_t client, int timeout_ms)
{
	struct pollfd context = { .fd = virgl_renderer_context_get_poll_fd(client), .events = POLLIN };
	if (context.fd < 0)
		return -EIO;
	int ready = poll(&context, 1, timeout_ms);
	if (ready < 0)
		return -errno;
	if (context.revents & (POLLERR | POLLHUP | POLLNVAL))
		return -EIO;
	virgl_renderer_context_poll(client);
	return ready;
}

int venus_wait_fence(uint32_t client, int fd, int timeout_ms)
{
	struct pollfd signal = { .fd = fd, .events = POLLIN };
	int ready = poll_context(client, 0);
	if (ready < 0)
		return ready;
	if (poll(&signal, 1, 0) == 1 && (signal.revents & POLLIN))
		return 0;
	if (timeout_ms > 0) {
		ready = poll_context(client, timeout_ms);
		if (ready < 0)
			return ready;
		if (poll(&signal, 1, 0) == 1 && (signal.revents & POLLIN))
			return 0;
	}
	return -XNUDRM_ETIME;
}

static bool busy(const struct resource *r, const struct context *ctx)
{
	for (uint32_t ring = 0; ring < ctx->rings; ring++)
		if (r->busy[ring] > ctx->completed[ring])
			return true;
	return false;
}

static int wait_resource(uint32_t client, struct drm_virtgpu_3d_wait *a)
{
	struct resource *r = open_resource(client, a->handle);
	if (!r)
		return -ENOENT;
	virgl_renderer_context_poll(client);
	if (!busy(r, &contexts[client]))
		return 0;
	if (a->flags & VIRTGPU_WAIT_NOWAIT)
		return -EBUSY;
	int ready = poll_context(client, 50);
	if (ready < 0)
		return ready;
	return busy(r, &contexts[client]) ? -EBUSY : 0;
}

int venus_ioctl(uint32_t client, unsigned long request, void *argument)
{
	switch (request) {
	case DRM_IOCTL_VIRTGPU_GETPARAM:
		return query_param(argument);
	case DRM_IOCTL_VIRTGPU_GET_CAPS:
		return query_caps(argument);
	case DRM_IOCTL_VIRTGPU_CONTEXT_INIT:
		return create_context(client, argument);
	}
	if (!contexts[client].live)
		return -EINVAL;
	switch (request) {
	case DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB:
		return create_blob(client, argument);
	case DRM_IOCTL_VIRTGPU_EXECBUFFER:
		return execute(client, argument);
	case DRM_IOCTL_VIRTGPU_WAIT:
		return wait_resource(client, argument);
	case DRM_IOCTL_VIRTGPU_RESOURCE_INFO: {
		struct drm_virtgpu_resource_info *a = argument;
		struct resource *r = open_resource(client, a->bo_handle);
		if (!r)
			return -ENOENT;
		a->res_handle = r->id;
		a->size = r->size;
		a->blob_mem = VIRTGPU_BLOB_MEM_HOST3D;
		return 0;
	}
	case DRM_IOCTL_GEM_CLOSE: {
		struct drm_gem_close *a = argument;
		struct resource *r = open_resource(client, a->handle);
		if (!r)
			return -ENOENT;
		r->open = false;
		if (!r->maps)
			release_resource(r);
		return 0;
	}
	default:
		return -ENOTTY;
	}
}

int venus_map(uint32_t client, uint32_t handle, size_t size, void **address, uint64_t *cache)
{
	struct resource *r = open_resource(client, handle);
	if (!r || size > ((r->size + 4095) & ~UINT64_C(4095)))
		return -EINVAL;
	if (!r->maps) {
		uint32_t mode;
		int err = virgl_renderer_resource_get_map_info(handle, &mode);
		if (err)
			return err < 0 ? err : -err;
		switch (mode & VIRGL_RENDERER_MAP_CACHE_MASK) {
		case VIRGL_RENDERER_MAP_CACHE_CACHED: r->cache = XNUDRM_CACHE_CACHED; break;
		case VIRGL_RENDERER_MAP_CACHE_UNCACHED: r->cache = XNUDRM_CACHE_UNCACHED; break;
		case VIRGL_RENDERER_MAP_CACHE_WC: r->cache = XNUDRM_CACHE_WC; break;
		default: return -EOPNOTSUPP;
		}
		err = virgl_renderer_resource_map(handle, &r->address, &r->mapped_size);
		if (err)
			return err < 0 ? err : -err;
	}
	r->maps++;
	/* mmap covers the whole last page even when the blob ends within it. */
	if (r->mapped_size > UINT64_MAX - 4095 ||
	    ((r->mapped_size + 4095) & ~UINT64_C(4095)) < size) {
		venus_unmap(client, handle);
		return -EIO;
	}
	*address = r->address;
	*cache = r->cache;
	return 0;
}

void venus_unmap(uint32_t client, uint32_t handle)
{
	struct resource *r = lookup(client, handle);
	if (!r || !r->maps || --r->maps)
		return;
	virgl_renderer_resource_unmap(r->id);
	if (!r->open)
		release_resource(r);
}

void venus_drop_client(uint32_t client)
{
	if (!contexts[client].live)
		return;
	for (unsigned int i = 0; i < RESOURCES; i++) {
		struct resource *r = &resources[i];
		if (r->client != client)
			continue;
		if (r->maps)
			virgl_renderer_resource_unmap(r->id);
		release_resource(r);
	}
	virgl_renderer_context_destroy(client);
	for (unsigned int i = 0; i < FENCES; i++) {
		if (fences[i].client == client) {
			close(fences[i].fd);
			fences[i] = (struct fence){0};
		}
	}
	contexts[client] = (struct context){0};
}
