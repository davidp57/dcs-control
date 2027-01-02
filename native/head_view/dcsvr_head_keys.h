// The head view's keys: DCS Control (the app) knows which keys and buttons the pilot chose and writes here what was
// pressed; the head view layer in DCS reads it (docs/HEAD_VIEW.md). The app's C# mirror has the same layout.
//
// One block for each DCS: its name ends with the process id of that DCS. Either side may come first and creates it; all
// zero means that the app never wrote. Every field is one aligned 32-bit number, so none is ever read half written.
//
// The app, when it takes the block: magic to 0 first, so nobody reads the rest meanwhile; then presses and held to 0,
// writerPid, version and size, generation + 1 (the presses count from there), beat + 1, and magic last. Then for each action presses + 1 at every press, held = 1 while it is down, and
// beat + 1 every 100 ms. When beat stands still for kBeatTimeoutMs the app is gone, and no action counts as held.
#pragma once

#include <cstddef>
#include <cstdint>

namespace dcsvr_head_keys {

constexpr const wchar_t* block_name_start = L"Local\\DcsVrHeadKeys_v1_";  // then DCS's process id, decimal
constexpr std::uint32_t kMagic = 0x4B484344u;                             // the bytes "DCHK"
constexpr std::uint32_t kVersion = 1;
constexpr std::uint32_t kActions = 32;
constexpr std::uint32_t kBeatTimeoutMs = 500;

namespace action {
constexpr std::uint32_t pivot = 0;           // on and off
constexpr std::uint32_t set_origin = 1;      // ahead is where the head is now
constexpr std::uint32_t release_origin = 2;  // ahead is the headset's own again
constexpr std::uint32_t pivot_hold = 3;      // the other way round while it is held
constexpr std::uint32_t snap_view_1 = 8;     // to 23 = snap view 16; 4 to 7 and 24 to 31 are reserved
}  // namespace action

#pragma pack(push, 4)
struct Block {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint32_t size;        // sizeof(Block)
    std::uint32_t writerPid;   // the app's, for the log
    std::uint32_t generation;  // grows each time an app takes the block
    std::uint32_t beat;
    std::uint32_t reserved[2];
    std::uint32_t presses[kActions];
    std::uint32_t held[kActions];
};
#pragma pack(pop)

static_assert(sizeof(Block) == 288);
static_assert(offsetof(Block, presses) == 32);
static_assert(offsetof(Block, held) == 160);

}  // namespace dcsvr_head_keys
