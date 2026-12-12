#include "gs_surface.h"
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>
#include <vulkan/vulkan_metal.h>
#elif defined(PS2N_X11_SURFACE)
#include <X11/Xlib.h>
#include <vulkan/vulkan_xlib.h>
struct GLFWwindow;
extern "C" Window glfwGetX11Window(GLFWwindow*);
extern "C" Display* glfwGetX11Display();
#endif

const char* GsSurface::extension() {
#ifdef _WIN32
    return VK_KHR_WIN32_SURFACE_EXTENSION_NAME;
#elif defined(__APPLE__)
    return VK_EXT_METAL_SURFACE_EXTENSION_NAME;
#elif defined(PS2N_X11_SURFACE)
    return VK_KHR_XLIB_SURFACE_EXTENSION_NAME;
#else
    throw std::runtime_error("No direct GS window adapter in this build");
#endif
}

VkSurfaceKHR GsSurface::open(VkInstance instance, void* window, unsigned width, unsigned height) {
    if (!window || handle_) throw std::runtime_error("Invalid GS window");
    VkSurfaceKHR surface = VK_NULL_HANDLE;
#ifdef _WIN32
    const auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(
        vkGetInstanceProcAddr(instance, "vkCreateWin32SurfaceKHR"));
    VkWin32SurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    info.hinstance = GetModuleHandleW(nullptr);
    info.hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, L"STATIC", L"",
        WS_CHILD | WS_VISIBLE | WS_DISABLED, 0, 0, width, height, static_cast<HWND>(window),
        nullptr, info.hinstance, nullptr);
    handle_ = info.hwnd;
#elif defined(__APPLE__)
    const auto create = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateMetalSurfaceEXT"));
    VkMetalSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT};
    NSView* view = [(NSWindow*)window contentView];
    [view setWantsLayer:YES];
    CAMetalLayer* layer = [[CAMetalLayer alloc] init];
    layer.frame = view.bounds;
    layer.contentsScale = view.window.backingScaleFactor;
    layer.drawableSize = CGSizeMake(width, height);
    layer.autoresizingMask = kCALayerWidthSizable | kCALayerHeightSizable;
    [view.layer addSublayer:layer];
    handle_ = layer;
    info.pLayer = layer;
#elif defined(PS2N_X11_SURFACE)
    const auto create = reinterpret_cast<PFN_vkCreateXlibSurfaceKHR>(
        vkGetInstanceProcAddr(instance, "vkCreateXlibSurfaceKHR"));
    VkXlibSurfaceCreateInfoKHR info{VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR};
    auto* glfwDisplay = glfwGetX11Display();
    if (!glfwDisplay) throw std::runtime_error("Direct GS presentation requires X11");
    auto parent = glfwGetX11Window(static_cast<GLFWwindow*>(window));
    auto* display = XOpenDisplay(DisplayString(glfwDisplay));
    if (!display) throw std::runtime_error("Cannot open GS X11 connection");
    display_ = display;
    info.dpy = display;
    info.window = XCreateSimpleWindow(display, parent, 0, 0, width, height, 0, 0, 0);
    handle_ = reinterpret_cast<void*>(info.window);
    XMapWindow(display, info.window);
    XSync(display, False);
#endif
#if defined(_WIN32) || defined(__APPLE__) || defined(PS2N_X11_SURFACE)
    if (!handle_ || !create || create(instance, &info, nullptr, &surface) != VK_SUCCESS)
        throw std::runtime_error("Failed to create direct GS surface");
#else
    throw std::runtime_error("Direct GS surface unavailable");
#endif
    return surface;
}

void GsSurface::resize(unsigned width, unsigned height) {
#ifdef _WIN32
    if (!SetWindowPos(static_cast<HWND>(handle_), nullptr, 0, 0, width, height, SWP_NOACTIVATE | SWP_NOZORDER))
        throw std::runtime_error("Cannot resize GS window");
#elif defined(__APPLE__)
    [(CAMetalLayer*)handle_ setDrawableSize:CGSizeMake(width, height)];
#elif defined(PS2N_X11_SURFACE)
    auto* display = static_cast<Display*>(display_);
    XResizeWindow(display, reinterpret_cast<Window>(handle_), width, height);
    XSync(display, False);
#endif
}

GsSurface::~GsSurface() {
#ifdef _WIN32
    if (handle_ && IsWindow(static_cast<HWND>(handle_))) DestroyWindow(static_cast<HWND>(handle_));
#elif defined(__APPLE__)
    [(CAMetalLayer*)handle_ removeFromSuperlayer];
    [(CAMetalLayer*)handle_ release];
#elif defined(PS2N_X11_SURFACE)
    if (display_) XCloseDisplay(static_cast<Display*>(display_));
#endif
}
