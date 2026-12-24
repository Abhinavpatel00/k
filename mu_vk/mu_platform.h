/*
 * mu_platform.h -- thin window/surface seam for mu_vk (Linux/Windows desktop).
 *
 * Keeps mu_vk.h platform-free and headless-capable. Default backend is GLFW
 * (mu_platform_glfw.c); swap the .c TU for Win32/Wayland/SDL without changing apps.
 * Naming follows external/mu_lib/AGENTS.md (init_xxx / shutdown_xxx on caller-owned structs).
 */
#ifndef MU_PLATFORM_H
#define MU_PLATFORM_H

#include "mu_vk.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct PlatformDesc {
    const char *title;
    uint32_t    width;
    uint32_t    height;
    bool        resizable;
} PlatformDesc;

typedef struct Platform {
    void         *window;      /* backend handle (GLFWwindow* for GLFW backend) */
    Ctx          *ctx;         /* bound by init_ctx_platform for auto resize */
    MuInputState  input;       /* updated every poll_platform */
    uint32_t      width;       /* live framebuffer width in pixels */
    uint32_t      height;      /* live framebuffer height in pixels */
    bool          should_close;
    bool          resized;     /* cleared on poll_platform */
} Platform;

bool      init_platform(Platform *p, const PlatformDesc *desc);
void      shutdown_platform(Platform *p);
bool      poll_platform(Platform *p); /* false once window should close */

/* Wires required surface extensions, create_surface callback, MU_VK_EXT_SWAPCHAIN,
 * and automatic swapchain_resize on framebuffer resize. Leaves init_ctx intact. */
GpuStatus init_ctx_platform(Ctx *c, Platform *p, const CtxDesc *desc);

/* Low-level hooks for apps that prefer calling init_ctx directly. */
const char *const *platform_instance_extensions(const Platform *p, uint32_t *out_count);
bool               platform_create_surface(const Ctx *c, void *user, VkSurfaceKHR *out_surface);

#ifdef __cplusplus
}
#endif

#endif /* MU_PLATFORM_H */
