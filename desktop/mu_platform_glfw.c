/*
 * mu_platform_glfw.c -- GLFW desktop backend for mu_platform.h (Linux + Windows).
 * Wires window, Vulkan surface, framebuffer resize, and MuInputState callbacks.
 */

#include "mu_platform.h"

#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <stdio.h>
#include <string.h>

/* Declare directly to avoid pulling conflicting Vulkan headers or -lvulkan. */
VkResult glfwCreateWindowSurface(VkInstance instance, GLFWwindow *window,
                                 const VkAllocationCallbacks *allocator,
                                 VkSurfaceKHR *surface);

static const uint32_t kDefaultWidth  = 1280u;
static const uint32_t kDefaultHeight = 720u;
static const uint32_t kMaxMergedExts = 64u;

static uint64_t platform_now_ns(void) {
    return (uint64_t)(glfwGetTime() * 1e9);
}

static MuKey map_glfw_key(int key) {
    if (key >= GLFW_KEY_A && key <= GLFW_KEY_Z) return (MuKey)(MU_KEY_A + (key - GLFW_KEY_A));
    if (key >= GLFW_KEY_0 && key <= GLFW_KEY_9) return (MuKey)(MU_KEY_0 + (key - GLFW_KEY_0));
    if (key >= GLFW_KEY_F1 && key <= GLFW_KEY_F12) return (MuKey)(MU_KEY_F1 + (key - GLFW_KEY_F1));
    switch (key) {
        case GLFW_KEY_ESCAPE:        return MU_KEY_ESCAPE;
        case GLFW_KEY_SPACE:         return MU_KEY_SPACE;
        case GLFW_KEY_TAB:           return MU_KEY_TAB;
        case GLFW_KEY_ENTER:         return MU_KEY_ENTER;
        case GLFW_KEY_BACKSPACE:     return MU_KEY_BACKSPACE;
        case GLFW_KEY_DELETE:        return MU_KEY_DELETE;
        case GLFW_KEY_INSERT:        return MU_KEY_INSERT;
        case GLFW_KEY_HOME:          return MU_KEY_HOME;
        case GLFW_KEY_END:           return MU_KEY_END;
        case GLFW_KEY_PAGE_UP:       return MU_KEY_PAGE_UP;
        case GLFW_KEY_PAGE_DOWN:     return MU_KEY_PAGE_DOWN;
        case GLFW_KEY_LEFT:          return MU_KEY_LEFT;
        case GLFW_KEY_RIGHT:         return MU_KEY_RIGHT;
        case GLFW_KEY_UP:            return MU_KEY_UP;
        case GLFW_KEY_DOWN:          return MU_KEY_DOWN;
        case GLFW_KEY_LEFT_SHIFT:    return MU_KEY_LEFT_SHIFT;
        case GLFW_KEY_RIGHT_SHIFT:   return MU_KEY_RIGHT_SHIFT;
        case GLFW_KEY_LEFT_CONTROL:  return MU_KEY_LEFT_CTRL;
        case GLFW_KEY_RIGHT_CONTROL: return MU_KEY_RIGHT_CTRL;
        case GLFW_KEY_LEFT_ALT:      return MU_KEY_LEFT_ALT;
        case GLFW_KEY_RIGHT_ALT:     return MU_KEY_RIGHT_ALT;
        case GLFW_KEY_MINUS:         return MU_KEY_MINUS;
        case GLFW_KEY_EQUAL:         return MU_KEY_EQUAL;
        case GLFW_KEY_LEFT_BRACKET:  return MU_KEY_LEFT_BRACKET;
        case GLFW_KEY_RIGHT_BRACKET: return MU_KEY_RIGHT_BRACKET;
        case GLFW_KEY_COMMA:         return MU_KEY_COMMA;
        case GLFW_KEY_PERIOD:        return MU_KEY_PERIOD;
        case GLFW_KEY_SLASH:         return MU_KEY_SLASH;
        case GLFW_KEY_SEMICOLON:     return MU_KEY_SEMICOLON;
        case GLFW_KEY_APOSTROPHE:    return MU_KEY_APOSTROPHE;
        case GLFW_KEY_BACKSLASH:     return MU_KEY_BACKSLASH;
        case GLFW_KEY_GRAVE_ACCENT:  return MU_KEY_GRAVE;
        default:                     return MU_KEY_UNKNOWN;
    }
}

static void on_framebuffer_resize(GLFWwindow *win, int width, int height) {
    Platform *p = (Platform *)glfwGetWindowUserPointer(win);
    if (!p) return;
    p->width   = (uint32_t)(width > 0 ? width : 0);
    p->height  = (uint32_t)(height > 0 ? height : 0);
    p->resized = true;
    if (p->ctx) {
        swapchain_resize(p->ctx, p->width, p->height);
    }
}

static void on_key(GLFWwindow *win, int key, int scancode, int action, int mods) {
    (void)scancode;
    (void)mods;
    if (action == GLFW_REPEAT) return;
    Platform *p = (Platform *)glfwGetWindowUserPointer(win);
    if (!p) return;
    MuKey mk = map_glfw_key(key);
    if (mk == MU_KEY_UNKNOWN) return;
    mu_input_push_control(&p->input, (uint32_t)mk, action == GLFW_PRESS, platform_now_ns());
}

static void on_mouse_button(GLFWwindow *win, int button, int action, int mods) {
    (void)mods;
    if (button < 0 || button >= (int)MU_MOUSE_COUNT) return;
    Platform *p = (Platform *)glfwGetWindowUserPointer(win);
    if (!p) return;
    mu_input_push_control(&p->input, MU_INPUT_MOUSE_SLOT_OF((uint32_t)button),
                          action == GLFW_PRESS, platform_now_ns());
}

static void on_cursor_pos(GLFWwindow *win, double xpos, double ypos) {
    Platform *p = (Platform *)glfwGetWindowUserPointer(win);
    if (!p) return;
    mu_input_mouse_pos(&p->input, (float)xpos, (float)ypos);
}

static void on_scroll(GLFWwindow *win, double xoff, double yoff) {
    Platform *p = (Platform *)glfwGetWindowUserPointer(win);
    if (!p) return;
    mu_input_wheel_add(&p->input, (float)xoff, (float)yoff);
}

static void on_focus(GLFWwindow *win, int focused) {
    Platform *p = (Platform *)glfwGetWindowUserPointer(win);
    if (!p || focused) return;
    mu_input_focus_lost(&p->input);
}

bool init_platform(Platform *p, const PlatformDesc *desc) {
    MU_ASSERT(p && desc);
    memset(p, 0, sizeof(*p));

    if (!glfwInit()) {
        fprintf(stderr, "[mu_platform] glfwInit failed\n");
        return false;
    }

    uint32_t w = desc->width ? desc->width : kDefaultWidth;
    uint32_t h = desc->height ? desc->height : kDefaultHeight;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_RESIZABLE, desc->resizable ? GLFW_TRUE : GLFW_FALSE);

    GLFWwindow *win = glfwCreateWindow((int)w, (int)h,
                                       desc->title ? desc->title : "mu_vk",
                                       NULL, NULL);
    if (!win) {
        fprintf(stderr, "[mu_platform] glfwCreateWindow failed\n");
        glfwTerminate();
        return false;
    }

    int fbw = 0, fbh = 0;
    glfwGetFramebufferSize(win, &fbw, &fbh);
    p->window = win;
    p->width  = (uint32_t)(fbw > 0 ? fbw : (int)w);
    p->height = (uint32_t)(fbh > 0 ? fbh : (int)h);

    mu_input_init(&p->input);
    mu_input_key_map_identity(&p->input);

    double mx = 0.0, my = 0.0;
    glfwGetCursorPos(win, &mx, &my);
    mu_input_mouse_warp(&p->input, (float)mx, (float)my);

    glfwSetWindowUserPointer(win, p);
    glfwSetFramebufferSizeCallback(win, on_framebuffer_resize);
    glfwSetKeyCallback(win, on_key);
    glfwSetMouseButtonCallback(win, on_mouse_button);
    glfwSetCursorPosCallback(win, on_cursor_pos);
    glfwSetScrollCallback(win, on_scroll);
    glfwSetWindowFocusCallback(win, on_focus);
    return true;
}

void shutdown_platform(Platform *p) {
    if (!p || !p->window) return;
    glfwDestroyWindow((GLFWwindow *)p->window);
    p->window = NULL;
    p->ctx    = NULL;
    glfwTerminate();
}

bool poll_platform(Platform *p) {
    MU_ASSERT(p);
    p->resized = false;
    if (!p->window) return false;
    glfwPollEvents();
    mu_input_frame_begin(&p->input, platform_now_ns());
    p->should_close = glfwWindowShouldClose((GLFWwindow *)p->window) != 0;
    return !p->should_close;
}

const char *const *platform_instance_extensions(const Platform *p, uint32_t *out_count) {
    (void)p;
    MU_ASSERT(out_count);
    return glfwGetRequiredInstanceExtensions(out_count);
}

bool platform_create_surface(const Ctx *c, void *user, VkSurfaceKHR *out_surface) {
    Platform *p = (Platform *)user;
    if (!c || !p || !p->window || !out_surface) return false;
    return glfwCreateWindowSurface(c->instance.instance, (GLFWwindow *)p->window,
                                   NULL, out_surface) == VK_SUCCESS;
}

GpuStatus init_ctx_platform(Ctx *c, Platform *p, const CtxDesc *desc) {
    MU_ASSERT(c && p && desc);

    uint32_t plat_ext_count = 0u;
    const char *const *plat_exts = platform_instance_extensions(p, &plat_ext_count);

    const char *merged[kMaxMergedExts];
    uint32_t count = 0u;
    for (uint32_t i = 0; i < plat_ext_count && count < kMaxMergedExts; ++i) {
        merged[count++] = plat_exts[i];
    }
    for (uint32_t i = 0; i < desc->num_instance_extensions && count < kMaxMergedExts; ++i) {
        merged[count++] = desc->instance_extensions[i];
    }

    CtxDesc wired = *desc;
    wired.want_ext_bits           |= MU_VK_EXT_SWAPCHAIN;
    wired.instance_extensions      = merged;
    wired.num_instance_extensions  = count;
    wired.create_surface           = platform_create_surface;
    wired.surface_user             = p;

    GpuStatus st = init_ctx(c, &wired);
    if (st == STATUS_OK) {
        p->ctx = c;
    }
    return st;
}
