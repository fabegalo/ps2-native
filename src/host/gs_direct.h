#pragma once
#include "gs_surface.h"
#include "device.hpp"
#include "semaphore.hpp"
#include <algorithm>
#include <stdexcept>
#include <vector>

// Called only on the window thread under the same device lock as GS submission.
class GsDirect {
    Vulkan::Context& context;
    Vulkan::Device& device;
    GsSurface window;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkSwapchainKHR chain = VK_NULL_HANDLE;
    VkExtent2D extent{};
    std::vector<VkImage> images;
    std::vector<Vulkan::Semaphore> ready;
    bool stale = true;
    static constexpr auto queue = Vulkan::QUEUE_INDEX_GRAPHICS;

    static void check(VkResult result, const char* message) {
        if (result != VK_SUCCESS)
            throw std::runtime_error(std::string(message) + " (VkResult " + std::to_string(result) + ")");
    }
    void reset() {
        if (!chain) return;
        device.wait_idle();
        ready.clear();
        device.get_device_table().vkDestroySwapchainKHR(device.get_device(), chain, nullptr);
        chain = VK_NULL_HANDLE;
    }
    bool configure(unsigned w, unsigned h) {
        reset();
        window.resize(w, h);
        VkSurfaceCapabilitiesKHR caps{};
        const auto gpu = context.get_gpu();
        check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps), "GS surface capabilities");
        if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
            !(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ||
            !(caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR))
            throw std::runtime_error("GS surface requires opaque unrotated transfer output");
        extent = caps.currentExtent;
        if (extent.width == UINT32_MAX)
            extent = {std::clamp(w, caps.minImageExtent.width, caps.maxImageExtent.width),
                      std::clamp(h, caps.minImageExtent.height, caps.maxImageExtent.height)};
        if (!extent.width || !extent.height) return false;
        uint32_t count = 0;
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, nullptr), "GS surface format count");
        std::vector<VkSurfaceFormatKHR> formats(count);
        check(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats.data()), "GS surface formats");
        VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
        for (auto format : formats) {
            if (format.colorSpace != VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ||
                (format.format != VK_FORMAT_R8G8B8A8_UNORM && format.format != VK_FORMAT_B8G8R8A8_UNORM)) continue;
            VkFormatProperties properties{};
            vkGetPhysicalDeviceFormatProperties(gpu, format.format, &properties);
            if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) {
                info.imageFormat = format.format;
                break;
            }
        }
        if (!info.imageFormat) throw std::runtime_error("No unorm GS blit destination");
        info.surface = surface;
        info.minImageCount = std::max(2u, caps.minImageCount);
        if (caps.maxImageCount) info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
        info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        info.imageExtent = extent;
        info.imageArrayLayers = 1;
        info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
        info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
        info.clipped = VK_TRUE;
        const auto& vk = device.get_device_table();
        auto d = device.get_device();
        check(vk.vkCreateSwapchainKHR(d, &info, nullptr, &chain), "GS swapchain");
        check(vk.vkGetSwapchainImagesKHR(d, chain, &count, nullptr), "GS swapchain image count");
        images.resize(count);
        check(vk.vkGetSwapchainImagesKHR(d, chain, &count, images.data()), "GS swapchain images");
        ready.resize(count);
        stale = false;
        return true;
    }
public:
    GsDirect(Vulkan::Context& c, Vulkan::Device& d) : context(c), device(d) {}
    ~GsDirect() {
        reset();
        if (surface) vkDestroySurfaceKHR(context.get_instance(), surface, nullptr);
    }
    void present(void* handle, unsigned w, unsigned h, const Vulkan::Image* source) {
        if (!w || !h) return; // minimized
        const auto& queues = context.get_queue_info();
        if (!surface) {
            surface = window.open(context.get_instance(), handle, w, h);
            VkBool32 supported = VK_FALSE;
            check(vkGetPhysicalDeviceSurfaceSupportKHR(context.get_gpu(), queues.family_indices[queue],
                                                       surface, &supported), "GS queue support");
            if (!supported) throw std::runtime_error("GS graphics queue cannot present to this window");
        }
        if ((stale || w != extent.width || h != extent.height) && !configure(w, h)) return;
        const auto& vk = device.get_device_table();
        auto acquire = device.request_legacy_semaphore();
        uint32_t index = 0;
        auto result = vk.vkAcquireNextImageKHR(device.get_device(), chain, 1000000000ull,
                                               acquire->get_semaphore(), VK_NULL_HANDLE, &index);
        if (result == VK_ERROR_OUT_OF_DATE_KHR) { stale = true; return; }
        stale = result == VK_SUBOPTIMAL_KHR;
        if (!stale) check(result, "Acquire GS drawable");
        acquire->signal_external();
        acquire->set_signal_is_foreign_queue();
        using Type = Vulkan::CommandBuffer::Type;
        device.add_wait_semaphore(Type::Generic, std::move(acquire), VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, true);
        auto cmd = device.request_command_buffer();
        auto raw = cmd->get_command_buffer();
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.image = images[index];
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        auto transition = [&] {
            vk.vkCmdPipelineBarrier(raw, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                    0, 0, nullptr, 0, nullptr, 1, &barrier);
        };
        transition();
        VkClearColorValue black{};
        black.float32[3] = 1.f;
        vk.vkCmdClearColorImage(raw, barrier.image, barrier.newLayout, &black, 1, &barrier.subresourceRange);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.oldLayout = barrier.newLayout;
        if (source) {
            transition();
            const int width = int(extent.width), height = int(extent.height);
            const int dh = std::max(1, std::min(height, width * 3 / 4));
            const int dw = std::max(1, std::min(width, height * 4 / 3));
            const int x = (width - dw) / 2, y = (height - dh) / 2;
            VkImageBlit blit{};
            blit.srcSubresource = blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            blit.srcOffsets[1] = {int(source->get_width()), int(source->get_height()), 1};
            blit.dstOffsets[0] = {x, y, 0};
            blit.dstOffsets[1] = {x + dw, y + dh, 1};
            vk.vkCmdBlitImage(raw, source->get_image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              barrier.image, barrier.newLayout, 1, &blit, VK_FILTER_NEAREST);
        }
        barrier.dstAccessMask = 0;
        barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        transition();
        device.submit(cmd);
        // An acquired image's previous presentation has consumed its semaphore.
        auto& signal = ready[index];
        if (!signal) signal = device.request_legacy_semaphore();
        device.submit_empty(Type::Generic, nullptr, signal.get());
        VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        info.waitSemaphoreCount = info.swapchainCount = 1;
        info.pWaitSemaphores = &signal->get_semaphore();
        info.pSwapchains = &chain;
        info.pImageIndices = &index;
        result = vk.vkQueuePresentKHR(queues.queues[queue], &info);
        signal->wait_external();
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) stale = true;
        else check(result, "Present GS drawable");
    }
};
