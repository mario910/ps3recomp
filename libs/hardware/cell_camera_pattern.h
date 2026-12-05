#ifndef CELL_CAMERA_PATTERN_H
#define CELL_CAMERA_PATTERN_H

#include <stdint.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

/* A single immutable background keeps the frame copy cheap without putting
 * 300 KiB of static TLS on every host thread, including SDL audio threads. */
static unsigned char camera_background[640 * 480];

static void camera_background_init(void)
{
    for (unsigned y = 0; y < 480; ++y) {
        for (unsigned x = 0; x < 640; ++x) {
            unsigned r = x * 255 / 640;
            unsigned g = y * 255 / 480;
            unsigned b = 255 - r;
            camera_background[y * 640 + x] = (unsigned char)((y & 1) ?
                ((x & 1) ? g : b) : ((x & 1) ? r : g));
        }
    }
}

#ifdef _WIN32
static INIT_ONCE camera_background_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK camera_background_init_win32(PINIT_ONCE once, PVOID param, PVOID* context)
{
    (void)once;
    (void)param;
    (void)context;
    camera_background_init();
    return TRUE;
}
#else
static pthread_once_t camera_background_once = PTHREAD_ONCE_INIT;
#endif

static inline void camera_pattern_fill(unsigned char* dst, uint32_t frame)
{
#ifdef _WIN32
    InitOnceExecuteOnce(&camera_background_once, camera_background_init_win32, NULL, NULL);
#else
    pthread_once(&camera_background_once, camera_background_init);
#endif

    memcpy(dst, camera_background, sizeof camera_background);
    unsigned bx = (frame * 5u) % (640 - 96);
    unsigned by = (frame * 3u) % (480 - 96);
    for (unsigned y = by; y < by + 96; ++y)
        memset(dst + y * 640 + bx, 250, 96);
}
#endif
