#ifndef MU_VK_VMA_H
#define MU_VK_VMA_H

#include <vulkan/vulkan_core.h>

/* C shim over VMA (VMA itself is C++-only and compiled in mu_vk_vma.cpp). */
enum {
    MU_VMA_HOST_ACCESS_SEQUENTIAL_WRITE = 1u << 0,
    MU_VMA_HOST_ACCESS_RANDOM           = 1u << 1,
    MU_VMA_ALLOW_TRANSFER_INSTEAD       = 1u << 2,
    MU_VMA_MAPPED                       = 1u << 3,
    MU_VMA_PREFER_DEVICE                = 1u << 4
};

#ifdef __cplusplus
extern "C" {
#endif

VkResult mu_vk_vma_create(VkPhysicalDevice physical, VkDevice device, VkInstance instance,
                          bool enable_mem_budget, void **out_allocator);
void     mu_vk_vma_destroy(void *allocator);

VkResult mu_vk_vma_create_buffer(void *allocator, const VkBufferCreateInfo *bci, uint32_t flags,
                                 VkBuffer *out_buffer, void **out_alloc, void **out_mapped);
VkResult mu_vk_vma_create_image(void *allocator, const VkImageCreateInfo *ici, uint32_t flags,
                                VkImage *out_image, void **out_alloc);

void     mu_vk_vma_destroy_buffer(void *allocator, VkBuffer buffer, void *alloc);
void     mu_vk_vma_invalidate_allocation(void *allocator, void *alloc);
void     mu_vk_vma_destroy_image(void *allocator, VkImage image, void *alloc);

uint64_t mu_vk_vma_get_alloc_size(void *allocator, void *alloc);
void     mu_vk_vma_get_device_local_budget(void *allocator, VkPhysicalDevice physical,
                                           uint64_t *out_usage, uint64_t *out_budget);

#ifdef __cplusplus
}
#endif

#endif
