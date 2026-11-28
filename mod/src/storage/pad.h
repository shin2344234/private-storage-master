#pragma once
#include <cstddef>
#include <cstdint>

// Xbox controllers through XInput. The mod polls all four slots itself, so a pad
// behind Steam Input or DS4Windows is seen wherever it enumerates. The game's own
// XInputGetState import is filtered so a bound combo's pressed button never
// reaches it, and B stays hidden after the mod closes a storage until it is let
// go, so the press that closed the screen does not also dodge.
//
// With NativeDualSense=1 a DualSense or DualSense Edge is also read through HID,
// for a player with Steam Input off, whose pad the game reads itself and never
// through XInput. The game opens the pad shared (CreateFileW at +0x4D04765 and
// +0x4D0732B on 3840: read and write access, FILE_SHARE_READ | FILE_SHARE_WRITE,
// overlapped), and Windows gives every open handle its own copy of each input
// report, so the mod's reads take nothing from the game's. Its buttons are mapped
// to the XInput bits and OR-ed into Poll. They are not hidden from the game.
namespace psm::pad
{
    bool Init();       // loads XInput and installs the import filter
    uint16_t Poll();   // buttons held on any pad, OR-ed together; poller thread only
    uint16_t Last();   // what the last Poll saw, from any thread
    int Slot();        // first XInput slot with a pad, or -1
    void HideBUntilReleased();
    void Shutdown();
    // Diagnostic builds: one line of state for the heartbeat. Which XInput DLL
    // the mod polls, whether the game's import slot still holds our filter (a
    // mod loaded later can put its own there), the pads present and the buttons
    // last seen. Empty in a normal build.
    void DiagState(char* out, size_t cap);
}
