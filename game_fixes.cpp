// The Chronicles of Narnia: Prince Caspian: game-specific host code.
//
// Every address belongs to the default.xex pinned in disc-manifest.json.

#include "caspian_pch.h"

#include <sched.h>
#include <time.h>

#include <atomic>
#include <chrono>
#include <cstring>

// The XDK Direct3D library waits for the GPU (ring buffer space, fences) in loops that call
// sub_824D0498 with a wait record (+0 device, +8 last fence seen, +12 tick count at that time). It
// pauses with 32 db16cyc instructions, checks for a GPU hang, and returns 1 to keep waiting. The pause
// translates to nothing, so a waiting thread would spin a whole core. A check that says "keep waiting"
// yields during the first millisecond of a wait, so short waits end as soon as the GPU catches up, and
// sleeps 0.1 ms at a time after that. Checks of one wait follow each other at once, so a pause of more
// than 2 ms since the last one starts a new wait.
REX_EXTERN(__imp__sub_824D0498);
REX_HOOK_RAW(sub_824D0498) {
  using Clock = std::chrono::steady_clock;
  thread_local u32 wait_record = 0;
  thread_local Clock::time_point wait_started, last_check;
  const u32 record = ctx.r3.u32;
  __imp__sub_824D0498(ctx, base);
  if (ctx.r3.u32 == 0) {
    return;
  }
  const auto now = Clock::now();
  if (record != wait_record || now - last_check > std::chrono::milliseconds(2)) {
    wait_record = record;
    wait_started = now;
  }
  if (now - wait_started < std::chrono::milliseconds(1)) {
    sched_yield();
  } else {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
  last_check = Clock::now();
}

// sub_82152B68 creates a worker thread with a semaphore of its own and returns the semaphore's number.
// Its callers store that number (and reset the thread's variables) only after the call, but the thread
// reads the number as soon as it runs. The console never ran the new thread before its creator was done.
// Here a busy host often does: the unpacking thread then read number 0, waited on the disc reader's
// semaphore for ever, and the game stayed on a black screen at launch. Each worker therefore starts only
// when no creator is between the two.
namespace {
std::atomic<int> g_creating_workers{0};

void WaitForCreators() {
  while (g_creating_workers.load(std::memory_order_acquire) > 0) {
    const timespec pause = {0, 100000};
    nanosleep(&pause, nullptr);
  }
}
}  // namespace

#define CASPIAN_CREATES_WORKERS(function)                        \
  REX_EXTERN(__imp__##function);                                 \
  REX_HOOK_RAW(function) {                                       \
    g_creating_workers.fetch_add(1, std::memory_order_acq_rel);  \
    __imp__##function(ctx, base);                                \
    g_creating_workers.fetch_sub(1, std::memory_order_acq_rel);  \
  }
CASPIAN_CREATES_WORKERS(sub_82135878)  // disc reader and unpacking thread
CASPIAN_CREATES_WORKERS(sub_8246FA70)  // the worker in sub_82469548

REX_EXTERN(__imp__sub_82135740);
REX_HOOK_RAW(sub_82135740) {
  WaitForCreators();
  __imp__sub_82135740(ctx, base);
}

REX_EXTERN(__imp__sub_82469548);
REX_HOOK_RAW(sub_82469548) {
  WaitForCreators();
  __imp__sub_82469548(ctx, base);
}

// The disc reader's loop. The original stored a block's size, which is what tells the unpacking thread
// that the block is there, and only then read the block's slot again to move the disc position on. If it
// is interrupted in between, the other thread has already switched slots and the position moves by the
// wrong size. Here the position is finished first and the size is stored last.
REX_EXTERN(sub_82396DD8);  // wait for a semaphore
REX_EXTERN(sub_82137AE0);  // read from an open file
REX_HOOK_RAW(sub_821354E8) {
  constexpr u32 kSemaphores = 0x82DB8514, kSemaphore = 0x82DB2C8C, kPosition = 0x82D3D730;
  constexpr u32 kSlot = 0x82DB2848, kSizes = 0x82DABE08, kBlocks = 0x82D61388;
  constexpr u32 kStream = 0x82DAAC84, kReadsDone = 0x82DAE844;
  WaitForCreators();
  ctx.r1.u32 -= 144;
  for (;;) {
    ctx.r3.u64 = REX_LOAD_U32(kSemaphores + 8 * REX_LOAD_U32(kSemaphore));
    ctx.r4.s64 = -1;
    sub_82396DD8(ctx, base);
    const u64 position = REX_LOAD_U64(kPosition);
    const u32 slot = REX_LOAD_U32(kSlot);
    // Up to the next 128 KB boundary, or a whole block from a sector boundary.
    const u32 wanted =
        (position & 0x1FFF) ? ((u32(position) + 0x1FFFF) & 0xFFFE0000) - u32(position) : 0x20000;
    ctx.r3.u64 = REX_LOAD_U32(REX_LOAD_U32(kStream));
    ctx.r4.u64 = kBlocks + 0x20000 * slot;
    ctx.r5.u64 = wanted;
    sub_82137AE0(ctx, base);
    const u32 size = ctx.r3.u32;
    REX_STORE_U64(kPosition, position + size);
    std::atomic_thread_fence(std::memory_order_release);
    REX_STORE_U32(kSizes + 4 * slot, size);
    std::atomic_thread_fence(std::memory_order_release);
    REX_STORE_U32(kReadsDone, REX_LOAD_U32(kReadsDone) + 1);
  }
}

// The other two hand-overs of the same streamer (midasm_hook entries in caspian_manifest.toml).
void CaspianStreamPublish(PPCRegister& /*ready*/) {
  std::atomic_thread_fence(std::memory_order_release);
}

void CaspianStreamReceive(PPCRegister& /*unused*/) {
  std::atomic_thread_fence(std::memory_order_acquire);
}

// Movies are drawn from Bink's own planes, Y, Cr and Cb. New memory is zero here, and zero in all three
// is bright green (checked by forcing it), so a movie drawn before its first picture has been unpacked
// would start green. A precaution: the planes start as video black. The level hall's windows also flash
// green for single frames now and then; that is not the movie (its planes are right at that moment) and
// its cause is not known.
// sub_829A68D8 is BinkRegisterFrameBuffers (r3: the movie, r4: BINKFRAMEBUFFERS).
REX_EXTERN(__imp__sub_829A68D8);
REX_HOOK_RAW(sub_829A68D8) {
  const u32 buffers = ctx.r4.u32;
  __imp__sub_829A68D8(ctx, base);
  if (!buffers) return;
  const u32 frames = REX_LOAD_U32(buffers);
  const u32 rows[3] = {REX_LOAD_U32(buffers + 8), REX_LOAD_U32(buffers + 16), REX_LOAD_U32(buffers + 16)};
  for (u32 frame = 0; frame < frames && frame < 2; ++frame) {
    for (u32 plane = 0; plane < 3; ++plane) {
      const u32 at = buffers + 24 + 48 * frame + 12 * plane;  // allocate, address, pitch
      const u32 address = REX_LOAD_U32(at + 4), pitch = REX_LOAD_U32(at + 8);
      if (address && pitch <= 4096 && rows[plane] <= 2304) {
        std::memset(rex::memory::GuestPtr(base, address), plane == 0 ? 16 : 128, size_t(pitch) * rows[plane]);
      }
    }
  }
}

namespace caspian {
// Called by both hosts at each start; Xenith starts a game more than once in one process.
void ResetGameFixes() { g_creating_workers.store(0, std::memory_order_release); }
}  // namespace caspian
