/* Synthetic taskset requeue boundary. The driver inserts the unchanged production
 * ELF parser and scheduler functions; only host dispatch is intercepted so no
 * SPU thread or original title image is required. */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int32_t LONG;
static LONG InterlockedExchange(volatile LONG* value, LONG replacement)
{ LONG old = *value; *value = replacement; return old; }
static void Sleep(unsigned ms) { (void)ms; }
/* Diagnostics are outside this single-threaded scheduler fixture's contract. */
static int async_log_message(unsigned stage, int image) { (void)stage; (void)image; return 0; }
uint8_t* vm_base;
uint32_t g_ydkj_real_taskset_ea, g_ydkj_real_taskid;
static unsigned dispatches;
static const uint8_t* dispatched_image;
static uint32_t dispatched_size, dispatched_context;
/* The scheduler updates the taskset's bitset line under the lock-line lock;
 * single-threaded here, so the lock and the coherency note are no-ops. */
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void spu_coh_notify_write(uint32_t ea) { (void)ea; }
static int spu_workload_dispatch_async(const uint8_t* image, uint32_t size, uint32_t context)
{
    dispatches++; dispatched_image = image; dispatched_size = size;
    dispatched_context = context; return 1;
}
/* A task that exits leaves the set of tasks that work in signal rounds. */
void spu_taskset_round_drop(uint32_t taskset_ea, uint32_t task)
{ (void)taskset_ea; (void)task; }
/* PRODUCTION_FUNCTIONS */
static unsigned passed, failed;
#define CHECK(test, message) do { if (test) passed++; else { failed++; fprintf(stderr, "FAIL: %s\n", message); } } while (0)
enum { TASKSET = 0x10000, ELF = 0x30000, CONTEXT = 0x50000 };
static void be16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static void be32(uint8_t* p, uint32_t v)
{ p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void setup(uint32_t flags, int pending)
{
    memset(vm_base, 0, 0x400000); memset(s_ts_run, 0, sizeof(s_ts_run));
    s_ts_lock = 0; dispatches = 0; dispatched_image = NULL;
    dispatched_size = dispatched_context = 0;
    g_ydkj_real_taskset_ea = g_ydkj_real_taskid = 0;
    uint8_t* image = vm_base + ELF;
    memcpy(image, "\177ELF", 4); image[4] = 1; image[5] = 2; image[6] = 1;
    be16(image + 0x10, 2); be16(image + 0x12, 23); be32(image + 0x14, 1);
    be32(image + 0x18, 0x3000); be32(image + 0x1C, 52);
    be16(image + 0x28, 52); be16(image + 0x2A, 32); be16(image + 0x2C, 1);
    be32(image + 52, 1); be32(image + 56, 84); be32(image + 60, 0x3000);
    be32(image + 68, 16); be32(image + 72, 16); be32(image + 76, 5);
    be32(image + 80, 16); memset(image + 84, 0x5A, 16);
    uint8_t* ts = vm_base + TASKSET;
    ts[pending ? 0x20 : 0x10] = 0x80; ts[0x30] = 0x80;
    be32(ts + 0x80 + 0x14, ELF | flags);
    be32(ts + 0x80 + 0x1C, CONTEXT);
    /* Unrelated TaskInfo metadata must survive address normalization. */
    be32(ts + 0x80, 0x11223344); be32(ts + 0x90, 0xAABBCCDD);
}
static void check_registry_lifetime(void)
{
    setup(0, 1);
    CHECK(spu_taskset_reserve(TASKSET) == 1, "taskset reserves a slot");
    CHECK(spu_taskset_reserve(TASKSET) == 0, "duplicate reservation is refused");
    CHECK(!spu_taskset_unregister(TASKSET, NULL), "initializing taskset cannot be destroyed");
    spu_taskset_start_pending(TASKSET);
    CHECK(dispatches == 0, "unpublished taskset cannot start tasks");
    spu_taskset_cancel(TASKSET);
    CHECK(spu_taskset_reserve(TASKSET) == 1, "failed initialization releases its reservation");
    spu_taskset_publish(TASKSET, 0);
    CHECK(spu_taskset_begin_create(TASKSET), "published taskset accepts task creation");
    CHECK(!spu_taskset_unregister(TASKSET, NULL), "in-flight task creation prevents destruction");
    spu_taskset_end_create(TASKSET);
    spu_taskset_start_pending(TASKSET);
    CHECK(dispatches == 1, "published taskset starts a ready task");
    CHECK(!spu_taskset_unregister(TASKSET, NULL), "live task prevents destruction");
    spu_taskset_clear_running(TASKSET, 0);
    CHECK(spu_taskset_unregister(TASKSET, NULL), "idle taskset releases its slot");
    spu_taskset_start_pending(TASKSET);
    CHECK(dispatches == 1, "destroyed taskset ignores new notifications");

    for (unsigned i = 0; i < 64; ++i) {
        const uint32_t ea = TASKSET + i * 0x3000u;
        CHECK(spu_taskset_reserve(ea) == 1, "historical taskset addresses do not exhaust the table");
        spu_taskset_publish(ea, 1);
        spu_taskset2_set_exit(ea, 0, 1, 0x1234);
        CHECK(vm_base[ea + 0x198F] == 2, "Taskset2 exits are recorded while live");
        uint32_t flags[2] = {0, 0};
        be32(vm_base + ea + 0x1898, 31);
        be32(vm_base + ea + 0x189C, 32);
        CHECK(spu_taskset_unregister(ea, flags), "Taskset2 releases its slot");
        CHECK(flags[0] == 31 && flags[1] == 32, "destroy retrieves both Taskset2 event flags");
        CHECK(spu_taskset_reserve(ea) == 1, "destroyed address may be reused");
        spu_taskset_publish(ea, 0);
        spu_taskset2_set_exit(ea, 0, 0, 0);
        CHECK(vm_base[ea + 0x198F] == 2, "reused v1 address has no Taskset2 exit array");
        CHECK(spu_taskset_unregister(ea, NULL), "reused taskset can be destroyed");
    }

    for (unsigned i = 0; i < TS_TRACK; ++i) {
        CHECK(spu_taskset_reserve(TASKSET + i * 0x3000u) == 1, "live slots fill the table");
        spu_taskset_publish(TASKSET + i * 0x3000u, 0);
    }
    const uint32_t extra = TASKSET + TS_TRACK * 0x3000u;
    CHECK(spu_taskset_reserve(extra) == -1, "a full live registry reports exhaustion");
    CHECK(spu_taskset_unregister(TASKSET, NULL), "one live slot can retire");
    CHECK(spu_taskset_reserve(extra) == 1, "a retired full-table slot is reusable");
    spu_taskset_publish(extra, 0);
    for (unsigned i = 1; i <= TS_TRACK; ++i)
        CHECK(spu_taskset_unregister(TASKSET + i * 0x3000u, NULL), "remaining slots can retire");
}

int main(void)
{
    vm_base = calloc(1, 0x400000); if (!vm_base) return 2;
    check_registry_lifetime();
    for (uint32_t flags = 0; flags < 8; flags++) for (int pending = 0; pending < 2; pending++) {
        setup(flags, pending); uint8_t before[48];
        memcpy(before, vm_base + TASKSET + 0x80, sizeof(before));
        spu_taskset_task_exited(TASKSET, 127);
        CHECK(dispatches == 1, "ready/pending task dispatches with ELF metadata tags");
        CHECK(dispatched_image == vm_base + ELF, "dispatch uses ELF base, not tagged address");
        CHECK(dispatched_size == 100, "real parser receives synthetic ELF header");
        CHECK(dispatched_context == CONTEXT, "context argument is preserved");
        CHECK(g_ydkj_real_taskset_ea == TASKSET && g_ydkj_real_taskid == 0,
              "requeued task keeps its taskset and slot identity");
        CHECK(memcmp(before, vm_base + TASKSET + 0x80, sizeof(before)) == 0,
              "TaskInfo flags and all other metadata remain unchanged");
        CHECK((s_ts_run[0].running[0] & 0x80) != 0, "submitted task is marked in host run table");
        CHECK(vm_base[TASKSET + 0x20] == 0, "pending-ready bit consumed on submission");
    }
    setup(1, 0); vm_base[TASKSET + 0x30] = 0;
    spu_taskset_task_exited(TASKSET, 127);
    CHECK(dispatches == 0, "disabled task is not dispatched");
    setup(1, 0); ts_running(TASKSET)[0] = 0x80;
    spu_taskset_task_exited(TASKSET, 127);
    CHECK(dispatches == 0, "already running task is not duplicated");
    setup(1, 0); vm_base[TASKSET + 0x10] = 0;
    spu_taskset_task_exited(TASKSET, 127);
    CHECK(dispatches == 0, "enabled task without work is not dispatched");
    setup(1, 0); vm_base[ELF] = 0;
    spu_taskset_task_exited(TASKSET, 127);
    CHECK(dispatches == 0, "invalid untagged ELF is not dispatched");
    CHECK(s_ts_run[0].running[0] == 0, "invalid ELF leaves host run table clear");
    CHECK(vm_base[TASKSET + 0x10] == 0x80, "invalid ELF preserves ready state");
    setup(7, 1); be32(vm_base + TASKSET + 0x94, 7);
    spu_taskset_task_exited(TASKSET, 127);
    CHECK(dispatches == 0, "metadata-only null ELF is not dispatched");
    CHECK(vm_base[TASKSET + 0x20] == 0x80, "null ELF preserves pending state");
    setup(1, 0); vm_base[TASKSET + 0x20] = 0x80; ts_running(TASKSET)[0] = 0x80;
    spu_taskset_task_exited(TASKSET, 0);
    CHECK(dispatches == 0, "exiting task is not restarted");
    CHECK(vm_base[TASKSET + 0x10] == 0 && vm_base[TASKSET + 0x20] == 0 &&
          vm_base[TASKSET + 0x30] == 0 && s_ts_run[0].running[0] == 0,
          "real exiting task ready/pending/enabled/run state is cleared");
    free(vm_base);
    printf("taskset ELF address flags: %u passed, %u failed\n", passed, failed);
    return failed ? 1 : 0;
}
