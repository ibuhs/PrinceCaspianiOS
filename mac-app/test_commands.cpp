// Engine commands for the macOS build only; the iOS app does not contain them.
//
// "cmd <text>" in the input script (input_script.cpp) queues a command here, which the game's main
// thread runs at the start of its next frame:
//
//   peek <hex> [words]     print guest memory; a leading * follows a pointer first
//   poke <hex> <hex>       store a word
//   find <text>            list the strings in memory that contain the text
//   missions               list every level with its missions
//   mission <name>         ask for a mission of the current level set
//   level <n>              Cair Paravel's window in the level hall opens level <n> of that list instead
//   hold <hex> <hex>       store a word every frame ("hold off" ends it)
//
// CASPIAN_ARGS="<words>" in the environment is added to the game's own command line, which it still
// parses (sub_82266B20): "Level <set>" (Ruins, MirazCastle, ...) starts in a level set, "UNLOCK" unlocks missions.
//
// Addresses belong to default.xex 0.0.0.1 (title 425607DB, media 21878591).

#include "caspian_pch.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <strings.h>
#include <unistd.h>

#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

REX_EXTERN(__imp__sub_82263170);
REX_EXTERN(sub_8230C148);

namespace {
std::mutex g_lock;
std::vector<std::string> g_commands;
std::vector<std::pair<std::string, uint32_t>> g_held;
int g_next_level = -1;  // "level <n>"

bool Readable(uint32_t address) {
  return address % 4 == 0 && ((address >= 0x40000000 && address < 0x80000000) ||
                              (address >= 0x82000000 && address < 0x82F70000) ||
                              (address >= 0xA0000000 && address < 0xFFFF0000));
}

// "82770000", "*82770000+e0" or "**82770000+18+40": each * follows one pointer, after which the
// next offset is added. Returns 0 when a pointer on the way is not one.
uint32_t Resolve(uint8_t* base, const std::string& text) {
  size_t stars = text.find_first_not_of('*');
  if (stars == std::string::npos) return 0;
  std::istringstream parts(text.substr(stars));
  std::string part;
  uint32_t at = 0;
  for (size_t i = 0; std::getline(parts, part, '+'); ++i) {
    if (i > 0 && i <= stars) {
      if (!Readable(at)) return 0;
      at = REX_LOAD_U32(at);
    }
    at += static_cast<uint32_t>(std::strtoul(part.c_str(), nullptr, 16));
  }
  return Readable(at) ? at : 0;
}

// The numbers sub_82263170 takes. The names are overwritten soon after the start, so they are printed once, early.
void PrintLevels(uint8_t* base) {
  static bool printed = false;
  const uint32_t table = printed ? 0 : REX_LOAD_U32(0x82C22E1C);
  if (table && REX_LOAD_U32(table + 4) < 30) return;  // still being filled
  if (!table) return;
  printed = true;
  for (uint32_t i = 0; i < REX_LOAD_U32(table + 4) && i < 60; ++i) {
    const uint32_t at = REX_LOAD_U32(table + 24 + 4 * i);
    if (at) std::fprintf(stderr, "level %u = %.60s\n", i, reinterpret_cast<const char*>(rex::memory::GuestPtr(base, at)));
  }
}

void Run(PPCContext& ctx, uint8_t* base, const std::string& text) {
  std::istringstream words(text);
  std::string name;
  words >> name;
  if (name == "peek") {
    std::string where;
    uint32_t count = 16;
    words >> where >> count;
    const uint32_t at = Resolve(base, where);
    if (!at) {
      std::fprintf(stderr, "peek %s: not readable\n", where.c_str());
      return;
    }
    for (uint32_t i = 0; i < count; ++i) {
      if (i % 8 == 0) std::fprintf(stderr, "%speek %08X:", i ? "\n" : "", at + 4 * i);
      std::fprintf(stderr, " %08X", REX_LOAD_U32(at + 4 * i));
    }
    std::fprintf(stderr, "\n");
  } else if (name == "poke" || name == "hold") {
    std::string where, value;
    words >> where >> value;
    if (where == "off") {
      g_held.clear();
      return;
    }
    const uint32_t word = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16));
    if (name == "hold") {
      g_held.emplace_back(where, word);
    } else if (const uint32_t at = Resolve(base, where)) {
      REX_STORE_U32(at, word);
    }
  } else if (name == "floats") {
    // "floats <below> <gap>": heap addresses of a number above 0 and below <below> whose neighbour <gap> bytes on is <below>.
    float most = 100;
    uint32_t gap = 8, found = 0;
    words >> most >> gap;
    const uint32_t wanted = std::bit_cast<uint32_t>(most);
    for (uint32_t page = 0x40000000; page < 0x50000000; page += 0x1000) {
      if (!Readable(page) || !Readable(page + 0xFFC)) continue;
      for (uint32_t at = page; at < page + 0x1000 - gap; at += 4) {
        if (REX_LOAD_U32(at + gap) != wanted) continue;
        const float now = std::bit_cast<float>(uint32_t(REX_LOAD_U32(at)));
        if (now > 0.5f && now < most && ++found <= 200) std::fprintf(stderr, "float %08X %g\n", at, now);
      }
    }
    std::fprintf(stderr, "floats: %u\n", found);
  } else if (name == "missions") {
    // Levels: names at +24 of the table; missions: a list per level at +6968, name at +0, next at +192.
    const uint32_t table = REX_LOAD_U32(0x82C22E1C);
    if (!table) return;
    std::fprintf(stderr, "missions: current level %d\n", int(REX_LOAD_U32(table + 12)));
    for (uint32_t i = 0; i < 30; ++i) {
      const uint32_t level = REX_LOAD_U32(table + 24 + 4 * i);
      uint32_t mission = REX_LOAD_U32(table + 6968 + 4 * i);
      if (!level && !mission) continue;
      std::fprintf(stderr, "missions: %u %.40s:", i, level ? reinterpret_cast<const char*>(base + level) : "-");
      for (int n = 0; mission && n < 60; ++n, mission = REX_LOAD_U32(mission + 192)) {
        const uint32_t at = REX_LOAD_U32(mission);
        std::fprintf(stderr, " %.40s", at ? reinterpret_cast<const char*>(rex::memory::GuestPtr(base, at)) : "-");
      }
      std::fprintf(stderr, "\n");
    }
  } else if (name == "level") {
    words >> g_next_level;
    std::fprintf(stderr, "level: the hall opens %d next\n", g_next_level);
  } else if (name == "mission") {
    // The script command RequestMission (sub_8232B340), with the name as the mission table holds it.
    std::string wanted;
    words >> wanted;
    const uint32_t table = REX_LOAD_U32(0x82C22E1C);
    for (uint32_t i = 0; table && i < 30; ++i) {
      uint32_t mission = REX_LOAD_U32(table + 6968 + 4 * i);
      for (int n = 0; mission && n < 60; ++n, mission = REX_LOAD_U32(mission + 192)) {
        const uint32_t at = REX_LOAD_U32(mission);
        if (!at || strcasecmp(reinterpret_cast<const char*>(rex::memory::GuestPtr(base, at)), wanted.c_str()) != 0) continue;
        const PPCContext saved = ctx;
        ctx.r1.u32 -= 0x200;
        ctx.r3.u64 = REX_LOAD_U32(0x82C221A0);
        ctx.r4.u64 = at;
        ctx.r5.u64 = 1;
        ctx.r6.u64 = 0;
        ctx.r7.u64 = 1;
        sub_8230C148(ctx, base);
        ctx = saved;
        std::fprintf(stderr, "mission: requested %s\n", wanted.c_str());
        return;
      }
    }
    std::fprintf(stderr, "mission: no %s\n", wanted.c_str());
  } else if (name == "find") {
    // "find <text>": every string in the heaps and the image's data that contains the text.
    std::string wanted;
    std::getline(words >> std::ws, wanted);
    uint32_t found = 0;
    for (uint64_t page = 0x40000000; page < 0xC0000000; page += 0x1000) {
      if (page == 0x50000000) page = 0x82A40000;
      if (page == 0x82F70000) page = 0xA0000000;
      static char bytes[0x1000];
      mach_vm_size_t copied = 0;
      if (mach_vm_read_overwrite(mach_task_self(), mach_vm_address_t(base + page), sizeof(bytes),
                                 mach_vm_address_t(bytes), &copied) != KERN_SUCCESS) continue;
      for (size_t i = 0; i + wanted.size() < 0x1000; ++i) {
        if (strncasecmp(bytes + i, wanted.c_str(), wanted.size()) != 0) continue;
        size_t from = i, to = i;
        while (from > 0 && i - from < 60 && bytes[from - 1] >= 0x20 && bytes[from - 1] < 0x7F) --from;
        while (to < 0xFFF && to - i < 60 && bytes[to] >= 0x20 && bytes[to] < 0x7F) ++to;
        if (++found <= 400) std::fprintf(stderr, "find %08X %.*s\n", uint32_t(page + from), int(to - from), bytes + from);
        i = to;
      }
    }
    std::fprintf(stderr, "find: %u\n", found);
  } else {
    std::fprintf(stderr, "cmd: unknown %s\n", name.c_str());
  }
}
}  // namespace

void RunEngineCommand(const std::string& text) {
  std::lock_guard lock(g_lock);
  g_commands.push_back(text);
}

// The end of a frame: waits for the display, then reads the pads. Once per frame in menus and in play.
REX_EXTERN(__imp__sub_82141840);
REX_HOOK_RAW(sub_82141840) {
  std::vector<std::string> commands;
  {
    std::lock_guard lock(g_lock);
    commands.swap(g_commands);
  }
  PrintLevels(base);
  for (const std::string& command : commands) Run(ctx, base, command);
  for (const auto& [where, word] : g_held) {
    if (const uint32_t at = Resolve(base, where)) REX_STORE_U32(at, word);
  }
  __imp__sub_82141840(ctx, base);
}

// The game after main has filled in its default arguments (r3 count, r4 vector). It runs until the game
// ends, so words placed on the guest stack above it stay valid for as long as anything reads them.
REX_EXTERN(__imp__sub_82337A78);
REX_HOOK_RAW(sub_82337A78) {
  const char* extra = std::getenv("CASPIAN_ARGS");
  if (extra && *extra) {
    ctx.r1.u32 -= 0x1000;
    const uint32_t vector = ctx.r1.u32 + 0x200;
    uint32_t text = vector + 0x200, count = 0;
    for (; count < ctx.r3.u32 && uint32_t(REX_LOAD_U32(ctx.r4.u32 + 4 * count)); ++count) {
      REX_STORE_U32(vector + 4 * count, uint32_t(REX_LOAD_U32(ctx.r4.u32 + 4 * count)));
    }
    std::istringstream words(extra);
    for (std::string word; words >> word && count < 100 && text + word.size() < vector + 0xC00;) {
      for (size_t i = 0; i <= word.size(); ++i) REX_STORE_U8(text + uint32_t(i), uint8_t(word.c_str()[i]));
      REX_STORE_U32(vector + 4 * count++, text);
      text += uint32_t(word.size()) + 1;
    }
    REX_STORE_U32(vector + 4 * count, 0);
    ctx.r3.u64 = count;
    ctx.r4.u64 = vector;
  }
  __imp__sub_82337A78(ctx, base);
}

// CASPIAN_SLOW_WORKERS=1 holds back the creator of each worker thread, so that the new thread always runs
// before its creator has stored the thread's number: the race that game_fixes.cpp closes.
REX_EXTERN(__imp__sub_82152B68);
REX_HOOK_RAW(sub_82152B68) {
  __imp__sub_82152B68(ctx, base);
  if (std::getenv("CASPIAN_SLOW_WORKERS")) usleep(50000);
}

// The engine's level change (r3: the level's index). Index 6 is Cair Paravel, the first window of the hall.
REX_EXTERN(__imp__sub_82263240);  // name to number
REX_HOOK_RAW(sub_82263240) {
  PrintLevels(base);
  __imp__sub_82263240(ctx, base);
}
REX_HOOK_RAW(sub_82263170) {
  if (g_next_level >= 0 && ctx.r3.s32 == 6) {
    ctx.r3.u64 = uint32_t(g_next_level);
    g_next_level = -1;
  }
  std::fprintf(stderr, "level: %d\n", ctx.r3.s32);
  __imp__sub_82263170(ctx, base);
}
