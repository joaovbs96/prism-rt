#pragma once

// For tests of what draws with OpenGL, without a display.

#include <functional>
#include <stdexcept>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#define EGL_NO_X11
#include <EGL/egl.h>
#include <EGL/eglext.h>
#endif

// An OpenGL context of its own, in a window that is never shown (Windows) or without a surface, on the
// first graphics card that `accept` takes: it gets the card's 16 bytes of identity.
#if defined(_WIN32)
class GlContext {
public:
    explicit GlContext(std::function<bool(unsigned char const*)> const&)
    {
        m_window = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 16, 16, nullptr, nullptr, nullptr, nullptr);
        m_dc = GetDC(m_window);
        PIXELFORMATDESCRIPTOR format = {sizeof(PIXELFORMATDESCRIPTOR), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL,
                                        PFD_TYPE_RGBA, 32};
        SetPixelFormat(m_dc, ChoosePixelFormat(m_dc, &format), &format);
        m_context = wglCreateContext(m_dc);
        Current(true);
        if (!m_context) throw std::runtime_error("no OpenGL context");
    }
    ~GlContext()
    {
        Current(false);
        wglDeleteContext(m_context);
        ReleaseDC(m_window, m_dc);
        DestroyWindow(m_window);
    }
    // False without such a context.
    bool Current(bool on) { return wglMakeCurrent(on ? m_dc : nullptr, on ? m_context : nullptr) != 0; }

private:
    HWND m_window = nullptr;
    HDC m_dc = nullptr;
    HGLRC m_context = nullptr;
};
#else
class GlContext {
public:
    explicit GlContext(std::function<bool(unsigned char const*)> const& accept)
    {
        const auto queryDevices = Function<PFNEGLQUERYDEVICESEXTPROC>("eglQueryDevicesEXT");
        const auto platformDisplay = Function<PFNEGLGETPLATFORMDISPLAYEXTPROC>("eglGetPlatformDisplayEXT");
        EGLDeviceEXT devices[16] = {};
        EGLint count = 0;
        if (!queryDevices || !platformDisplay || !queryDevices(16, devices, &count)) count = 0;
        for (EGLint i = 0; i < count; ++i) {
            if (Start(platformDisplay(EGL_PLATFORM_DEVICE_EXT, devices[i], nullptr)) && RunsOn(accept)) return;
            End();
        }
    }
    ~GlContext() { End(); }
    GlContext(GlContext const&) = delete;
    // False without such a context.
    bool Current(bool on)
    {
        return m_context && eglMakeCurrent(m_display, EGL_NO_SURFACE, EGL_NO_SURFACE, on ? m_context : EGL_NO_CONTEXT);
    }

private:
    template <typename T>
    static T Function(const char* name) { return reinterpret_cast<T>(eglGetProcAddress(name)); }

    bool Start(EGLDisplay display)
    {
        if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr)) return false;
        m_display = display;
        const EGLint wanted[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
        const EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5,
                                  EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_COMPATIBILITY_PROFILE_BIT, EGL_NONE};
        EGLConfig config = nullptr;
        EGLint count = 0;
        if (!eglChooseConfig(display, wanted, &config, 1, &count) || count != 1 || !eglBindAPI(EGL_OPENGL_API)) return false;
        m_context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
        return m_context && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, m_context);
    }
    static bool RunsOn(std::function<bool(unsigned char const*)> const& accept)
    {
        const auto integers = Function<void (*)(unsigned, int*)>("glGetIntegerv");
        const auto uuid = Function<void (*)(unsigned, unsigned, unsigned char*)>("glGetUnsignedBytei_vEXT");
        constexpr unsigned kCount = 0x9596, kDevice = 0x9597; // GL_NUM_DEVICE_UUIDS_EXT, GL_DEVICE_UUID_EXT
        int count = 0;
        if (integers && uuid) integers(kCount, &count);
        for (int i = 0; i < count; ++i) {
            unsigned char device[16] = {};
            uuid(kDevice, unsigned(i), device);
            if (accept(device)) return true;
        }
        return false;
    }
    void End()
    {
        if (m_display == EGL_NO_DISPLAY) return;
        if (m_context && eglGetCurrentContext() == m_context) Current(false);
        if (m_context) eglDestroyContext(m_display, m_context);
        // The display stays: another context on this card shares it.
        m_context = EGL_NO_CONTEXT;
        m_display = EGL_NO_DISPLAY;
    }

    EGLDisplay m_display = EGL_NO_DISPLAY;
    EGLContext m_context = EGL_NO_CONTEXT;
};
#endif
