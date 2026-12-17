#pragma once
#include <cstdint>

// Game addresses, found at runtime. Functions come from byte patterns
// (written against exe 1.0.0.3392, the DLC build), classes from their RTTI names, globals
// from the instructions that read them. Nothing is a fixed offset from the image
// base, so a game patch that moves code costs nothing, and one that changes
// code the mod relies on turns the affected feature off with a log line.
namespace psm::addr
{
    struct Storage
    {
        uintptr_t eventPost = 0;       // UIEventWrap<...StageChartUIControlCommandData>::Post
        uintptr_t requestPhase = 0;    // (phase manager, phase, on)
        uintptr_t modeSwitch = 0;      // once per frame on the main thread, arg is the phase manager
        uintptr_t stageClose = 0;      // "Close" to a stage by id
        uintptr_t inputBlockSet = 0;   // (stage manager, &stage id, mode)
        uintptr_t warehouseHandler = 0;// UIGamePlayControlRootWarehouse2's packet handler, slot 146 on 3392
        uintptr_t warehouseVtable = 0;
        uintptr_t eventWrapVtable = 0;
        uintptr_t stageMgrVtable = 0;
        // ClientSelfSequencerActorComponent. The actor's component array at
        // [actor+0x68] holds it (type 0x15, +0xA8 on 3732 and 3840), and it keeps
        // the stage manager at +0x18. Optional: without it the stage manager is
        // known only once the game calls InputBlock.
        uintptr_t seqComponentVtable = 0;
        uintptr_t seqComponentVtable2 = 0;   // 3999: a second class is built the same way, either is accepted
        bool      eventWrapFromSlot = false; // no RTTI: the event wrap is whatever UIEventManager's slot holds
        uintptr_t eventManagerGlobal = 0;
        uintptr_t actorManagerGlobal = 0;
        // Structure offsets that have moved in game updates before, and so are
        // read out of the code rather than written down.
        unsigned  phaseModeOff = 0;     // phase manager + this = the mode byte (4 is play)
        unsigned  phaseScreenOff = 0;   // phase manager + this = the current screen byte
        unsigned  phaseQueuedOff = 0;   // phase manager + this = the count of queued phase requests
        unsigned  eventWrapOff = 0;     // UIEventManager + this = the StageChartUIControl wrap
        // The phase manager's [pm+0x10] object has a byte RequestPhase sets to 1 and the
        // gate reads as "blocked": +0xA0 up to 1.0.0.3850, +0x98 on 3999. Read out of
        // RequestPhase; 0xA0 when that fails.
        unsigned  procBlockedOff = 0xA0;
        // Names of what ResolveStorage could not find, comma separated, for the
        // one line that tells the player why the storage keys are off.
        char      missing[192] = {};
    };

    struct Capacity
    {
        uintptr_t inventoryInfoRead = 0;   // (stream, record) -> bool; record layout in inventory.h
        uintptr_t invMgrVtable = 0;
        uintptr_t invMgrGlobal = 0;
        // The manager's record table, read from the game's own lookup. The count
        // is the u32 at mgr+invMgrCount and record i is
        // [[mgr+invMgrArray] + i*invMgrStride + invMgrEntryRec]: 0x08, 0x58, 8, 0
        // up to 1.0.0.3576, 0x28, 0x20, 0x18, 8 on 1.0.0.3663 to 3732 and 0x20,
        // 0x18, 0x30, 0x20 on 1.0.0.3840.
        uint32_t invMgrCount = 0, invMgrArray = 0, invMgrStride = 0, invMgrEntryRec = 0;
        // 1.0.0.3840 moved each record's name out of the record and into its table
        // entry: a staticstringA node pointer at entry+invMgrEntryName, and the entry's
        // own u16 key at entry+0 matches the u16 at the start of the record. 0 means
        // the name is still in the record, at inv::kRecName.
        uint32_t invMgrEntryName = 0;
        // Where the reader puts the fields the mod edits. 3392 to 3732: needSave
        // +0x0D, default +0x10, max +0x14. 3840: +0x0B, +0x0E, +0x12.
        uint32_t recNeedSave = 0x0D, recDefault = 0x10, recMax = 0x14;
        bool readerNamesInEntry = false;   // what the reader says about where the name lives; the table layout has to agree
        uintptr_t actorManagerGlobal = 0;
        uintptr_t clientMoveItem = 0;      // R5: client check and send for an inventory-to-inventory move
        // Size of one element of an InventoryInfo record's move list (record+0x38). 0xA0
        // up to 1.0.0.4014, 0x30 on 4090. Read out of ClientMoveItem, which indexes the
        // list; 0xA0 when that fails.
        unsigned  moveEntryStride = 0xA0;
        uintptr_t inventoryHolderOf = 0;   // R3C 1.2: GetInventoryHolder(actor), follows a borrowed bag
    };

    struct Stacks
    {
        uintptr_t itemInfoRead = 0;   // (stream, ItemInfo record) -> bool
        uint32_t keyAt = 8;           // the record's u32 item number: +0x08 up to 1.0.0.3732, +0x00 on 3840
    };

    // Each returns false and logs what is missing.
    bool ResolveStorage(Storage& out);
    bool ResolveCapacity(Capacity& out);
    bool ResolveStacks(Stacks& out);
}
