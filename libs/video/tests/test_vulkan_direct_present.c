/* Draw and present synthetic engine frames with and without continuous
 * readback, both synchronously and with the split begin/finish path. Capture
 * the actual offscreen presentation image through a test-owned staging
 * buffer so the readback-disabled path can be compared byte for byte. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../rsx_vulkan_backend.c"
#include <assert.h>
#include <time.h>

/* The pieces of the runtime the backend and the engine reach for, none of
 * which these frames use: no guest memory, no FIFO, no display buffers. */
u8* vm_base; u32 ppu_vm_size;
u32 cellGcmResolveLocated(int local, u32 offset) { (void)local; (void)offset; assert(!"no guest memory"); return 0; }
u32 cellGcmResolveIO(u32 offset) { (void)offset; assert(!"no guest IO"); return 0; }
void cellGcm_replay_display_buffers_to_engine(void) {}
static rsx_backend* s_fixture_backend;
void rsx_set_backend(rsx_backend* backend) { s_fixture_backend = backend; }
rsx_backend* rsx_get_backend(void) { return s_fixture_backend; }

static int failures, checks;
#define CHECK(v, name) do { checks++; if (!(v)) { failures++; fprintf(stderr, "FAIL %s\n", name); } } while (0)

static const char* VS =
    "struct VSIn { float4 a0 : ATTR0; float4 a1 : ATTR1; };\n"
    "struct VSOut { float4 pos : SV_Position; float4 col : TEXCOORD0; };\n"
    "VSOut main(VSIn i) { VSOut o; o.pos = float4(i.a0.xy, 0.5, 1.0); o.col = i.a1; return o; }\n";
static const char* PS =
    "struct VSOut { float4 pos : SV_Position; float4 col : TEXCOORD0; };\n"
    "float4 main(VSOut i) : SV_Target0 { return i.col; }\n";

enum { W = 640, H = 360 };

static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static int cmp_double(const void* a, const void* b) { double x = *(const double*)a, y = *(const double*)b; return (x > y) - (x < y); }

int main(int argc, char** argv)
{
    if (argc < 3 || argc > 6) {
        fprintf(stderr, "usage: %s LABEL OUT [FRAMES [DRAWS_PER_FRAME [FRAME_MS]]]\n", argv[0]);
        return 2;
    }
    const u32 frames = argc > 3 ? (u32)strtoul(argv[3], NULL, 0) : 24;
    const u32 draws  = argc > 4 ? (u32)strtoul(argv[4], NULL, 0) : 8;
    /* Optional pacing, so a window's vsync does not set the measured cost. */
    const double frame_ms = argc > 5 ? atof(argv[5]) : 0.0;
    if (!frames) return 2;
    setenv("PS3RECOMP_RSX_ENGINE", "dispatch", 1);
    setenv("PS3RECOMP_VK_GUEST_PROGRAMS", "1", 1);
    if (!getenv("PS3RECOMP_VK_WINDOW")) setenv("PS3RECOMP_VK_WINDOW", "0", 1);
    if (rsx_vulkan_backend_init(W, H, "direct present synthetic") != 0) {
        printf("SKIP: no Vulkan device\n");
        return 0;
    }
    CHECK(s_vk.eng_active, "the register-file engine drives the backend");
    CHECK(s_g.on, "guest programs (glslang) available");
    if (!s_vk.eng_active || !s_g.on) { rsx_vulkan_backend_shutdown(); return 1; }
    const char* split_env = getenv("PS3RECOMP_TEST_VK_SPLIT_PRESENT");
    const int split = split_env && !strcmp(split_env, "1");
    const int readback = s_vk.present_readback;

    const u32 rt = vk_eng_color_target_create(NULL, RSX_BE_FMT_R8G8B8A8, W, H, NULL, 0);
    rsx_be_render_state rs; memset(&rs, 0, sizeof rs);
    rs.color_mask = 0xFFFFFFFFu;
    rs.blend_enable = 1; rs.sf_rgb = rs.sf_a = 0x0302; rs.df_rgb = rs.df_a = 0x0303;
    rs.eq_rgb = rs.eq_a = 0x8006;   /* src alpha, one minus src alpha, add */
    rsx_vertex_layout_plan lp; memset(&lp, 0, sizeof lp);
    lp.mask = 3; lp.stride = 32; lp.count = 2;
    const u32 pipe = vk_eng_pipeline_create(NULL, VS, PS, &rs, &lp, 32, RSX_BE_FMT_R8G8B8A8, 1);
    CHECK(rt && pipe, "target and pipeline");
    if (!rt || !pipe) { rsx_vulkan_backend_shutdown(); return 1; }

    double* cost = calloc(frames, sizeof *cost);
    if (!cost) { rsx_vulkan_backend_shutdown(); return 1; }
    static float v[6 * 8];
    static const float p[6][2] = { {-1,-1},{1,-1},{-1,1},{1,-1},{1,1},{-1,1} };
    const double t0 = now_ms();
    for (u32 f = 0; f < frames; f++) {
        const double frame_start = now_ms();
        const float clear[4] = { (float)(f % 3) / 2.0f, 0.25f, 0.5f, 1.0f };
        vk_eng_clear_color(NULL, rt, clear);
        vk_eng_bind_targets(NULL, &rt, 1, 0);
        vk_eng_bind_pipeline(NULL, pipe);
        vk_eng_set_viewport(NULL, 0, 0, W, H);
        vk_eng_set_scissor(NULL, 0, 0, W, H);
        for (u32 d = 0; d < draws; d++) {
            const float c[4] = { (float)((f + d) % 7) / 6.0f, (float)(d % 5) / 4.0f, 0.125f, 0.25f };
            for (int i = 0; i < 6; i++) {
                v[i * 8] = p[i][0]; v[i * 8 + 1] = p[i][1]; v[i * 8 + 2] = 0; v[i * 8 + 3] = 1;
                memcpy(v + i * 8 + 4, c, 16);
            }
            vk_eng_draw(NULL, RSX_TOPOLOGY_TRIANGLES, v, 6, 32, NULL, 0);
        }
        const double s = now_ms();
        s_vk.present_split = split;
        vk_eng_present(NULL, rt);
        s_vk.present_split = 0;
        rsx_vulkan_backend_present_finish();
        cost[f] = now_ms() - s;
        while (now_ms() - frame_start < frame_ms) {
            struct timespec ts = { 0, 200000 };
            nanosleep(&ts, NULL);
        }
    }
    vk_eng_submit_and_wait(NULL, 0);
    const double total = now_ms() - t0;
    CHECK(s_vk.presented == frames, "every present counted");
    vk_device_idle();
    vk_present_wait_gpu();

    static u8 target[W * H * 4], out[W * H * 4];
    vk_eng_readback(NULL, rt, 0, 0, W, H, target, W * 4);
    vk_buffer capture = {0};
    int captured = 0;
    if (!vk_create_host_buffer(&capture, sizeof out, VK_BUFFER_USAGE_TRANSFER_DST_BIT) &&
        !vk_begin()) {
        vk_barrier_image(s_vk.color.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL);
        VkBufferImageCopy region = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                     .imageExtent = { W, H, 1 } };
        pvkCmdCopyImageToBuffer(s_vk.cmd, s_vk.color.img, VK_IMAGE_LAYOUT_GENERAL,
                                capture.buf, 1, &region);
        VkBufferMemoryBarrier host = { .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER,
            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .buffer = capture.buf, .size = VK_WHOLE_SIZE };
        pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
                              0, 0, NULL, 1, &host, 0, NULL);
        if (!vk_submit_and_wait()) {
            vk_invalidate(&capture);
            memcpy(out, capture.ptr, sizeof out);
            captured = 1;
        }
    }
    vk_destroy_buffer(&capture);
    CHECK(captured, "captured the offscreen presentation");
    CHECK(captured && !memcmp(out, target, sizeof out), "presented pixels equal the final draw target");

    const u8* center = out + ((size_t)(H / 2) * W + W / 2) * 4;
    const u32 rgb = ((u32)center[0] << 16) | ((u32)center[1] << 8) | center[2];
    CHECK(rgb != 0, "the rendered frame is not black");
    CHECK(rsx_vulkan_backend_presented_center() == (readback ? 0xFF000000u | rgb : 0u),
          "continuous readback reports the final center pixel only when enabled");

    FILE* fo = fopen(argv[2], "wb");
    CHECK(fo && fwrite(out, 1, sizeof out, fo) == sizeof out, "frame written");
    if (fo) fclose(fo);

    qsort(cost, frames, sizeof *cost, cmp_double);
    double sum = 0; for (u32 f = 0; f < frames; f++) sum += cost[f];
    printf("%s (%s): %u frames x %u draws at %ux%u, present call median %.1f us, p90 %.1f us, mean %.1f us; "
           "loop %.2f ms/frame\n", argv[1], split ? "split present" : readback ? "readback" : "readback disabled", frames, draws, W, H,
           cost[frames / 2] * 1e3, cost[frames * 9 / 10] * 1e3, sum / frames * 1e3, total / frames);
    free(cost);
    vk_eng_release(NULL, rt);
    vk_eng_pipeline_release(NULL, pipe);
    rsx_vulkan_backend_shutdown();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
