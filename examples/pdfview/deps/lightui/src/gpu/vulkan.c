/* Runtime Vulkan window compositor. SPDX-License-Identifier: Apache-2.0 */
#include "gpu_internal.h"
#if defined(LUI_ENABLE_VULKAN)
#include "vk_abi.h"
#include "composite.vert.inc"
#include "composite.frag.inc"
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef MemoryBarrier
#undef CreateSemaphore
#endif
#define FRAMES 2
#define VK_CHECK(call)                                                                             \
    do {                                                                                           \
        VkResult r_ = (call);                                                                      \
        if (r_ != VK_SUCCESS)                                                                      \
            return vk_error(g, r_, #call);                                                         \
    } while (0)
typedef struct {
    VkImage image, depth;
    VkDeviceMemory memory, depth_memory;
    VkImageView view, depth_view;
    VkFramebuffer framebuffer;
    int width, height;
} vk_image;
typedef struct {
    vk_image image;
    VkBuffer buffer;
    VkDeviceMemory memory;
    unsigned char *mapped;
} vk_upload;
typedef struct {
    VkCommandPool pool;
    VkCommandBuffer command;
    VkFence fence;
    VkSemaphore acquired;
    VkDescriptorPool descriptors;
    VkDescriptorSet *sets;
    uint32_t descriptor_count;
    vk_upload *uploads;
    size_t upload_count;
    vk_upload capture;
} vk_frame;
typedef struct {
    lui_vk_api_t vk;
    void *lib;
    VkInstance instance;
    VkPhysicalDevice physical;
    VkDevice device;
    VkQueue queue;
    uint32_t family;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkFormat format;
    VkExtent2D extent;
    VkImage *images;
    VkImageView *views;
    VkFramebuffer *framebuffers;
    VkSemaphore *finished;
    uint32_t image_count, image_index;
    VkRenderPass present_pass, canvas_pass;
    VkDescriptorSetLayout descriptor_layout;
    VkPipelineLayout pipeline_layout;
    VkPipeline pipeline;
    VkSampler sampler;
    VkPhysicalDeviceMemoryProperties memory;
    vk_frame frames[FRAMES];
    unsigned frame;
    bool recreate, can_capture;
    uint32_t max_width, max_height;
} vk_state;
typedef struct {
    vk_image images[FRAMES];
} vk_target;
static bool vk_error(lui_gpu_state_t *g, VkResult r, const char *operation)
{
    g->error.code = r == VK_ERROR_DEVICE_LOST ? LUI_GPU_DEVICE_LOST : LUI_GPU_DRIVER_ERROR;
    snprintf(g->error.message, sizeof(g->error.message), "%s failed (%d)", operation, (int)r);
    return false;
}
static bool memory_type(vk_state *s, uint32_t bits, uint32_t flags, uint32_t *index)
{
    for (uint32_t i = 0; i < s->memory.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (s->memory.memoryTypes[i].propertyFlags & flags) == flags) {
            *index = i;
            return true;
        }
    return false;
}
static bool allocate(lui_gpu_state_t *g, VkMemoryRequirements req, uint32_t flags,
                     VkDeviceMemory *memory)
{
    vk_state *s = g->backend;
    uint32_t index;
    if (!memory_type(s, req.memoryTypeBits, flags, &index))
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "No compatible Vulkan memory type");
    VkMemoryAllocateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    info.allocationSize = req.size;
    info.memoryTypeIndex = index;
    VK_CHECK(s->vk.AllocateMemory(s->device, &info, NULL, memory));
    return true;
}
static void destroy_image(vk_state *s, vk_image *i)
{
    if (i->framebuffer)
        s->vk.DestroyFramebuffer(s->device, i->framebuffer, NULL);
    if (i->depth_view)
        s->vk.DestroyImageView(s->device, i->depth_view, NULL);
    if (i->view)
        s->vk.DestroyImageView(s->device, i->view, NULL);
    if (i->image)
        s->vk.DestroyImage(s->device, i->image, NULL);
    if (i->depth)
        s->vk.DestroyImage(s->device, i->depth, NULL);
    if (i->memory)
        s->vk.FreeMemory(s->device, i->memory, NULL);
    if (i->depth_memory)
        s->vk.FreeMemory(s->device, i->depth_memory, NULL);
    memset(i, 0, sizeof(*i));
}
static bool image_view(lui_gpu_state_t *g, VkImage image, VkFormat format, uint32_t aspect,
                       VkImageView *view)
{
    vk_state *s = g->backend;
    VkImageViewCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    info.image = image;
    info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    info.format = format;
    info.subresourceRange.aspectMask = aspect;
    info.subresourceRange.levelCount = 1;
    info.subresourceRange.layerCount = 1;
    VK_CHECK(s->vk.CreateImageView(s->device, &info, NULL, view));
    return true;
}
static bool image_alloc(lui_gpu_state_t *g, int width, int height, VkFormat format, uint32_t usage,
                        uint32_t aspect, VkImage *image, VkDeviceMemory *mem, VkImageView *view)
{
    vk_state *s = g->backend;
    if (width <= 0 || height <= 0 || (uint32_t)width > s->max_width ||
        (uint32_t)height > s->max_height || (uint64_t)width * height > SIZE_MAX / 4)
        return lui_gpu_fail(g, LUI_GPU_INVALID, "Image exceeds Vulkan device/storage limits");
    VkImageCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = (VkExtent3D){(uint32_t)width, (uint32_t)height, 1};
    info.mipLevels = 1;
    info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK_CHECK(s->vk.CreateImage(s->device, &info, NULL, image));
    VkMemoryRequirements req;
    s->vk.GetImageMemoryRequirements(s->device, *image, &req);
    if (!allocate(g, req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mem))
        return false;
    VK_CHECK(s->vk.BindImageMemory(s->device, *image, *mem, 0));
    return image_view(g, *image, format, aspect, view);
}
static bool target_alloc(lui_gpu_state_t *g, vk_image *i, int w, int h, bool depth)
{
    vk_state *s = g->backend;
    if (!image_alloc(g, w, h, depth ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                         VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &i->image, &i->memory, &i->view))
        return false;
    if (depth) {
        if (!image_alloc(g, w, h, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                         VK_IMAGE_ASPECT_DEPTH_BIT, &i->depth, &i->depth_memory, &i->depth_view))
            return false;
        VkImageView views[] = {i->view, i->depth_view};
        VkFramebufferCreateInfo fb = {0};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = s->canvas_pass;
        fb.attachmentCount = 2;
        fb.pAttachments = views;
        fb.width = w;
        fb.height = h;
        fb.layers = 1;
        VK_CHECK(s->vk.CreateFramebuffer(s->device, &fb, NULL, &i->framebuffer));
    }
    i->width = w;
    i->height = h;
    return true;
}
static void barrier(vk_state *s, VkImage image, VkImageLayout old, VkImageLayout next, uint32_t src,
                    uint32_t dst, uint32_t src_stage, uint32_t dst_stage)
{
    VkImageMemoryBarrier b = {0};
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.oldLayout = old;
    b.newLayout = next;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    s->vk.CmdPipelineBarrier(s->frames[s->frame].command, src_stage, dst_stage, 0, 0, NULL, 0, NULL,
                             1, &b);
}
static bool pass_create(lui_gpu_state_t *g, VkFormat format, bool depth, VkRenderPass *pass)
{
    vk_state *s = g->backend;
    VkAttachmentDescription a[2];
    memset(a, 0, sizeof(a));
    a[0].format = format;
    a[0].samples = VK_SAMPLE_COUNT_1_BIT;
    a[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    a[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    a[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    a[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    a[0].finalLayout =
        depth ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    a[1] = a[0];
    a[1].format = VK_FORMAT_D32_SFLOAT;
    a[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    a[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    VkAttachmentReference color = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
                          z = {1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {0};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &color;
    sub.pDepthStencilAttachment = depth ? &z : NULL;
    VkSubpassDependency deps[2];
    memset(deps, 0, sizeof(deps));
    deps[0].srcSubpass = ~0u;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask =
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (depth)
        deps[0].srcStageMask |=
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    deps[0].dstStageMask =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    if (depth)
        deps[0].srcAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[0].dstAccessMask =
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    deps[1].srcSubpass = 0;
    deps[1].dstSubpass = ~0u;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    VkRenderPassCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    info.attachmentCount = depth ? 2 : 1;
    info.pAttachments = a;
    info.subpassCount = 1;
    info.pSubpasses = &sub;
    info.dependencyCount = 2;
    info.pDependencies = deps;
    VK_CHECK(s->vk.CreateRenderPass(s->device, &info, NULL, pass));
    return true;
}
static bool pipeline_create(lui_gpu_state_t *g)
{
    vk_state *s = g->backend;
    VkShaderModule shaders[2] = {0};
    const uint32_t *data[] = {composite_vert, composite_frag};
    size_t sizes[] = {sizeof(composite_vert), sizeof(composite_frag)};
    for (int i = 0; i < 2; i++) {
        VkShaderModuleCreateInfo info = {0};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = sizes[i];
        info.pCode = data[i];
        VkResult r = s->vk.CreateShaderModule(s->device, &info, NULL, &shaders[i]);
        if (r != VK_SUCCESS) {
            if (shaders[0])
                s->vk.DestroyShaderModule(s->device, shaders[0], NULL);
            return vk_error(g, r, "CreateShaderModule");
        }
    }
    VkPipelineShaderStageCreateInfo stages[2];
    memset(stages, 0, sizeof(stages));
    for (int i = 0; i < 2; i++) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = shaders[i];
        stages[i].pName = "main";
    }
    VkPipelineVertexInputStateCreateInfo vertex = {0};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    VkPipelineInputAssemblyStateCreateInfo assembly = {0};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport = {0};
    viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster = {0};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms = {0};
    ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState attachment = {0};
    attachment.blendEnable = 1;
    attachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend = {0};
    blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    VkDynamicState states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic = {0};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = states;
    VkGraphicsPipelineCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &ms;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = s->pipeline_layout;
    info.renderPass = s->present_pass;
    VkResult r = s->vk.CreateGraphicsPipelines(s->device, 0, 1, &info, NULL, &s->pipeline);
    for (int i = 0; i < 2; i++)
        s->vk.DestroyShaderModule(s->device, shaders[i], NULL);
    return r == VK_SUCCESS || vk_error(g, r, "CreateGraphicsPipelines");
}
static void swap_destroy(vk_state *s)
{
    if (s->pipeline)
        s->vk.DestroyPipeline(s->device, s->pipeline, NULL);
    s->pipeline = 0;
    for (uint32_t i = 0; i < s->image_count; i++) {
        if (s->framebuffers && s->framebuffers[i])
            s->vk.DestroyFramebuffer(s->device, s->framebuffers[i], NULL);
        if (s->views && s->views[i])
            s->vk.DestroyImageView(s->device, s->views[i], NULL);
        if (s->finished && s->finished[i])
            s->vk.DestroySemaphore(s->device, s->finished[i], NULL);
    }
    free(s->framebuffers);
    free(s->views);
    free(s->images);
    free(s->finished);
    s->framebuffers = NULL;
    s->views = NULL;
    s->images = NULL;
    s->finished = NULL;
    s->image_count = 0;
    if (s->present_pass)
        s->vk.DestroyRenderPass(s->device, s->present_pass, NULL);
    s->present_pass = 0;
    if (s->swapchain)
        s->vk.DestroySwapchainKHR(s->device, s->swapchain, NULL);
    s->swapchain = 0;
}
static bool swap_create(lui_gpu_state_t *g)
{
    vk_state *s = g->backend;
    VK_CHECK(s->vk.DeviceWaitIdle(s->device));
    swap_destroy(s);
    VkSurfaceCapabilitiesKHR cap;
    VK_CHECK(s->vk.GetPhysicalDeviceSurfaceCapabilitiesKHR(s->physical, s->surface, &cap));
    uint32_t count = 0;
    VK_CHECK(s->vk.GetPhysicalDeviceSurfaceFormatsKHR(s->physical, s->surface, &count, NULL));
    if (!count)
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "No Vulkan surface formats");
    VkSurfaceFormatKHR *formats = calloc(count, sizeof(*formats));
    if (!formats)
        return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Surface format allocation failed");
    VkResult r = s->vk.GetPhysicalDeviceSurfaceFormatsKHR(s->physical, s->surface, &count, formats);
    if (r != VK_SUCCESS) {
        free(formats);
        return vk_error(g, r, "GetSurfaceFormats");
    }
    VkSurfaceFormatKHR selected = formats[0];
    for (uint32_t i = 0; i < count; i++)
        if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM ||
            formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
            selected = formats[i];
            break;
        }
    free(formats);
    if (selected.format == VK_FORMAT_UNDEFINED)
        selected.format = VK_FORMAT_B8G8R8A8_UNORM;
    if (selected.format != VK_FORMAT_B8G8R8A8_UNORM && selected.format != VK_FORMAT_R8G8B8A8_UNORM)
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "An UNORM presentation format is required");
    s->format = selected.format;
    s->extent = cap.currentExtent;
    if (s->extent.width == ~0u) {
        s->extent.width = g->window->surface.width;
        s->extent.height = g->window->surface.height;
        if (s->extent.width < cap.minImageExtent.width)
            s->extent.width = cap.minImageExtent.width;
        if (s->extent.height < cap.minImageExtent.height)
            s->extent.height = cap.minImageExtent.height;
        if (s->extent.width > cap.maxImageExtent.width)
            s->extent.width = cap.maxImageExtent.width;
        if (s->extent.height > cap.maxImageExtent.height)
            s->extent.height = cap.maxImageExtent.height;
    }
    if (!s->extent.width || !s->extent.height)
        return true;
    if (s->extent.width > INT32_MAX || s->extent.height > INT32_MAX ||
        (uint64_t)s->extent.width * s->extent.height > SIZE_MAX / 4)
        return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "Swapchain extent exceeds addressable storage");

    VkSwapchainCreateInfoKHR info = {0};
    info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    info.surface = s->surface;
    info.minImageCount = cap.minImageCount + 1;
    if (cap.maxImageCount && info.minImageCount > cap.maxImageCount)
        info.minImageCount = cap.maxImageCount;
    info.imageFormat = selected.format;
    info.imageColorSpace = selected.colorSpace;
    info.imageExtent = s->extent;
    info.imageArrayLayers = 1;
    s->can_capture = (cap.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                      (s->can_capture ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.preTransform = cap.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(cap.supportedCompositeAlpha & info.compositeAlpha))
        info.compositeAlpha = cap.supportedCompositeAlpha & (~cap.supportedCompositeAlpha + 1u);
    info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    info.clipped = 1;
    VK_CHECK(s->vk.CreateSwapchainKHR(s->device, &info, NULL, &s->swapchain));
    VK_CHECK(s->vk.GetSwapchainImagesKHR(s->device, s->swapchain, &s->image_count, NULL));
    s->images = calloc(s->image_count, sizeof(*s->images));
    s->views = calloc(s->image_count, sizeof(*s->views));
    s->framebuffers = calloc(s->image_count, sizeof(*s->framebuffers));
    s->finished = calloc(s->image_count, sizeof(*s->finished));
    if (!s->images || !s->views || !s->framebuffers || !s->finished)
        return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Swapchain allocation failed");
    VK_CHECK(s->vk.GetSwapchainImagesKHR(s->device, s->swapchain, &s->image_count, s->images));
    if (!pass_create(g, s->format, false, &s->present_pass))
        return false;
    for (uint32_t i = 0; i < s->image_count; i++) {
        if (!image_view(g, s->images[i], s->format, VK_IMAGE_ASPECT_COLOR_BIT, &s->views[i]))
            return false;
        VkFramebufferCreateInfo fb = {0};
        fb.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fb.renderPass = s->present_pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &s->views[i];
        fb.width = s->extent.width;
        fb.height = s->extent.height;
        fb.layers = 1;
        VK_CHECK(s->vk.CreateFramebuffer(s->device, &fb, NULL, &s->framebuffers[i]));
        VkSemaphoreCreateInfo sem = {0};
        sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(s->vk.CreateSemaphore_(s->device, &sem, NULL, &s->finished[i]));
    }
    s->recreate = false;
    return pipeline_create(g);
}
static void upload_destroy(vk_state *s, vk_upload *u)
{
    destroy_image(s, &u->image);
    if (u->buffer)
        s->vk.DestroyBuffer(s->device, u->buffer, NULL);
    if (u->mapped)
        s->vk.UnmapMemory(s->device, u->memory);
    if (u->memory)
        s->vk.FreeMemory(s->device, u->memory, NULL);
    memset(u, 0, sizeof(*u));
}
static void frame_descriptors_destroy(vk_state *s, vk_frame *f)
{
    if (f->descriptors)
        s->vk.DestroyDescriptorPool(s->device, f->descriptors, NULL);
    f->descriptors = 0;
    free(f->sets);
    f->sets = NULL;
    f->descriptor_count = 0;
}
static void uploads_destroy(vk_state *s, vk_frame *f)
{
    for (size_t i = 0; i < f->upload_count; i++)
        upload_destroy(s, &f->uploads[i]);
    free(f->uploads);
    f->uploads = NULL;
    f->upload_count = 0;
    upload_destroy(s, &f->capture);
    frame_descriptors_destroy(s, f);
}
static bool vk_begin(lui_gpu_state_t *g)
{
    vk_state *s = g->backend;
    unsigned attempts = 0;
retry:
    if (s->recreate || s->extent.width != (uint32_t)g->window->surface.width ||
        s->extent.height != (uint32_t)g->window->surface.height)
        if (!swap_create(g))
            return false;
    if (!s->swapchain)
        return false;
    vk_frame *f = &s->frames[s->frame];
    VK_CHECK(s->vk.WaitForFences(s->device, 1, &f->fence, 1, UINT64_MAX));
    upload_destroy(s, &f->capture);
    VkResult r = s->vk.AcquireNextImageKHR(s->device, s->swapchain, UINT64_MAX, f->acquired, 0,
                                           &s->image_index);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) {
        s->recreate = true;
        if (++attempts < 3)
            goto retry;
        return vk_error(g, r, "Swapchain repeatedly out of date");
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        return vk_error(g, r, "AcquireNextImage");
    if (r == VK_SUBOPTIMAL_KHR)
        s->recreate = true;
    VK_CHECK(s->vk.ResetCommandPool(s->device, f->pool, 0));
    VkCommandBufferBeginInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(s->vk.BeginCommandBuffer(f->command, &info));
    g->frame.command_buffer = f->command;
    g->frame.frame_index = s->frame;
    return true;
}
static bool vk_canvas(lui_gpu_state_t *g, lui_gpu_canvas_t *v, int w, int h)
{
    vk_state *s = g->backend;
    if (w <= 0 || h <= 0 || (uint32_t)w > s->max_width || (uint32_t)h > s->max_height)
        return lui_gpu_fail(g, LUI_GPU_INVALID, "Canvas exceeds Vulkan device limits");
    vk_target *target = v->_target;
    if (!target) {
        target = calloc(1, sizeof(*target));
        if (!target)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Canvas target allocation failed");
        v->_target = target;
    }
    vk_image *i = &target->images[s->frame];
    if (i->width != w || i->height != h) {
        destroy_image(s, i);
        if (!target_alloc(g, i, w, h, true))
            return false;
    }
    g->frame.framebuffer = i->framebuffer;
    g->frame.render_pass = s->canvas_pass;
    if (v->_width != w || v->_height != h) {
        VK_CHECK(s->vk.DeviceWaitIdle(s->device));
    }
    if (!lui_gpu_callbacks(g, v, w, h))
        return false;
    VkClearValue clear[2];
    memset(clear, 0, sizeof(clear));
    clear[0].color.float32[0] = LVG_COLOR_R(v->clear_color) / 255.f;
    clear[0].color.float32[1] = LVG_COLOR_G(v->clear_color) / 255.f;
    clear[0].color.float32[2] = LVG_COLOR_B(v->clear_color) / 255.f;
    clear[0].color.float32[3] = LVG_COLOR_A(v->clear_color) / 255.f;
    clear[1].depthStencil.depth = 1;
    VkRenderPassBeginInfo begin = {0};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = s->canvas_pass;
    begin.framebuffer = i->framebuffer;
    begin.renderArea.extent = (VkExtent2D){(uint32_t)w, (uint32_t)h};
    begin.clearValueCount = 2;
    begin.pClearValues = clear;
    s->vk.CmdBeginRenderPass(g->frame.command_buffer, &begin, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {(uint32_t)w, (uint32_t)h}};
    s->vk.CmdSetViewport(g->frame.command_buffer, 0, 1, &vp);
    s->vk.CmdSetScissor(g->frame.command_buffer, 0, 1, &sc);
    bool ok = !v->callbacks.render || v->callbacks.render(&g->frame, v->user);
    s->vk.CmdEndRenderPass(g->frame.command_buffer);
    return ok;
}
static bool upload(lui_gpu_state_t *g, vk_upload *u, lui_gpu_layer_t *l)
{
    vk_state *s = g->backend;
    bool reused = u->image.width == l->rect.width && u->image.height == l->rect.height;
    size_t size = (size_t)l->rect.width * l->rect.height * 4;
    if (!reused) {
        upload_destroy(s, u);
        if (!target_alloc(g, &u->image, l->rect.width, l->rect.height, false))
            return false;
        VkBufferCreateInfo info = {0};
        info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        info.size = size;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        VK_CHECK(s->vk.CreateBuffer(s->device, &info, NULL, &u->buffer));
        VkMemoryRequirements req;
        s->vk.GetBufferMemoryRequirements(s->device, u->buffer, &req);
        if (!allocate(g, req,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &u->memory))
            return false;
        VK_CHECK(s->vk.BindBufferMemory(s->device, u->buffer, u->memory, 0));
    }
    if (!u->mapped)
        VK_CHECK(s->vk.MapMemory(s->device, u->memory, 0, size, 0, (void **)&u->mapped));
    unsigned char *data = u->mapped;
    const uint32_t endian = 1;
    for (int y = 0; y < l->rect.height; y++) {
        const uint32_t *row = l->pixels + (size_t)y * l->stride;
        unsigned char *dst = data + (size_t)y * l->rect.width * 4;
        if (*(const unsigned char *)&endian)
            memcpy(dst, row, (size_t)l->rect.width * 4);
        else
            for (int x = 0; x < l->rect.width; x++) {
                uint32_t c = row[x];
                dst[4 * x] = c & 255;
                dst[4 * x + 1] = (c >> 8) & 255;
                dst[4 * x + 2] = (c >> 16) & 255;
                dst[4 * x + 3] = c >> 24;
            }
    }
    barrier(s, u->image.image,
            reused ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, reused ? VK_ACCESS_SHADER_READ_BIT : 0,
            VK_ACCESS_TRANSFER_WRITE_BIT,
            reused ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy = {0};
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent = (VkExtent3D){l->rect.width, l->rect.height, 1};
    s->vk.CmdCopyBufferToImage(s->frames[s->frame].command, u->buffer, u->image.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier(s, u->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    return true;
}
static bool vk_end(lui_gpu_state_t *g)
{
    vk_state *s = g->backend;
    vk_frame *f = &s->frames[s->frame];
    if (g->layer_count > UINT32_MAX)
        return lui_gpu_fail(g, LUI_GPU_INVALID, "Too many compositor layers");
    uint32_t count = (uint32_t)g->layer_count;
    if ((uint64_t)count * sizeof(vk_upload) > SIZE_MAX)
        return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Too many upload resources");
    if (count > f->upload_count) {
        vk_upload *uploads = realloc(f->uploads, count * sizeof(*uploads));
        if (!uploads)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Frame upload allocation failed");
        memset(uploads + f->upload_count, 0, (count - f->upload_count) * sizeof(*uploads));
        f->uploads = uploads;
        f->upload_count = count;
    }
    for (size_t i = count; i < f->upload_count; i++)
        upload_destroy(s, &f->uploads[i]);
    f->upload_count = count;
    /* The frame fence has completed. Reuse its descriptor pool and sets;
     * rebuilding only on growth or substantial shrink avoids per-frame churn. */
    if (count > f->descriptor_count || count < f->descriptor_count / 2) {
        frame_descriptors_destroy(s, f);
        f->sets = calloc(count, sizeof(*f->sets));
        if (!f->sets)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Descriptor storage allocation failed");
        VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, count};
        VkDescriptorPoolCreateInfo pool = {0};
        pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        pool.maxSets = count;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        VK_CHECK(s->vk.CreateDescriptorPool(s->device, &pool, NULL, &f->descriptors));
        for (uint32_t i = 0; i < count; i++) {
            VkDescriptorSetAllocateInfo ai = {0};
            ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
            ai.descriptorPool = f->descriptors;
            ai.descriptorSetCount = 1;
            ai.pSetLayouts = &s->descriptor_layout;
            VK_CHECK(s->vk.AllocateDescriptorSets(s->device, &ai, &f->sets[i]));
        }
        f->descriptor_count = count;
    }
    VkDescriptorSet *sets = f->sets;
    VkResult r;
    for (uint32_t i = 0; i < count; i++) {
        lui_gpu_layer_t *l = &g->layers[i];
        VkImageView view;
        if (l->canvas) {
            upload_destroy(s, &f->uploads[i]);
            view = ((vk_target *)l->canvas->_target)->images[s->frame].view;
        } else {
            if (!upload(g, &f->uploads[i], l))
                return false;
            view = f->uploads[i].image.view;
        }
        VkDescriptorImageInfo image = {s->sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet write = {0};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo = &image;
        s->vk.UpdateDescriptorSets(s->device, 1, &write, 0, NULL);
    }
    VkClearValue clear;
    memset(&clear, 0, sizeof(clear));
    clear.color.float32[3] = 1;
    VkRenderPassBeginInfo begin = {0};
    begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = s->present_pass;
    begin.framebuffer = s->framebuffers[s->image_index];
    begin.renderArea.extent = s->extent;
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    s->vk.CmdBeginRenderPass(f->command, &begin, VK_SUBPASS_CONTENTS_INLINE);
    s->vk.CmdBindPipeline(f->command, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pipeline);
    for (uint32_t i = 0; i < count; i++) {
        lui_gpu_layer_t *l = &g->layers[i];
        lvg_rect_t bounds = lvg_rect_make(0, 0, s->extent.width, s->extent.height),
                   clip = lvg_rect_intersect(&bounds, &l->clip);
        if (lvg_rect_is_empty(&clip))
            continue;
        VkViewport vp = {
            (float)l->rect.x, (float)l->rect.y, (float)l->rect.width, (float)l->rect.height, 0, 1};
        VkRect2D sc = {{clip.x, clip.y}, {(uint32_t)clip.width, (uint32_t)clip.height}};
        s->vk.CmdSetViewport(f->command, 0, 1, &vp);
        s->vk.CmdSetScissor(f->command, 0, 1, &sc);
        s->vk.CmdBindDescriptorSets(f->command, VK_PIPELINE_BIND_POINT_GRAPHICS, s->pipeline_layout,
                                    0, 1, &sets[i], 0, NULL);
        s->vk.CmdDraw(f->command, 3, 1, 0, 0);
    }
    s->vk.CmdEndRenderPass(f->command);
    vk_upload *capture = &f->capture;
    size_t capture_bytes = (size_t)s->extent.width * s->extent.height * 4;
    if (g->window->capture) {
        if (!s->can_capture)
            return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "Surface does not support capture");
        VkBufferCreateInfo bi = {0};
        bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size = capture_bytes;
        bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VK_CHECK(s->vk.CreateBuffer(s->device, &bi, NULL, &capture->buffer));
        VkMemoryRequirements req;
        s->vk.GetBufferMemoryRequirements(s->device, capture->buffer, &req);
        if (!allocate(g, req,
                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      &capture->memory))
            return false;
        VK_CHECK(s->vk.BindBufferMemory(s->device, capture->buffer, capture->memory, 0));
        barrier(s, s->images[s->image_index], VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy copy = {0};
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent = (VkExtent3D){s->extent.width, s->extent.height, 1};
        s->vk.CmdCopyImageToBuffer(f->command, s->images[s->image_index],
                                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capture->buffer, 1, &copy);
        barrier(s, s->images[s->image_index], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_ACCESS_TRANSFER_READ_BIT, 0,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    }
    VK_CHECK(s->vk.EndCommandBuffer(f->command));
    uint32_t wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkSubmitInfo submit = {0};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &f->acquired;
    submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &f->command;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &s->finished[s->image_index];
    VK_CHECK(s->vk.ResetFences(s->device, 1, &f->fence));
    VK_CHECK(s->vk.QueueSubmit(s->queue, 1, &submit, f->fence));
    if (g->window->capture) {
        VK_CHECK(s->vk.WaitForFences(s->device, 1, &f->fence, 1, UINT64_MAX));
        unsigned char *data;
        VK_CHECK(s->vk.MapMemory(s->device, capture->memory, 0, capture_bytes, 0, (void **)&data));
        lvg_surface_t *dst = g->window->capture;
        for (uint32_t y = 0; y < s->extent.height && y < (uint32_t)dst->height; y++)
            for (uint32_t x = 0; x < s->extent.width && x < (uint32_t)dst->width; x++) {
                unsigned char *p = data + ((size_t)y * s->extent.width + x) * 4;
                unsigned red = s->format == VK_FORMAT_B8G8R8A8_UNORM ? p[2] : p[0],
                         b = s->format == VK_FORMAT_B8G8R8A8_UNORM ? p[0] : p[2];
                dst->pixels[(size_t)y * dst->stride + x] =
                    ((uint32_t)p[3] << 24) | (red << 16) | ((uint32_t)p[1] << 8) | b;
            }
        s->vk.UnmapMemory(s->device, capture->memory);
    }
    VkPresentInfoKHR present = {0};
    present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores = &s->finished[s->image_index];
    present.swapchainCount = 1;
    present.pSwapchains = &s->swapchain;
    present.pImageIndices = &s->image_index;
    r = s->vk.QueuePresentKHR(s->queue, &present);
    s->frame = (s->frame + 1) % FRAMES;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR) {
        s->recreate = true;
        return true;
    }
    return r == VK_SUCCESS || vk_error(g, r, "QueuePresent");
}
static void vk_release(lui_gpu_state_t *g, lui_gpu_canvas_t *v)
{
    vk_state *s = g->backend;
    s->vk.DeviceWaitIdle(s->device);
    lui_gpu_callback_destroy(g, v);
    vk_target *target = v->_target;
    if (target) {
        for (int i = 0; i < FRAMES; i++)
            destroy_image(s, &target->images[i]);
        free(target);
        v->_target = NULL;
    }
}
static void vk_destroy(lui_gpu_state_t *g)
{
    vk_state *s = g->backend;
    if (!s)
        return;
    if (s->device && s->vk.DeviceWaitIdle) {
        s->vk.DeviceWaitIdle(s->device);
        swap_destroy(s);
        for (int i = 0; i < FRAMES; i++) {
            vk_frame *f = &s->frames[i];
            uploads_destroy(s, f);
            if (f->pool)
                s->vk.DestroyCommandPool(s->device, f->pool, NULL);
            if (f->fence)
                s->vk.DestroyFence(s->device, f->fence, NULL);
            if (f->acquired)
                s->vk.DestroySemaphore(s->device, f->acquired, NULL);
        }
        if (s->sampler)
            s->vk.DestroySampler(s->device, s->sampler, NULL);
        if (s->pipeline_layout)
            s->vk.DestroyPipelineLayout(s->device, s->pipeline_layout, NULL);
        if (s->descriptor_layout)
            s->vk.DestroyDescriptorSetLayout(s->device, s->descriptor_layout, NULL);
        if (s->canvas_pass)
            s->vk.DestroyRenderPass(s->device, s->canvas_pass, NULL);
    }
    if (s->device && s->vk.DestroyDevice)
        s->vk.DestroyDevice(s->device, NULL);
    if (s->surface && s->vk.DestroySurfaceKHR)
        s->vk.DestroySurfaceKHR(s->instance, s->surface, NULL);
    if (s->instance && s->vk.DestroyInstance)
        s->vk.DestroyInstance(s->instance, NULL);
    lui_gpu_dlclose(s->lib);
    free(s);
    g->backend = NULL;
}
bool lui_gpu_vk_create(lui_gpu_state_t *g)
{
    if (g->native.kind < 1 || g->native.kind > 3)
        return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "Vulkan window backend unsupported");
    vk_state *s = calloc(1, sizeof(*s));
    if (!s)
        return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Vulkan state allocation failed");
    g->backend = s;
    g->ops = (lui_gpu_ops_t){vk_begin, vk_canvas, vk_end, vk_release, vk_destroy};
#if defined(_WIN32)
    s->lib = lui_gpu_dlopen("vulkan-1.dll");
#else
    /* XShm/Xext callbacks can remain registered on the platform Display after
     * DestroyInstance unloads its ICD. Keep Xext alive through XCloseDisplay. */
    if (g->native.kind == 1)
        lui_gpu_dlopen("libXext.so.6");
    s->lib = lui_gpu_dlopen("libvulkan.so.1");
#endif
    lui_gpu_proc_t proc = lui_gpu_dlsym(s->lib, "vkGetInstanceProcAddr");
    memcpy(&s->vk.GetInstanceProcAddr, &proc, sizeof(proc));
    if (!proc)
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "Vulkan runtime loader unavailable");
#define LOAD_I(name)                                                                               \
    do {                                                                                           \
        s->vk.name = (lui_PFN_vk##name)s->vk.GetInstanceProcAddr(s->instance, "vk" #name);         \
        if (!s->vk.name)                                                                           \
            return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "Missing vk" #name);                       \
    } while (0)
    LOAD_I(CreateInstance);
    const char *extensions[] = {"VK_KHR_surface", g->native.kind == 1   ? "VK_KHR_xlib_surface"
                                                  : g->native.kind == 2 ? "VK_KHR_wayland_surface"
                                                                        : "VK_KHR_win32_surface"};
    VkApplicationInfo app = {0};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "LightUI";
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info = {0};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = 2;
    info.ppEnabledExtensionNames = extensions;
    VK_CHECK(s->vk.CreateInstance(&info, NULL, &s->instance));
    LOAD_I(DestroyInstance);
    LOAD_I(EnumeratePhysicalDevices);
    LOAD_I(GetPhysicalDeviceProperties);
    LOAD_I(GetPhysicalDeviceFeatures);
    LOAD_I(GetPhysicalDeviceQueueFamilyProperties);
    LOAD_I(GetPhysicalDeviceMemoryProperties);
    LOAD_I(GetPhysicalDeviceFormatProperties);
    LOAD_I(GetPhysicalDeviceSurfaceSupportKHR);
    LOAD_I(GetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_I(GetPhysicalDeviceSurfaceFormatsKHR);
    LOAD_I(GetPhysicalDeviceSurfacePresentModesKHR);
    LOAD_I(DestroySurfaceKHR);
    LOAD_I(CreateDevice);
    LOAD_I(GetDeviceProcAddr);
    if (g->native.kind == 1) {
        LOAD_I(CreateXlibSurfaceKHR);
        VkXlibSurfaceCreateInfoKHR ci = {0};
        ci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        ci.dpy = g->native.display;
        ci.window = (unsigned long)g->native.window;
        VK_CHECK(s->vk.CreateXlibSurfaceKHR(s->instance, &ci, NULL, &s->surface));
    } else if (g->native.kind == 2) {
        LOAD_I(CreateWaylandSurfaceKHR);
        VkWaylandSurfaceCreateInfoKHR ci = {0};
        ci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        ci.display = g->native.display;
        ci.surface = g->native.surface;
        VK_CHECK(s->vk.CreateWaylandSurfaceKHR(s->instance, &ci, NULL, &s->surface));
    } else {
#if defined(_WIN32)
        LOAD_I(CreateWin32SurfaceKHR);
        VkWin32SurfaceCreateInfoKHR ci = {0};
        ci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        ci.hinstance = GetModuleHandleW(NULL);
        ci.hwnd = (void *)g->native.window;
        VK_CHECK(s->vk.CreateWin32SurfaceKHR(s->instance, &ci, NULL, &s->surface));
#else
        return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "Win32 unavailable");
#endif
    }
    uint32_t count = 0;
    VK_CHECK(s->vk.EnumeratePhysicalDevices(s->instance, &count, NULL));
    VkPhysicalDevice *devices = calloc(count ? count : 1, sizeof(*devices));
    if (!devices)
        return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Device list allocation failed");
    VkResult result = s->vk.EnumeratePhysicalDevices(s->instance, &count, devices);
    if (result != VK_SUCCESS) {
        free(devices);
        return vk_error(g, result, "EnumeratePhysicalDevices");
    }
    for (uint32_t d = 0; d < count && !s->physical; d++) {
        uint32_t n = 0;
        s->vk.GetPhysicalDeviceQueueFamilyProperties(devices[d], &n, NULL);
        VkQueueFamilyProperties *queues = calloc(n ? n : 1, sizeof(*queues));
        if (!queues)
            continue;
        s->vk.GetPhysicalDeviceQueueFamilyProperties(devices[d], &n, queues);
        for (uint32_t q = 0; q < n; q++) {
            VkBool32 present = 0;
            s->vk.GetPhysicalDeviceSurfaceSupportKHR(devices[d], q, s->surface, &present);
            if (present &&
                (queues[q].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
                    (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
                s->physical = devices[d];
                s->family = q;
                break;
            }
        }
        free(queues);
    }
    free(devices);
    if (!s->physical)
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "No Vulkan graphics/compute/present queue");
    float priority = 1;
    VkDeviceQueueCreateInfo qi = {0};
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = s->family;
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    const char *swap = "VK_KHR_swapchain";
    VkDeviceCreateInfo di = {0};
    di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 1;
    di.ppEnabledExtensionNames = &swap;
    VK_CHECK(s->vk.CreateDevice(s->physical, &di, NULL, &s->device));
#define LOAD_D(name)                                                                               \
    do {                                                                                           \
        s->vk.name = (lui_PFN_vk##name)s->vk.GetDeviceProcAddr(s->device, "vk" #name);             \
        if (!s->vk.name)                                                                           \
            return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "Missing vk" #name);                       \
    } while (0)
#include "vk_load.inc"
#undef LOAD_D
#undef LOAD_I
    s->vk.GetDeviceQueue(s->device, s->family, 0, &s->queue);
    s->vk.GetPhysicalDeviceMemoryProperties(s->physical, &s->memory);
    VkPhysicalDeviceProperties properties;
    s->vk.GetPhysicalDeviceProperties(s->physical, &properties);
    s->max_width = properties.limits.maxImageDimension2D;
    if (s->max_width > properties.limits.maxFramebufferWidth)
        s->max_width = properties.limits.maxFramebufferWidth;
    if (s->max_width > properties.limits.maxViewportDimensions[0])
        s->max_width = properties.limits.maxViewportDimensions[0];
    s->max_height = properties.limits.maxImageDimension2D;
    if (s->max_height > properties.limits.maxFramebufferHeight)
        s->max_height = properties.limits.maxFramebufferHeight;
    if (s->max_height > properties.limits.maxViewportDimensions[1])
        s->max_height = properties.limits.maxViewportDimensions[1];
    g->caps.backend = LUI_GPU_VULKAN;
    g->caps.major = properties.apiVersion >> 22;
    g->caps.minor = (properties.apiVersion >> 12) & 1023;
    g->caps.compute = true;
    snprintf(g->caps.device, sizeof(g->caps.device), "%s", properties.deviceName);
    VkFormatProperties fp;
    s->vk.GetPhysicalDeviceFormatProperties(s->physical, VK_FORMAT_D32_SFLOAT, &fp);
    if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "D32 depth attachments unavailable");
    /* Both compositor input formats need sampled, linearly filtered color images. */
    const uint32_t color_features = 0x00000001 | 0x00000080 | 0x00001000;
    const VkFormat colors[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM};
    for (unsigned i = 0; i < 2; i++) {
        s->vk.GetPhysicalDeviceFormatProperties(s->physical, colors[i], &fp);
        if ((fp.optimalTilingFeatures & color_features) != color_features)
            return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE,
                                "Filtered Vulkan color attachments unavailable");
    }
    if (!pass_create(g, VK_FORMAT_R8G8B8A8_UNORM, true, &s->canvas_pass))
        return false;
    VkDescriptorSetLayoutBinding binding = {0};
    binding.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo dl = {0};
    dl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dl.bindingCount = 1;
    dl.pBindings = &binding;
    VK_CHECK(s->vk.CreateDescriptorSetLayout(s->device, &dl, NULL, &s->descriptor_layout));
    VkPipelineLayoutCreateInfo pl = {0};
    pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &s->descriptor_layout;
    VK_CHECK(s->vk.CreatePipelineLayout(s->device, &pl, NULL, &s->pipeline_layout));
    VkSamplerCreateInfo sampler = {0};
    sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK_CHECK(s->vk.CreateSampler(s->device, &sampler, NULL, &s->sampler));
    for (int i = 0; i < FRAMES; i++) {
        vk_frame *f = &s->frames[i];
        VkCommandPoolCreateInfo cp = {0};
        cp.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        cp.queueFamilyIndex = s->family;
        VK_CHECK(s->vk.CreateCommandPool(s->device, &cp, NULL, &f->pool));
        VkCommandBufferAllocateInfo ca = {0};
        ca.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ca.commandPool = f->pool;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ca.commandBufferCount = 1;
        VK_CHECK(s->vk.AllocateCommandBuffers(s->device, &ca, &f->command));
        VkFenceCreateInfo fi = {0};
        fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        VK_CHECK(s->vk.CreateFence(s->device, &fi, NULL, &f->fence));
        VkSemaphoreCreateInfo si = {0};
        si.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        VK_CHECK(s->vk.CreateSemaphore_(s->device, &si, NULL, &f->acquired));
    }
    g->frame.vk = &s->vk;
    g->frame.device = s->device;
    g->frame.physical_device = s->physical;
    g->frame.render_pass = s->canvas_pass;
    return swap_create(g);
}
#else
bool lui_gpu_vk_create(lui_gpu_state_t *g)
{
    return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "Vulkan support was disabled at build time");
}
#endif
