#include "ps3emu/host_controls.h"
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef volatile LONG host_atomic_int;
static int host_load(host_atomic_int* p){return (int)InterlockedCompareExchange(p,0,0);}
static void host_store(host_atomic_int* p,int value){InterlockedExchange(p,(LONG)value);}
#else
typedef int host_atomic_int;
static int host_load(host_atomic_int* p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
static void host_store(host_atomic_int* p,int value){__atomic_store_n(p,value,__ATOMIC_RELEASE);}
#endif

static host_atomic_int s_volume = 100;
static host_atomic_int s_frame_limit = -1;
static host_atomic_int s_fullscreen = -1;
int ps3_host_set_volume(unsigned value) {
    if(value>100)return 0;
    host_store(&s_volume,(int)value);return 1;
}
unsigned ps3_host_get_volume(void){return (unsigned)host_load(&s_volume);}
int ps3_host_set_frame_limit(unsigned value) {
    if(value!=0&&value!=30&&value!=60)return 0;
    host_store(&s_frame_limit,(int)value);return 1;
}
unsigned ps3_host_get_frame_limit(void){return (unsigned)host_load(&s_frame_limit);}
void ps3_host_set_fullscreen(int value){host_store(&s_fullscreen,value!=0);}
int ps3_host_get_fullscreen(void){return host_load(&s_fullscreen);}
/* One word, so the window thread never sees a torn width/height pair. */
static host_atomic_int s_window_size;
static host_atomic_int s_render_scale = 100;
int ps3_host_set_window_size(unsigned width,unsigned height) {
    if((width==0)!=(height==0)||width>PS3_HOST_MAX_WINDOW_EXTENT||height>PS3_HOST_MAX_WINDOW_EXTENT)return 0;
    host_store(&s_window_size,(int)((width<<16)|height));return 1;
}
void ps3_host_get_window_size(unsigned* width,unsigned* height) {
    const unsigned packed=(unsigned)host_load(&s_window_size);
    if(width)*width=packed>>16;
    if(height)*height=packed&0xFFFFu;
}
int ps3_host_set_render_scale(unsigned percent) {
    if(percent<100||percent>300)return 0;
    host_store(&s_render_scale,(int)percent);return 1;
}
unsigned ps3_host_get_render_scale(void){return (unsigned)host_load(&s_render_scale);}
static host_atomic_int s_upscaler; /* filter<<8 | sharpness */
int ps3_host_set_upscaler(unsigned filter,unsigned sharpness) {
    if(filter>PS3_HOST_UPSCALE_FSR1||sharpness>100)return 0;
    host_store(&s_upscaler,(int)((filter<<8)|sharpness));return 1;
}
void ps3_host_get_upscaler(unsigned* filter,unsigned* sharpness) {
    const unsigned packed=(unsigned)host_load(&s_upscaler);
    if(filter)*filter=packed>>8;
    if(sharpness)*sharpness=packed&0xFFu;
}
/* Written once before the renderer starts, read on its thread afterwards. */
static char s_texture_pack_dir[1024];
static host_atomic_int s_texture_pack_flags;
int ps3_host_set_texture_pack(const char* dir,unsigned flags) {
    if(flags&~(unsigned)(PS3_HOST_TEXPACK_REPLACE|PS3_HOST_TEXPACK_DUMP))return 0;
    const size_t n=dir?strlen(dir):0;
    if(n>=sizeof s_texture_pack_dir||(flags&&!n))return 0;
    memcpy(s_texture_pack_dir,dir?dir:"",n);s_texture_pack_dir[n]=0;
    host_store(&s_texture_pack_flags,(int)flags);return 1;
}
unsigned ps3_host_get_texture_pack(const char** dir) {
    if(dir)*dir=s_texture_pack_dir;
    return (unsigned)host_load(&s_texture_pack_flags);
}
static host_atomic_int s_texture_pack_generation;
void ps3_host_texture_pack_changed(void) {
#ifdef _WIN32
    InterlockedIncrement(&s_texture_pack_generation);
#else
    __atomic_add_fetch(&s_texture_pack_generation,1,__ATOMIC_ACQ_REL);
#endif
}
unsigned ps3_host_texture_pack_generation(void) {return (unsigned)host_load(&s_texture_pack_generation);}
static ps3_host_read_patch_fn s_read_patch;
void ps3_host_set_read_patch(ps3_host_read_patch_fn fn) {s_read_patch=fn;}
ps3_host_read_patch_fn ps3_host_get_read_patch(void) {return s_read_patch;}
/* num<<16|den in one word, so a present never sees half an update. */
static host_atomic_int s_present_aspect;
void ps3_host_set_present_aspect(unsigned num,unsigned den) {
    const int valid=num&&den&&num<=0x7FFF&&den<=0xFFFF;
    host_store(&s_present_aspect,valid?(int)(num<<16|den):0);
}
ps3_host_rect ps3_host_fit_rect(unsigned tw,unsigned th,unsigned sw,unsigned sh) {
    ps3_host_rect r={0,0,tw,th};
    const unsigned aspect=(unsigned)host_load(&s_present_aspect);
    if(aspect){sw=aspect>>16;sh=aspect&0xFFFF;}
    if(!tw||!th||!sw||!sh)return r;
    /* Compare tw/th with sw/sh in 64-bit integers: no rounding drift. */
    if((unsigned long long)tw*sh>(unsigned long long)th*sw) {
        r.width=(unsigned)(((unsigned long long)th*sw+sh/2)/sh);if(!r.width)r.width=1;
        r.x=(int)((tw-r.width)/2);
    } else {
        r.height=(unsigned)(((unsigned long long)tw*sh+sw/2)/sw);if(!r.height)r.height=1;
        r.y=(int)((th-r.height)/2);
    }
    return r;
}
void ps3_host_apply_volume(float* stereo,size_t frames,float* gain) {
    if(!stereo||!gain||!frames)return;
    const float target=(float)ps3_host_get_volume()/100.0f;
    if(*gain==1.0f&&target==1.0f)return; /* bit-preserving legacy/full-volume path */
    const float start=*gain;
    const float step=(target-start)/(float)frames;
    for(size_t i=0;i<frames;++i) {
        const float g=i+1==frames?target:start+step*(float)(i+1);
        stereo[i*2]*=g;stereo[i*2+1]*=g;
    }
    *gain=target;
}
/* One 64-bit word, so a reader never sees half a transition: running, it
 * holds the paused time to subtract; paused, the frozen value with
 * GUEST_FROZEN set. The frozen value sits a millisecond past the pause so a
 * reader that sampled the counter just before it cannot exceed it. */
#define GUEST_FROZEN (1ll<<62)
static host_atomic_int s_paused;
#ifdef _WIN32
static volatile LONG64 s_guest_clock;
static SRWLOCK s_pause_lock=SRWLOCK_INIT;
static int64_t host_counter(void){LARGE_INTEGER q;QueryPerformanceCounter(&q);return q.QuadPart;}
static int64_t host_counter_ms(void){LARGE_INTEGER f;QueryPerformanceFrequency(&f);return f.QuadPart/1000;}
static int64_t guest_clock_load(void){return InterlockedCompareExchange64(&s_guest_clock,0,0);}
static void guest_clock_store(int64_t v){InterlockedExchange64(&s_guest_clock,v);}
#define PAUSE_LOCK() AcquireSRWLockExclusive(&s_pause_lock)
#define PAUSE_UNLOCK() ReleaseSRWLockExclusive(&s_pause_lock)
#else
#include <pthread.h>
#include <time.h>
static int64_t s_guest_clock;
static pthread_mutex_t s_pause_lock=PTHREAD_MUTEX_INITIALIZER;
static int64_t host_counter(void)
{
#ifdef __APPLE__
    return (int64_t)clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec;
#endif
}
static int64_t host_counter_ms(void){return 1000000;}
static int64_t guest_clock_load(void){return __atomic_load_n(&s_guest_clock,__ATOMIC_ACQUIRE);}
static void guest_clock_store(int64_t v){__atomic_store_n(&s_guest_clock,v,__ATOMIC_RELEASE);}
#define PAUSE_LOCK() pthread_mutex_lock(&s_pause_lock)
#define PAUSE_UNLOCK() pthread_mutex_unlock(&s_pause_lock)
#endif
int64_t ps3_host_guest_counter(void) {
    const int64_t state=guest_clock_load(); /* before the counter: see above */
    if(state&GUEST_FROZEN)return state&~GUEST_FROZEN;
    return host_counter()-state;
}
void ps3_host_set_paused(int paused) {
    paused=paused!=0;
    PAUSE_LOCK();
    if(paused!=host_load(&s_paused)) {
        const int64_t state=guest_clock_load();
        if(paused) guest_clock_store(GUEST_FROZEN|(host_counter()+host_counter_ms()-state));
        else {
            const int64_t frozen=state&~GUEST_FROZEN;
            int64_t now=host_counter();
            while(now<frozen)now=host_counter(); /* only within a millisecond of pausing */
            guest_clock_store(now-frozen);
        }
        host_store(&s_paused,paused);
    }
    PAUSE_UNLOCK();
}
int ps3_host_get_paused(void){return host_load(&s_paused);}

uint64_t ps3_host_frame_deadline(ps3_host_pacer* p,uint64_t now,unsigned fps) {
    if(!p)return now;
    if(fps!=30&&fps!=60){p->next_ns=0;p->fps=fps;return now;}
    const uint64_t period=1000000000ull/fps;
    if(p->fps!=fps||!p->next_ns||now>=p->next_ns) {
        p->fps=fps;p->next_ns=now+period;return now;
    }
    const uint64_t due=p->next_ns;p->next_ns=due+period;return due;
}
