// SPDX-License-Identifier: GPL-2.0-or-later
// Server-side Linux telemetry & interop ABI exported by libxnu_m2v.so.
// Kept separate from xnu_m2v.h so the 166 macOS Metal plugin C ABI functions stay unchanged.
#ifndef XNU_M2V_SERVER_H
#define XNU_M2V_SERVER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xnu_m2v.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Xm2vShaderCacheStats {
    uint64_t hits;
    uint64_t misses;
    uint64_t function_hits;
    uint64_t function_misses;
    uint64_t render_pipeline_hits;
    uint64_t render_pipeline_misses;
    uint64_t writes;
    uint64_t evictions;
    uint64_t driver_loads;
} Xm2vShaderCacheStats;

bool xm2v_device_shader_cache_stats(const Xm2vDevice *dev, Xm2vShaderCacheStats *out);

#ifdef __cplusplus
}
#endif

#endif /* XNU_M2V_SERVER_H */
