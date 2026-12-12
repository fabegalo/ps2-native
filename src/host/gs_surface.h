#pragma once
#include "context.hpp"

// A child drawable keeps the host's OpenGL window and input ownership intact.
class GsSurface {
public:
    static const char* extension();
    VkSurfaceKHR open(VkInstance instance, void* window, unsigned width, unsigned height);
    void resize(unsigned width, unsigned height);
    ~GsSurface();
private:
    void* handle_ = nullptr;
    void* display_ = nullptr;
};
