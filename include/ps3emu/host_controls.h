#ifndef PS3RECOMP_HOST_CONTROLS_H
#define PS3RECOMP_HOST_CONTROLS_H
/* Host-only runtime preferences. Never guest APIs or game ABI replacements.
 * Defaults preserve existing SDK behaviour until the embedding port opts in. */
#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define PS3_HOST_LEGACY_FRAME_LIMIT UINT32_MAX
int ps3_host_set_volume(unsigned percent); /* 0..100; never changes device pacing */
unsigned ps3_host_get_volume(void);
int ps3_host_set_frame_limit(unsigned fps); /* 0, 30 or 60; legacy initial value above */
unsigned ps3_host_get_frame_limit(void);
void ps3_host_set_fullscreen(int enabled);
int ps3_host_get_fullscreen(void); /* -1 initially: keep backend's existing mode */
/* Display (window/swapchain) size, separate from the internal render size.
 * Windowed client size in physical pixels; 0x0 keeps the backend's default.
 * The backend fits it to the monitor's work area and letterboxes the image.
 * Live: the window thread polls it like the fullscreen flag. */
#define PS3_HOST_MAX_WINDOW_EXTENT 7680u
int ps3_host_set_window_size(unsigned width,unsigned height); /* 0 on invalid */
void ps3_host_get_window_size(unsigned* width,unsigned* height);
/* Internal rendering resolution, percent of the guest's surface sizes
 * (100..300). Read once when the backend creates its targets: set it before
 * backend initialization. Later changes apply after a restart. */
int ps3_host_set_render_scale(unsigned percent);
unsigned ps3_host_get_render_scale(void);
/* How the finished frame reaches the window. FSR 1 (EASU + RCAS) applies
 * only when the output rectangle is larger than the internal resolution;
 * otherwise, and if the backend cannot build it, the frame is bilinear.
 * sharpness 0..100 (RCAS 2..0 stops). Live: read at every present. */
enum { PS3_HOST_UPSCALE_BILINEAR = 0, PS3_HOST_UPSCALE_FSR1 = 1 };
int ps3_host_set_upscaler(unsigned filter,unsigned sharpness); /* 0 on invalid */
void ps3_host_get_upscaler(unsigned* filter,unsigned* sharpness);
/* Texture packs (rsx_texture_pack.h). dir is UTF-8 and holds replace/ and
 * dump/; REPLACE loads replace/<id>.png in place of matching guest
 * textures, DUMP writes each new 2D colour texture to dump/<id>.png. Set
 * before backend initialization; later changes apply after a restart. */
enum { PS3_HOST_TEXPACK_REPLACE = 1, PS3_HOST_TEXPACK_DUMP = 2 };
int ps3_host_set_texture_pack(const char* dir,unsigned flags); /* 0 on invalid */
unsigned ps3_host_get_texture_pack(const char** dir);
/* Any thread: files were added to replace/ while running. The renderer
 * rescans it before its next texture upload; a texture already uploaded
 * picks its replacement up the next time the game uploads it. */
void ps3_host_texture_pack_changed(void);
unsigned ps3_host_texture_pack_generation(void);
/* Destination rectangle that fits a source aspect ratio into a target,
 * centred, with bars on the remaining sides. Never larger than the target. */
typedef struct ps3_host_rect {int x,y;unsigned width,height;} ps3_host_rect;
ps3_host_rect ps3_host_fit_rect(unsigned target_w,unsigned target_h,unsigned source_w,unsigned source_h);
/* The port widened the game's own camera to another shape (21:9, 32:9):
 * fit_rect then fits num:den instead of the source surface's aspect, so the
 * picture keeps its proportions in any window. 0:0 restores the source aspect. */
void ps3_host_set_present_aspect(unsigned num,unsigned den);
/* Optional port hook run on the host bytes of every guest file read (cellFs),
 * with the file offset they came from. It may rewrite them in place. */
typedef void (*ps3_host_read_patch_fn)(uint64_t file_offset,uint8_t* data,size_t bytes);
void ps3_host_set_read_patch(ps3_host_read_patch_fn fn);
ps3_host_read_patch_fn ps3_host_get_read_patch(void);
/* Single mixer consumer; ramp changes over one block to avoid a hard edge.
 * gain belongs to that consumer, not to the settings-writer thread. */
void ps3_host_apply_volume(float* stereo,size_t frames,float* gain);

/* Host pause (an in-game PC menu). The embedding port stops the guest's
 * vblank/flip clock itself; these hold the audio mixer and freeze the guest
 * clocks so no timer runs while paused and none jumps on resume. */
void ps3_host_set_paused(int paused);
int ps3_host_get_paused(void);
/* Guest clocks read the host counter through this (QueryPerformanceCounter
 * units on Windows, CLOCK_MONOTONIC ns elsewhere): paused time is excluded,
 * the value is frozen while paused and never runs backwards. */
int64_t ps3_host_guest_counter(void);

typedef struct ps3_host_pacer {uint64_t next_ns;unsigned fps;} ps3_host_pacer;
/* Pure deadline arithmetic. Zero means no wait; never accumulate catch-up debt. */
uint64_t ps3_host_frame_deadline(ps3_host_pacer*,uint64_t now_ns,unsigned fps);
/* The embedding port applies its 30/60 FPS cap by holding a flip's present and
 * the FIFO drain behind it until the frame is due, while vblank keeps ticking.
 * Sleeping in present instead stalled both and cost whole vblanks. */
#ifdef __cplusplus
}
#endif
#endif
