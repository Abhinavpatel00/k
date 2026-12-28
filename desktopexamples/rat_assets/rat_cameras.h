#ifndef RAT_CAMERAS_H
#define RAT_CAMERAS_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef RAT_PI
#define RAT_PI 3.14159265358979323846f
#endif

/* ============================================================================
 * Vec3 math
 * ============================================================================ */

typedef struct RatVec3 {
    float x;
    float y;
    float z;
} RatVec3;

static inline RatVec3 v3_make(float x, float y, float z) {
    RatVec3 r = { x, y, z };
    return r;
}

static inline RatVec3 v3_add(RatVec3 a, RatVec3 b) {
    RatVec3 r = { a.x + b.x, a.y + b.y, a.z + b.z };
    return r;
}

static inline RatVec3 v3_sub(RatVec3 a, RatVec3 b) {
    RatVec3 r = { a.x - b.x, a.y - b.y, a.z - b.z };
    return r;
}

static inline RatVec3 v3_scale(RatVec3 a, float s) {
    RatVec3 r = { a.x * s, a.y * s, a.z * s };
    return r;
}

static inline float v3_dot(RatVec3 a, RatVec3 b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline RatVec3 v3_cross(RatVec3 a, RatVec3 b) {
    RatVec3 r = {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x
    };
    return r;
}

static inline float v3_len(RatVec3 a) {
    return sqrtf(v3_dot(a, a));
}

static inline RatVec3 v3_norm(RatVec3 a) {
    float l = v3_len(a);
    if (l > 1e-8f) {
        float inv = 1.0f / l;
        return v3_scale(a, inv);
    }
    return v3_make(0.0f, 0.0f, 0.0f);
}

static inline RatVec3 v3_lerp(RatVec3 a, RatVec3 b, float t) {
    RatVec3 r = {
        a.x + (b.x - a.x) * t,
        a.y + (b.y - a.y) * t,
        a.z + (b.z - a.z) * t
    };
    return r;
}

/* ============================================================================
 * Scalar helpers
 * ============================================================================ */

static inline float rat_clampf(float v, float lo, float hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static inline float rat_lerpf(float a, float b, float t) {
    return a + (b - a) * t;
}

static inline float rat_wrap_angle(float a) {
    while (a > RAT_PI) a -= 2.0f * RAT_PI;
    while (a < -RAT_PI) a += 2.0f * RAT_PI;
    return a;
}

static inline float rat_smoothstep(float t) {
    t = rat_clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/* ============================================================================
 * Mat4 math (column-major float[16], matching Vulkan / Slang column-major)
 * Element (row r, col c) is at index c * 4 + r.
 * ============================================================================ */

static inline void rat_mat4_identity(float out[16]) {
    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    out[0] = 1.0f;
    out[5] = 1.0f;
    out[10] = 1.0f;
    out[15] = 1.0f;
}

static inline void rat_mat4_mul(float out[16], const float a[16], const float b[16]) {
    float tmp[16];
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            tmp[c * 4 + r] =
                a[0 * 4 + r] * b[c * 4 + 0] +
                a[1 * 4 + r] * b[c * 4 + 1] +
                a[2 * 4 + r] * b[c * 4 + 2] +
                a[3 * 4 + r] * b[c * 4 + 3];
        }
    }
    for (int i = 0; i < 16; ++i) out[i] = tmp[i];
}

static inline void rat_mat4_mul_vec4(const float m[16], const float v[4], float out[4]) {
    float x = m[0] * v[0] + m[4] * v[1] + m[8]  * v[2] + m[12] * v[3];
    float y = m[1] * v[0] + m[5] * v[1] + m[9]  * v[2] + m[13] * v[3];
    float z = m[2] * v[0] + m[6] * v[1] + m[10] * v[2] + m[14] * v[3];
    float w = m[3] * v[0] + m[7] * v[1] + m[11] * v[2] + m[15] * v[3];
    out[0] = x;
    out[1] = y;
    out[2] = z;
    out[3] = w;
}

/* M = T(pos) * Ry(yaw) * Rx(pitch) * Rz(roll) * S(scale)
 * Right-handed Y-up: yaw=0 faces +Z, yaw=+pi/2 faces +X.
 * Forward = (sin(yaw), 0, cos(yaw)). */
static inline void rat_mat4_trs(
    float out[16],
    RatVec3 pos,
    float yaw_rad,
    float pitch_rad,
    float roll_rad,
    RatVec3 scale
) {
    float cy = cosf(yaw_rad),   sy = sinf(yaw_rad);
    float cp = cosf(pitch_rad), sp = sinf(pitch_rad);
    float cr = cosf(roll_rad),  sr = sinf(roll_rad);

    float ry[16], rx[16], rz[16], r[16];
    rat_mat4_identity(ry);
    ry[0]  =  cy; ry[8]  = sy;
    ry[2]  = -sy; ry[10] = cy;

    rat_mat4_identity(rx);
    rx[5] = cp; rx[9]  = -sp;
    rx[6] = sp; rx[10] =  cp;

    rat_mat4_identity(rz);
    rz[0] = cr; rz[4] = -sr;
    rz[1] = sr; rz[5] =  cr;

    rat_mat4_mul(r, ry, rx);
    rat_mat4_mul(r, r, rz);

    /* Apply local scale to rotation columns */
    out[0]  = r[0] * scale.x; out[1]  = r[1] * scale.x; out[2]  = r[2] * scale.x; out[3]  = 0.0f;
    out[4]  = r[4] * scale.y; out[5]  = r[5] * scale.y; out[6]  = r[6] * scale.y; out[7]  = 0.0f;
    out[8]  = r[8] * scale.z; out[9]  = r[9] * scale.z; out[10] = r[10] * scale.z; out[11] = 0.0f;
    out[12] = pos.x;          out[13] = pos.y;          out[14] = pos.z;          out[15] = 1.0f;
}

/* Right-handed look-at view matrix (camera looks down -Z in view space). */
static inline void rat_mat4_look_at(float out[16], RatVec3 eye, RatVec3 target, RatVec3 up) {
    RatVec3 f = v3_sub(target, eye);
    if (v3_len(f) < 1e-6f) {
        f = v3_make(0.0f, 0.0f, -1.0f);
    } else {
        f = v3_norm(f);
    }

    RatVec3 s = v3_cross(f, up);
    if (v3_len(s) < 1e-6f) {
        RatVec3 alt_up = (fabsf(f.z) < 0.9f) ? v3_make(0.0f, 0.0f, 1.0f) : v3_make(1.0f, 0.0f, 0.0f);
        s = v3_cross(f, alt_up);
    }
    s = v3_norm(s);
    RatVec3 u = v3_cross(s, f);

    out[0]  =  s.x; out[4]  =  s.y; out[8]  =  s.z; out[12] = -v3_dot(s, eye);
    out[1]  =  u.x; out[5]  =  u.y; out[9]  =  u.z; out[13] = -v3_dot(u, eye);
    out[2]  = -f.x; out[6]  = -f.y; out[10] = -f.z; out[14] =  v3_dot(f, eye);
    out[3]  = 0.0f; out[7]  = 0.0f; out[11] = 0.0f; out[15] = 1.0f;
}

/* Reverse-Z perspective projection for Vulkan clip Z in [0, 1], clip +Y UP.
 * Maps view-space z = -z_near -> NDC z = 1.0, z = -z_far -> NDC z = 0.0.
 * Does NOT negate out[5] because negative viewport height flips Y to +Y up. */
static inline void rat_mat4_perspective_rz(
    float out[16],
    float fov_y_rad,
    float aspect,
    float z_near,
    float z_far
) {
    float f = 1.0f / tanf(fov_y_rad * 0.5f);
    float inv_aspect = (aspect > 1e-6f) ? (1.0f / aspect) : 1.0f;
    float denom = z_far - z_near;
    if (fabsf(denom) < 1e-6f) denom = 1e-6f;

    for (int i = 0; i < 16; ++i) out[i] = 0.0f;
    out[0]  = f * inv_aspect;
    out[5]  = f;
    out[10] = z_near / denom;
    out[11] = -1.0f;
    out[14] = (z_far * z_near) / denom;
}

/* Robust general 4x4 cofactor inverse. Safe when out == m. */
static inline bool rat_mat4_invert(float out[16], const float m[16]) {
    float inv[16];

    inv[0] = m[5]  * m[10] * m[15] -
             m[5]  * m[11] * m[14] -
             m[9]  * m[6]  * m[15] +
             m[9]  * m[7]  * m[14] +
             m[13] * m[6]  * m[11] -
             m[13] * m[7]  * m[10];

    inv[4] = -m[4]  * m[10] * m[15] +
              m[4]  * m[11] * m[14] +
              m[8]  * m[6]  * m[15] -
              m[8]  * m[7]  * m[14] -
              m[12] * m[6]  * m[11] +
              m[12] * m[7]  * m[10];

    inv[8] = m[4]  * m[9] * m[15] -
             m[4]  * m[11] * m[13] -
             m[8]  * m[5] * m[15] +
             m[8]  * m[7] * m[13] +
             m[12] * m[5] * m[11] -
             m[12] * m[7] * m[9];

    inv[12] = -m[4]  * m[9] * m[14] +
               m[4]  * m[10] * m[13] +
               m[8]  * m[5] * m[14] -
               m[8]  * m[6] * m[13] -
               m[12] * m[5] * m[10] +
               m[12] * m[6] * m[9];

    inv[1] = -m[1]  * m[10] * m[15] +
              m[1]  * m[11] * m[14] +
              m[9]  * m[2]  * m[15] -
              m[9]  * m[3]  * m[14] -
              m[13] * m[2]  * m[11] +
              m[13] * m[3]  * m[10];

    inv[5] = m[0]  * m[10] * m[15] -
             m[0]  * m[11] * m[14] -
             m[8]  * m[2]  * m[15] +
             m[8]  * m[3]  * m[14] +
             m[12] * m[2]  * m[11] -
             m[12] * m[3]  * m[10];

    inv[9] = -m[0]  * m[9] * m[15] +
              m[0]  * m[11] * m[13] +
              m[8]  * m[1] * m[15] -
              m[8]  * m[3] * m[13] -
              m[12] * m[1] * m[11] +
              m[12] * m[3] * m[9];

    inv[13] = m[0]  * m[9] * m[14] -
              m[0]  * m[10] * m[13] -
              m[8]  * m[1] * m[14] +
              m[8]  * m[2] * m[13] +
              m[12] * m[1] * m[10] -
              m[12] * m[2] * m[9];

    inv[2] = m[1]  * m[6] * m[15] -
             m[1]  * m[7] * m[14] -
             m[5]  * m[2] * m[15] +
             m[5]  * m[3] * m[14] +
             m[13] * m[2] * m[7] -
             m[13] * m[3] * m[6];

    inv[6] = -m[0]  * m[6] * m[15] +
              m[0]  * m[7] * m[14] +
              m[4]  * m[2] * m[15] -
              m[4]  * m[3] * m[14] -
              m[12] * m[2] * m[7] +
              m[12] * m[3] * m[6];

    inv[10] = m[0]  * m[5] * m[15] -
              m[0]  * m[7] * m[13] -
              m[4]  * m[1] * m[15] +
              m[4]  * m[3] * m[13] +
              m[12] * m[1] * m[7] -
              m[12] * m[3] * m[5];

    inv[14] = -m[0]  * m[5] * m[14] +
               m[0]  * m[6] * m[13] +
               m[4]  * m[1] * m[14] -
               m[4]  * m[2] * m[13] -
               m[12] * m[1] * m[6] +
               m[12] * m[2] * m[5];

    inv[3] = -m[1] * m[6] * m[11] +
              m[1] * m[7] * m[10] +
              m[5] * m[2] * m[11] -
              m[5] * m[3] * m[10] -
              m[9] * m[2] * m[7] +
              m[9] * m[3] * m[6];

    inv[7] = m[0] * m[6] * m[11] -
             m[0] * m[7] * m[10] -
             m[4] * m[2] * m[11] +
             m[4] * m[3] * m[10] +
             m[8] * m[2] * m[7] -
             m[8] * m[3] * m[6];

    inv[11] = -m[0] * m[5] * m[11] +
               m[0] * m[7] * m[9] +
               m[4] * m[1] * m[11] -
               m[4] * m[3] * m[9] -
               m[8] * m[1] * m[7] +
               m[8] * m[3] * m[5];

    inv[15] = m[0] * m[5] * m[10] -
              m[0] * m[6] * m[9] -
              m[4] * m[1] * m[10] +
              m[4] * m[2] * m[9] +
              m[8] * m[1] * m[6] -
              m[8] * m[2] * m[5];

    float det = m[0] * inv[0] + m[1] * inv[4] + m[2] * inv[8] + m[3] * inv[12];
    if (fabsf(det) <= 1e-15f) {
        return false;
    }

    float inv_det = 1.0f / det;
    for (int i = 0; i < 16; ++i) {
        out[i] = inv[i] * inv_det;
    }
    return true;
}

/* ============================================================================
 * Dual Camera System (Diorama + Over-the-Shoulder Chase)
 * ============================================================================ */

typedef enum RatCamMode {
    RAT_CAM_DIORAMA = 0,
    RAT_CAM_CHASE   = 1
} RatCamMode;

typedef struct RatCamera {
    RatCamMode mode;

    RatVec3 eye;
    RatVec3 target;
    RatVec3 up;

    float view[16];
    float proj[16];
    float view_proj[16];
    float inv_view_proj[16];

    /* Clip planes */
    float z_near;
    float z_far;

    /* Diorama parameters */
    float dio_yaw;
    float dio_pitch;
    float dio_dist;
    float dio_fov;

    /* Chase parameters */
    float chase_yaw;
    float chase_pitch;
    float chase_dist;
    float chase_shoulder;
    float chase_fov;

    /* Smooth transition & follow state */
    float blend;           /* 0.0 = diorama, 1.0 = chase */
    float shoulder_blend;  /* 1.0 = active shoulder offset, 0.0 = centered (hiding) */
    RatVec3 smooth_target;

    /* Screen shake */
    float shake_amp;
    float shake_time;
    RatVec3 shake_offset;

    /* Room bounds (keeps chase camera inside walls & below ceiling) */
    float arena_half_x;
    float arena_half_z;
    float ceil_y;
} RatCamera;

static inline void rat_cam_compute_matrices(RatCamera *cam, float aspect) {
    float fov = rat_lerpf(cam->dio_fov, cam->chase_fov, rat_smoothstep(cam->blend));
    RatVec3 shaken_eye    = v3_add(cam->eye, cam->shake_offset);
    RatVec3 shaken_target = v3_add(cam->target, v3_scale(cam->shake_offset, 0.35f));

    rat_mat4_look_at(cam->view, shaken_eye, shaken_target, cam->up);
    rat_mat4_perspective_rz(cam->proj, fov, aspect, cam->z_near, cam->z_far);
    rat_mat4_mul(cam->view_proj, cam->proj, cam->view);
    rat_mat4_invert(cam->inv_view_proj, cam->view_proj);
}

static inline void rat_cam_init(RatCamera *cam, RatVec3 target, float arena_hx, float arena_hz) {
    cam->mode = RAT_CAM_DIORAMA;
    cam->up   = v3_make(0.0f, 1.0f, 0.0f);

    cam->z_near = 0.1f;
    cam->z_far  = 120.0f;

    /* Diorama defaults: looks from +Z toward -Z so +X is right, -Z is forward on screen. */
    cam->dio_yaw   = RAT_PI;
    cam->dio_pitch = 0.78f;   /* ~44.7 deg */
    cam->dio_dist  = 15.8f;
    cam->dio_fov   = 0.72f;

    /* Chase defaults: behind rat (+Z forward when player_yaw = 0). */
    cam->chase_yaw      = 0.0f;
    cam->chase_pitch    = 0.38f;
    cam->chase_dist     = 5.8f;
    cam->chase_shoulder = 0.45f;
    cam->chase_fov      = 0.98f;

    cam->blend          = 0.0f;
    cam->shoulder_blend = 1.0f;
    cam->smooth_target  = target;
    cam->target         = target;

    cam->shake_amp    = 0.0f;
    cam->shake_time   = 0.0f;
    cam->shake_offset = v3_make(0.0f, 0.0f, 0.0f);

    cam->arena_half_x = arena_hx;
    cam->arena_half_z = arena_hz;
    cam->ceil_y       = 5.5f;

    float dio_fwd_x = sinf(cam->dio_yaw);
    float dio_fwd_z = cosf(cam->dio_yaw);
    float dio_horiz = cam->dio_dist * cosf(cam->dio_pitch);
    float dio_vert  = cam->dio_dist * sinf(cam->dio_pitch);
    cam->eye = v3_make(
        target.x - dio_fwd_x * dio_horiz,
        target.y + dio_vert,
        target.z - dio_fwd_z * dio_horiz
    );

    rat_cam_compute_matrices(cam, 16.0f / 9.0f);
}

static inline void rat_cam_toggle(RatCamera *cam) {
    cam->mode = (cam->mode == RAT_CAM_DIORAMA) ? RAT_CAM_CHASE : RAT_CAM_DIORAMA;
}

static inline void rat_cam_add_shake(RatCamera *cam, float amount) {
    if (amount <= 0.0f) return;
    cam->shake_amp = rat_clampf(cam->shake_amp + amount, 0.0f, 1.25f);
}

static inline void rat_cam_zoom(RatCamera *cam, float wheel_y) {
    if (cam->mode == RAT_CAM_DIORAMA) {
        cam->dio_dist = rat_clampf(cam->dio_dist - wheel_y * 1.25f, 7.5f, 30.0f);
    } else {
        cam->chase_dist = rat_clampf(cam->chase_dist - wheel_y * 0.65f, 3.5f, 11.5f);
    }
}

static inline void rat_cam_orbit(RatCamera *cam, float dyaw, float dpitch) {
    if (cam->mode == RAT_CAM_CHASE) {
        cam->chase_yaw   = rat_wrap_angle(cam->chase_yaw + dyaw);
        cam->chase_pitch = rat_clampf(cam->chase_pitch + dpitch, 0.28f, 0.95f);
    } else {
        cam->dio_yaw   = rat_wrap_angle(cam->dio_yaw + dyaw * 0.35f);
        cam->dio_pitch = rat_clampf(cam->dio_pitch + dpitch * 0.25f, 0.50f, 1.15f);
    }
}

static inline void rat_cam_update(
    RatCamera *cam,
    float dt,
    RatVec3 player_pos,
    float player_yaw,
    bool is_hiding,
    float aspect
) {
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;
    (void)player_yaw; /* Reserved for callers that want yaw-coupled camera behavior */

    /* Exponential smoothing factors (framerate-independent) */
    float follow_t   = 1.0f - expf(-10.0f * dt);
    float mode_t     = 1.0f - expf(-6.5f * dt);
    float shoulder_t = 1.0f - expf(-8.0f * dt);

    float target_blend    = (cam->mode == RAT_CAM_CHASE) ? 1.0f : 0.0f;
    float target_shoulder = is_hiding ? 0.0f : 1.0f;

    cam->blend          = rat_lerpf(cam->blend, target_blend, mode_t);
    cam->shoulder_blend = rat_lerpf(cam->shoulder_blend, target_shoulder, shoulder_t);

    /* Snap very close endpoints */
    if (fabsf(cam->blend - target_blend) < 1e-4f) cam->blend = target_blend;
    if (fabsf(cam->shoulder_blend - target_shoulder) < 1e-4f) cam->shoulder_blend = target_shoulder;

    cam->smooth_target = v3_lerp(cam->smooth_target, player_pos, follow_t);

    /* Diorama pose */
    RatVec3 dio_fwd = v3_make(sinf(cam->dio_yaw), 0.0f, cosf(cam->dio_yaw));
    float dio_horiz = cam->dio_dist * cosf(cam->dio_pitch);
    float dio_vert  = cam->dio_dist * sinf(cam->dio_pitch);
    RatVec3 dio_target = v3_make(cam->smooth_target.x, cam->smooth_target.y + 0.55f, cam->smooth_target.z);
    RatVec3 dio_eye = v3_make(
        dio_target.x - dio_fwd.x * dio_horiz,
        dio_target.y + dio_vert,
        dio_target.z - dio_fwd.z * dio_horiz
    );

    /* Chase pose (over-the-shoulder right offset smoothly collapses to 0 when hiding) */
    RatVec3 chase_fwd   = v3_make(sinf(cam->chase_yaw), 0.0f, cosf(cam->chase_yaw));
    RatVec3 chase_right = v3_cross(chase_fwd, cam->up); /* (-cos(yaw), 0, sin(yaw)) */
    float shoulder_off  = cam->chase_shoulder * cam->shoulder_blend;

    float chase_horiz = cam->chase_dist * cosf(cam->chase_pitch);
    float chase_vert  = cam->chase_dist * sinf(cam->chase_pitch);
    RatVec3 chase_target = v3_add(
        v3_make(cam->smooth_target.x, cam->smooth_target.y + 0.95f, cam->smooth_target.z),
        v3_scale(chase_right, shoulder_off)
    );
    RatVec3 chase_eye = v3_make(
        chase_target.x - chase_fwd.x * chase_horiz,
        chase_target.y + chase_vert,
        chase_target.z - chase_fwd.z * chase_horiz
    );

    /* Clamp chase camera strictly inside cozy room walls & below ceiling */
    float wall_pad = 0.35f;
    float max_x = (cam->arena_half_x > wall_pad) ? (cam->arena_half_x - wall_pad) : cam->arena_half_x;
    float max_z = (cam->arena_half_z > wall_pad) ? (cam->arena_half_z - wall_pad) : cam->arena_half_z;
    float min_y = 0.45f;
    float max_y = (cam->ceil_y > min_y) ? cam->ceil_y : min_y;

    chase_eye.x = rat_clampf(chase_eye.x, -max_x, max_x);
    chase_eye.z = rat_clampf(chase_eye.z, -max_z, max_z);
    chase_eye.y = rat_clampf(chase_eye.y, min_y, max_y);

    /* Smooth blend between diorama and chase */
    float w = rat_smoothstep(cam->blend);
    cam->eye    = v3_lerp(dio_eye, chase_eye, w);
    cam->target = v3_lerp(dio_target, chase_target, w);

    /* Screen shake decay */
    if (cam->shake_amp > 1e-4f) {
        cam->shake_time += dt;
        float t = cam->shake_time;
        cam->shake_offset = v3_make(
            (sinf(t * 53.0f) * 0.6f + cosf(t * 89.0f) * 0.4f) * cam->shake_amp,
            (cosf(t * 67.0f) * 0.6f + sinf(t * 101.0f) * 0.4f) * cam->shake_amp * 0.8f,
            (sinf(t * 43.0f) * 0.5f) * cam->shake_amp
        );
        cam->shake_amp *= expf(-9.5f * dt);
        if (cam->shake_amp < 1e-4f) {
            cam->shake_amp = 0.0f;
            cam->shake_offset = v3_make(0.0f, 0.0f, 0.0f);
        }
    } else {
        cam->shake_offset = v3_make(0.0f, 0.0f, 0.0f);
    }

    rat_cam_compute_matrices(cam, aspect);
}

/* Normalized XZ movement axes matching the active camera view. */
static inline void rat_cam_move_basis(const RatCamera *cam, RatVec3 *out_fwd_xz, RatVec3 *out_right_xz) {
    RatVec3 fwd = v3_make(cam->target.x - cam->eye.x, 0.0f, cam->target.z - cam->eye.z);
    if (v3_len(fwd) < 1e-5f) {
        float y = (cam->mode == RAT_CAM_CHASE) ? cam->chase_yaw : cam->dio_yaw;
        fwd = v3_make(sinf(y), 0.0f, cosf(y));
    } else {
        fwd = v3_norm(fwd);
    }
    RatVec3 right = v3_norm(v3_cross(fwd, v3_make(0.0f, 1.0f, 0.0f)));
    if (out_fwd_xz)   *out_fwd_xz   = fwd;
    if (out_right_xz) *out_right_xz = right;
}

/* Unproject NDC coordinate (x, y in [-1, 1], +Y up) into a world ray using reverse-Z. */
static inline void rat_cam_aim_ray(
    const RatCamera *cam,
    float ndc_x,
    float ndc_y,
    RatVec3 *out_origin,
    RatVec3 *out_dir
) {
    /* Reverse-Z: near plane is NDC z = 1.0, mid/far sample is NDC z = 0.1 */
    float near_ndc[4] = { ndc_x, ndc_y, 1.0f, 1.0f };
    float far_ndc[4]  = { ndc_x, ndc_y, 0.1f, 1.0f };
    float near_w[4], far_w[4];

    rat_mat4_mul_vec4(cam->inv_view_proj, near_ndc, near_w);
    rat_mat4_mul_vec4(cam->inv_view_proj, far_ndc,  far_w);

    float nw = (fabsf(near_w[3]) > 1e-7f) ? (1.0f / near_w[3]) : 1.0f;
    float fw = (fabsf(far_w[3])  > 1e-7f) ? (1.0f / far_w[3])  : 1.0f;

    RatVec3 p_near = v3_make(near_w[0] * nw, near_w[1] * nw, near_w[2] * nw);
    RatVec3 p_far  = v3_make(far_w[0]  * fw, far_w[1]  * fw, far_w[2]  * fw);

    if (out_origin) *out_origin = p_near;
    if (out_dir)    *out_dir    = v3_norm(v3_sub(p_far, p_near));
}

/* Intersect ray from top-left screen coords (0..win_w, 0..win_h) with horizontal plane y = plane_y. */
static inline bool rat_cam_screen_to_ground(
    const RatCamera *cam,
    float mouse_x,
    float mouse_y,
    float win_w,
    float win_h,
    float plane_y,
    RatVec3 *out_hit
) {
    if (win_w <= 1e-5f || win_h <= 1e-5f) return false;

    float ndc_x = 2.0f * (mouse_x / win_w) - 1.0f;
    float ndc_y = 1.0f - 2.0f * (mouse_y / win_h); /* clip +Y is UP */

    RatVec3 origin, dir;
    rat_cam_aim_ray(cam, ndc_x, ndc_y, &origin, &dir);

    if (fabsf(dir.y) < 1e-6f) return false;
    float t = (plane_y - origin.y) / dir.y;
    if (t < 0.0f) return false;

    if (out_hit) *out_hit = v3_add(origin, v3_scale(dir, t));
    return true;
}

/* Project world point to top-left screen pixel coords. Returns false if behind camera. */
static inline bool rat_cam_world_to_screen(
    const RatCamera *cam,
    RatVec3 p,
    float win_w,
    float win_h,
    float *out_sx,
    float *out_sy
) {
    float wp[4] = { p.x, p.y, p.z, 1.0f };
    float clip[4];
    rat_mat4_mul_vec4(cam->view_proj, wp, clip);
    if (clip[3] <= 1e-5f) return false;

    float inv_w = 1.0f / clip[3];
    float ndc_x = clip[0] * inv_w;
    float ndc_y = clip[1] * inv_w;

    if (out_sx) *out_sx = (ndc_x * 0.5f + 0.5f) * win_w;
    if (out_sy) *out_sy = (0.5f - ndc_y * 0.5f) * win_h;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif /* RAT_CAMERAS_H */
