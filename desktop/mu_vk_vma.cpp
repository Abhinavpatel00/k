#include <volk.h>

#define VMA_IMPLEMENTATION
#define VMA_STATIC_VULKAN_FUNCTIONS  0
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 0
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "vk_mem_alloc.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include "mu_vk_vma.h"

#include <string.h>

extern "C" {

VkResult mu_vk_vma_create(VkPhysicalDevice physical, VkDevice device, VkInstance instance,
                          bool enable_mem_budget, void **out_allocator) {
    VmaVulkanFunctions fns;
    memset(&fns, 0, sizeof(fns));
    fns.vkGetInstanceProcAddr                   = vkGetInstanceProcAddr;
    fns.vkGetDeviceProcAddr                     = vkGetDeviceProcAddr;
    fns.vkGetPhysicalDeviceProperties           = vkGetPhysicalDeviceProperties;
    fns.vkGetPhysicalDeviceMemoryProperties     = vkGetPhysicalDeviceMemoryProperties;
    fns.vkAllocateMemory                        = vkAllocateMemory;
    fns.vkFreeMemory                            = vkFreeMemory;
    fns.vkMapMemory                             = vkMapMemory;
    fns.vkUnmapMemory                           = vkUnmapMemory;
    fns.vkFlushMappedMemoryRanges               = vkFlushMappedMemoryRanges;
    fns.vkInvalidateMappedMemoryRanges          = vkInvalidateMappedMemoryRanges;
    fns.vkBindBufferMemory                      = vkBindBufferMemory;
    fns.vkBindImageMemory                       = vkBindImageMemory;
    fns.vkGetBufferMemoryRequirements           = vkGetBufferMemoryRequirements;
    fns.vkGetImageMemoryRequirements            = vkGetImageMemoryRequirements;
    fns.vkCreateBuffer                          = vkCreateBuffer;
    fns.vkDestroyBuffer                         = vkDestroyBuffer;
    fns.vkCreateImage                           = vkCreateImage;
    fns.vkDestroyImage                          = vkDestroyImage;
    fns.vkCmdCopyBuffer                         = vkCmdCopyBuffer;
    fns.vkGetBufferMemoryRequirements2KHR       = vkGetBufferMemoryRequirements2;
    fns.vkGetImageMemoryRequirements2KHR        = vkGetImageMemoryRequirements2;
    fns.vkBindBufferMemory2KHR                  = vkBindBufferMemory2;
    fns.vkBindImageMemory2KHR                   = vkBindImageMemory2;
    fns.vkGetPhysicalDeviceProperties2KHR       = vkGetPhysicalDeviceProperties2;
    fns.vkGetPhysicalDeviceMemoryProperties2KHR = vkGetPhysicalDeviceMemoryProperties2;
    fns.vkGetDeviceBufferMemoryRequirements     = vkGetDeviceBufferMemoryRequirements;
    fns.vkGetDeviceImageMemoryRequirements      = vkGetDeviceImageMemoryRequirements;

    VmaAllocatorCreateInfo ci;
    memset(&ci, 0, sizeof(ci));
    ci.flags            = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT;
    if (enable_mem_budget) {
        ci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    }
    ci.physicalDevice   = physical;
    ci.device           = device;
    ci.instance         = instance;
    ci.vulkanApiVersion = VK_API_VERSION_1_3;
    ci.pVulkanFunctions = &fns;

    VmaAllocator alloc = VK_NULL_HANDLE;
    VkResult vr = vmaCreateAllocator(&ci, &alloc);
    if (vr != VK_SUCCESS) return vr;
    *out_allocator = (void *)alloc;
    return VK_SUCCESS;
}

void mu_vk_vma_destroy(void *allocator) {
    if (allocator) vmaDestroyAllocator((VmaAllocator)allocator);
}

VkResult mu_vk_vma_create_buffer(void *allocator, const VkBufferCreateInfo *bci, uint32_t flags,
                                 VkBuffer *out_buffer, void **out_alloc, void **out_mapped) {
    VmaAllocationCreateInfo aci;
    memset(&aci, 0, sizeof(aci));
    aci.usage = (flags & MU_VMA_PREFER_DEVICE) ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE
                                                : VMA_MEMORY_USAGE_AUTO;
    VmaAllocationCreateFlags vflags = 0u;
    if (flags & MU_VMA_HOST_ACCESS_SEQUENTIAL_WRITE)
        vflags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
    if (flags & MU_VMA_HOST_ACCESS_RANDOM)
        vflags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
    if (flags & MU_VMA_ALLOW_TRANSFER_INSTEAD)
        vflags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_ALLOW_TRANSFER_INSTEAD_BIT;
    if (flags & MU_VMA_MAPPED)
        vflags |= VMA_ALLOCATION_CREATE_MAPPED_BIT;
    aci.flags = vflags;

    VmaAllocation vma_alloc = VK_NULL_HANDLE;
    VmaAllocationInfo info;
    memset(&info, 0, sizeof(info));
    VkResult vr = vmaCreateBuffer((VmaAllocator)allocator, bci, &aci, out_buffer, &vma_alloc, &info);
    if (vr != VK_SUCCESS) return vr;
    *out_alloc = (void *)vma_alloc;
    if (out_mapped) *out_mapped = info.pMappedData;
    return VK_SUCCESS;
}

VkResult mu_vk_vma_create_image(void *allocator, const VkImageCreateInfo *ici, uint32_t flags,
                                VkImage *out_image, void **out_alloc) {
    VmaAllocationCreateInfo aci;
    memset(&aci, 0, sizeof(aci));
    aci.usage = (flags & MU_VMA_PREFER_DEVICE) ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE
                                                : VMA_MEMORY_USAGE_AUTO;
    VmaAllocation vma_alloc = VK_NULL_HANDLE;
    VkResult vr = vmaCreateImage((VmaAllocator)allocator, ici, &aci, out_image, &vma_alloc, NULL);
    if (vr != VK_SUCCESS) return vr;
    *out_alloc = (void *)vma_alloc;
    return VK_SUCCESS;
}

void mu_vk_vma_invalidate_allocation(void *allocator, void *alloc) {
    if (allocator && alloc)
        vmaInvalidateAllocation((VmaAllocator)allocator, (VmaAllocation)alloc, 0u, VK_WHOLE_SIZE);
}

void mu_vk_vma_destroy_buffer(void *allocator, VkBuffer buffer, void *alloc) {
    if (allocator && buffer)
        vmaDestroyBuffer((VmaAllocator)allocator, buffer, (VmaAllocation)alloc);
}

void mu_vk_vma_destroy_image(void *allocator, VkImage image, void *alloc) {
    if (allocator && image)
        vmaDestroyImage((VmaAllocator)allocator, image, (VmaAllocation)alloc);
}

uint64_t mu_vk_vma_get_alloc_size(void *allocator, void *alloc) {
    if (!allocator || !alloc) return 0u;
    VmaAllocationInfo info;
    vmaGetAllocationInfo((VmaAllocator)allocator, (VmaAllocation)alloc, &info);
    return (uint64_t)info.size;
}

void mu_vk_vma_get_device_local_budget(void *allocator, VkPhysicalDevice physical,
                                       uint64_t *out_usage, uint64_t *out_budget) {
    if (out_usage)  *out_usage  = 0u;
    if (out_budget) *out_budget = 0u;
    if (!allocator || !physical) return;
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS];
    vmaGetHeapBudgets((VmaAllocator)allocator, budgets);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physical, &mp);
    uint64_t usage = 0u, bud = 0u;
    for (uint32_t h = 0; h < mp.memoryHeapCount; ++h) {
        if (mp.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            usage += budgets[h].usage;
            bud   += budgets[h].budget;
        }
    }
    if (out_usage)  *out_usage  = usage;
    if (out_budget) *out_budget = bud;
}

} /* extern "C" */
