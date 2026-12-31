#pragma once
#include <cstdint>

// Function hooks with absolute 64-bit jumps. MinHook needs a scratch page
// within 1 GB of the target and the game's image is surrounded by its own
// DLLs with nothing free nearby, so MH_CreateHook fails there with
// MH_ERROR_MEMORY_ALLOC. These hooks steal the first instructions (measured
// with MinHook's HDE decoder, rejected if any is rip-relative), put them in a
// trampoline anywhere in memory, and patch `mov rax, detour; jmp rax` over the
// entry. Other threads are suspended around the write. When another mod's
// jump is already on the entry, the hook goes where that jump leads, and if
// that code cannot be hooked either, the other mod's jump itself is replaced
// by one to this detour, whose original then follows the old jump.
namespace psm::farhook
{
    // Where a jump at `at` goes, or 0 when the bytes there are not a jump of a
    // shape hooking libraries write over a function's entry. `len`, when given,
    // receives the jump's length in bytes.
    uintptr_t JumpDest(uintptr_t at, unsigned* len = nullptr);

    // Installs a detour. *original receives the trampoline (callable as the
    // original function). Returns false and fills `why` on failure.
    bool Install(const char* name, uintptr_t target, void* detour, void** original, char* why, unsigned whyLen);
    void RemoveAll();
    // How many hooks are in, and removing only those installed after Count()
    // returned `first`, so one feature can back out without taking the others.
    int Count();
    void RemoveFrom(int first);

    // Diagnostic builds: compares every installed hook's entry bytes with the
    // patch this module wrote, and logs each hook whose state changed since the
    // last call: "intact", or what is there now (another mod's jump on top of
    // ours, the original bytes restored, or something else). Returns how many
    // are not intact. A no-op returning 0 in a normal build.
    int DiagCheck(bool logAll);
}
