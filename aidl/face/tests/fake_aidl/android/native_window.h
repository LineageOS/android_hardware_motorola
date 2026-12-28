#pragma once
// Stub mirroring the few NDK window calls PreviewRenderer uses.
#include <cstdint>
struct ANativeWindow;
struct ARect {
    int32_t left, top, right, bottom;
};
struct ANativeWindow_Buffer {
    int32_t width, height, stride, format;
    void* bits;
    uint32_t reserved[6];
};
enum { WINDOW_FORMAT_RGBA_8888 = 1, WINDOW_FORMAT_RGBX_8888 = 2, WINDOW_FORMAT_RGB_565 = 4 };
int32_t ANativeWindow_lock(ANativeWindow* window, ANativeWindow_Buffer* outBuffer, ARect* dirty);
int32_t ANativeWindow_unlockAndPost(ANativeWindow* window);
int32_t ANativeWindow_setBuffersGeometry(ANativeWindow* window, int32_t w, int32_t h, int32_t fmt);
void ANativeWindow_acquire(ANativeWindow* window);
void ANativeWindow_release(ANativeWindow* window);
