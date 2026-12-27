/*
 * mu_platform_headless.c -- Linux Vulkan / lavapipe offscreen test backend.
 *
 * Implements mu_platform_mobile.h with zero windowing dependency for fast host
 * verification and CI. Note: host/lavapipe tests do not establish Android
 * hardware correctness or TBDR performance.
 */
#include "mu_platform_mobile.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool init_platform(Platform *p, const PlatformDesc *desc)
{
    if (!p || !desc) return false;
    memset(p, 0, sizeof(*p));
    mu_input_init(&p->input);
    p->width      = desc->width  ? desc->width  : 256u;
    p->height     = desc->height ? desc->height : 256u;
    p->files_dir  = desc->files_dir  ? desc->files_dir  : "/tmp";
    p->asset_root = desc->asset_root ? desc->asset_root : ".";
    return true;
}

void shutdown_platform(Platform *p)
{
    if (!p) return;
    memset(p, 0, sizeof(*p));
}

bool poll_platform(Platform *p)
{
    if (!p) return false;
    p->resized    = false;
    p->resumed    = false;
    p->save_state = false;
    return !p->should_close;
}

const char *const *platform_instance_extensions(const Platform *p, uint32_t *out_count)
{
    (void)p;
    if (out_count) *out_count = 0u;
    return NULL;
}

GpuStatus init_ctx_platform(Ctx *c, Platform *p, const CtxDesc *desc)
{
    if (!c || !p) return GPU_ERR_ARGS;
    CtxDesc d = desc ? *desc : (CtxDesc){ 0 };
    uint32_t ext_count = 0u;
    const char *const *exts = platform_instance_extensions(p, &ext_count);
    if (!d.instance_exts && ext_count > 0u) {
        d.instance_exts = exts;
        d.instance_ext_count = ext_count;
    }
    GpuStatus st = init_ctx(c, &d);
    if (st == GPU_OK) p->ctx = c;
    return st;
}

bool platform_asset_read(const Platform *p, const char *path,
                         void **out_data, size_t *out_bytes)
{
    if (!path || !out_data || !out_bytes) return false;
    *out_data = NULL;
    *out_bytes = 0u;

    char full[1024];
    if (p && p->asset_root && path[0] != '/')
        snprintf(full, sizeof(full), "%s/%s", p->asset_root, path);
    else
        snprintf(full, sizeof(full), "%s", path);

    FILE *fp = fopen(full, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0) { fclose(fp); return false; }

    void *buf = MU_MALLOC((size_t)sz);
    if (!buf) { fclose(fp); return false; }
    size_t got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) { MU_FREE(buf); return false; }

    *out_data = buf;
    *out_bytes = (size_t)sz;
    return true;
}

void platform_asset_free(void *data)
{
    MU_FREE(data);
}

const char *platform_files_dir(const Platform *p)
{
    return (p && p->files_dir) ? p->files_dir : "/tmp";
}
