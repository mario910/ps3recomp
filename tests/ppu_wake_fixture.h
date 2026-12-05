/* Fixtures that use guest stores without linking the Windows timer service.
 * These tests do not register a guest wait address. Include in one source
 * file per test executable. */
#ifndef PS3RECOMP_TEST_PPU_WAKE_FIXTURE_H
#define PS3RECOMP_TEST_PPU_WAKE_FIXTURE_H
#ifdef _WIN32
#include <stdint.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

volatile uint32_t g_ppu_wake_ea[2] = {UINT32_MAX, UINT32_MAX};

void ps3_wake_address_hle(uint32_t addr)
{
    (void)addr;
    abort();
}

#ifdef __cplusplus
}
#endif
#endif
#endif
