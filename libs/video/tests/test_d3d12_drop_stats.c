/* The retained D3D12 backend's draw guards and vertex budget.
 * A synthetic full buffer makes both upload paths truncate a draw without a
 * device, a window, or guest data. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../cellGcmSys.h"
#include "../rsx_d3d12_backend.c"

/* The fixture has no guest: none of these may be reached on its paths. */
u8* vm_base; u32 ppu_vm_size, ppu_hle_inject_base;
static void no_guest(const char* what) { fprintf(stderr, "FAIL fixture reached guest-side %s\n", what); exit(1); }
CellGcmDisplayInfo* cellGcmGetDisplayBufferByFlipIndex(u32 index) { (void)index; no_guest("display buffers"); return NULL; }
u32 cellGcmGetCurrentDisplayBufferId(void) { no_guest("display buffer id"); return 0; }
unsigned cellGcm_flip_request_count(void) { no_guest("flip count"); return 0; }
int cellGcm_current_scanout(u32* off, u32* pitch, u32* w, u32* h) { (void)off; (void)pitch; (void)w; (void)h; no_guest("scanout"); return 0; }
u32 cellGcmResolveOffset(u32 offset) { (void)offset; no_guest("offset"); return 0; }
u32 cellGcmResolveLocated(int location, u32 offset) { (void)location; (void)offset; no_guest("located offset"); return 0; }
u32 cellGcmResolveIO(u32 offset) { (void)offset; no_guest("IO offset"); return 0; }
int cellGcmOffsetIsDisplay(u32 offset) { (void)offset; no_guest("display offset"); return 0; }
int cellGcmTextureIsDisplay(u32 offset, u32 address, u32 width, u32 height, u32 pitch)
{
    (void)offset; (void)address; (void)width; (void)height; (void)pitch;
    no_guest("display texture"); return 0;
}
u32 rsx_find_vram_upload(u32 size) { (void)size; no_guest("vram upload"); return 0; }
void rsx_reset_upload_claims(void) { no_guest("upload claims"); }
u32 gcm_io_offset_to_ea(u32 offset) { (void)offset; no_guest("IO map"); return 0; }
void vm_write32(uint32_t a, uint32_t v) { (void)a; (void)v; no_guest("memory write"); }
void ps3_ms(const char* key) { (void)key; }
unsigned long long ps3_ms_now(void) { return 0; }

static int failures, checks;
#define CHECK(v, name) do { checks++; if (!(v)) { failures++; fprintf(stderr, "FAIL %s\n", name); } \
                            else fprintf(stderr, "ok   %s\n", name); } while (0)

int main(void)
{
    d3d12_draw_arrays(NULL, RSX_PRIMITIVE_TRIANGLES, 0, 3);
    d3d12_draw_indexed(NULL, RSX_PRIMITIVE_TRIANGLES, 0, 3);
    CHECK(s_req_draws == 0, "draw entry points reject calls before the pipeline is ready");

    /* A full vertex buffer clips the draw to zero without accessing guest
     * attributes or advancing the buffer. */
    static u8 mapped[3 * VP_VERT_STRIDE];
    static u8 guest;
    static rsx_state state;
    vm_base = &guest;
    state.vertex_attribs[0].enabled = 1;
    s_vertex_capacity = 3;
    s_d3d.vp_vb_mapped = mapped;
    s_d3d.vp_vb_offset = sizeof mapped;
    CHECK(upload_tris_vp(&state, 0, 3) == 0, "an array draw truncates at capacity");
    CHECK(upload_tris_vp_indexed(&state, 0, 3) == 0, "an indexed draw truncates at capacity");
    CHECK(s_req_verts == 6 && s_req_draws == 2 && s_drop_draws == 2, "both draws count toward the buffer budget");
    CHECK(s_d3d.vp_vb_offset == sizeof mapped, "truncated draws leave the buffer unchanged");
    fprintf(stderr, "%s (%d/%d)\n", failures ? "FAILED" : "PASS", checks - failures, checks);
    return failures ? 1 : 0;
}
