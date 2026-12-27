/*
 * mu_vk_mobile_common.glsl -- shared descriptor set / binding contract.
 *
 * Matches mu_vk_mobile.h (Option A + D):
 *   set 0: Frame (persistent or per-frame global data)
 *   set 1: Material / Pass / Subpass input (persistent OR desc_alloc_frame)
 *   set 2: Draw (single persistent dynamic UBO into rings.ubo)
 *   set 3: unreserved (below Vulkan 1.1 mobile min maxBoundDescriptorSets = 4)
 *   push : 128 bytes max
 */
#ifndef MU_VK_MOBILE_COMMON_GLSL
#define MU_VK_MOBILE_COMMON_GLSL

/* set 0: Frame */
#define MU_SET_FRAME           0
#define MU_BIND_FRAME_UBO      0   /* uniform buffer (std140) */
#define MU_BIND_FRAME_SHADOW   1   /* sampler2D / sampler2DShadow */
#define MU_BIND_FRAME_TEX0     2   /* optional global LUT / env */
#define MU_BIND_FRAME_TEX1     3   /* optional global depth / aux */

/* set 1: Material / Pass / Subpass input */
#define MU_SET_MATERIAL        1
#define MU_BIND_MAT_TEX0       0   /* combined image sampler (albedo / atlas) */
#define MU_BIND_MAT_TEX1       1   /* combined image sampler (normal) */
#define MU_BIND_MAT_TEX2       2   /* combined image sampler (rough/metal/AO) */
#define MU_BIND_MAT_TEX3       3   /* combined image sampler (emissive / aux) */
#define MU_BIND_MAT_UBO        4   /* uniform buffer (material params) */
#define MU_BIND_MAT_INPUT0     5   /* subpassInput (input_attachment_index = 0) */
#define MU_BIND_MAT_INPUT1     6   /* subpassInput (input_attachment_index = 1) */

/* set 2: Draw (dynamic UBO) */
#define MU_SET_DRAW            2
#define MU_BIND_DRAW_UBO       0   /* UNIFORM_BUFFER_DYNAMIC into rings.ubo */

#define MU_PUSH_MAX_BYTES      128

#endif /* MU_VK_MOBILE_COMMON_GLSL */
