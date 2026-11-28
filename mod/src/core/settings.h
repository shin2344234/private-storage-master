#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>

// PrivateStorageMaster.ini.
//
// Keys are written as names: "F4", "Ctrl+F1", "Shift+I". Controller combos are
// XInput button names joined with "+": every button but the last is held, the
// last one is pressed ("LB+LS" is hold LB, press the left stick).
//
// With no PrivateStorageMaster.ini beside the plugin, a PrivateStorageAnywhere.ini
// there is read for its bindings and capacity settings, and the new file is
// written with them.
//
// Settings can change while the game runs (Master Looter's Storage tab). Get()
// hands out the current copy; a change publishes a new copy and the old one is
// kept alive, so a reader on another thread never sees a half-written value.
namespace psm::Settings
{
    enum : uint8_t { kModCtrl = 1, kModShift = 2, kModAlt = 4 };

    struct KeyBind
    {
        uint8_t vk = 0;     // 0: no key
        uint8_t mods = 0;   // kMod* bits that must be held, and no others
    };

    struct PadBind
    {
        uint16_t hold = 0;     // XINPUT_GAMEPAD_* bits held first
        uint16_t press = 0;    // the one button that fires; 0: no combo
    };

    // Order matches storage::kChests and the capacity targets.
    inline constexpr int kStorages = 9;
    inline constexpr int kMaxSlots = 1460;   // the slot array every storage has on 2.02
    // Sizes that are not a setting. Bird Feed stays at the game's 50: birds land
    // only while GetInventorySlotFillPercent(BirdFeed) is 1 or more (gimmickinfo),
    // and at 1000 slots that took ten slots of feed (Memerlin002, 26 September).
    // 50 is not above the game's own size, so the record is never changed.
    // The Collectibles Chest was fixed here at 958 from 1.0.0 to 1.1.12, the
    // length of its collection list on 2.02 and 2.03. The DLC grew that list to
    // 997 and the record's max to 1400, so 958 left collectibles with no slot
    // (Kuradeon and mrectoplasma, 13 November). capacity now takes its size from
    // the game's record, and CollectingSlots can only raise it.
    inline constexpr int kFixedSlots[kStorages] = {0, 0, 0, 0, 0, 0, 50, 0, 0};
    inline constexpr int kCollecting = 4;
    inline constexpr int kBirdFeed = 6;
    // Camp Provisions holds packaged trade goods, and the bag's move to it converts
    // them, so it is never a place loot is stored.
    inline constexpr int kTownWarehouse = 7;
    // The Weapon's Pot, from MJ7L's Weapon's Pot mod: its own storage record, made
    // by that mod, that takes weapons only. It is an auto-store target after the
    // nine above, and only while its record is in the game. Its key and combo are
    // their own settings (WeaponsPotKey, WeaponsPotPad) and its size belongs to the
    // Weapon's Pot mod, so it is not one of kStorages and no array above grows.
    inline constexpr int kWeaponsPot = kStorages;
    inline constexpr const char* kWeaponsPotRecord = "MJ7L_WeaponsPot";
    inline constexpr int kNeverMoveMax = 64;
    inline constexpr int kNeverMoveVersion = 2;   // see Values::autoStoreNeverMoveVersion
    inline constexpr int kAutoStoreDefaultsVersion = 2;   // see Values::autoStoreDefaultsVersion
    // The largest multiple a stack limit is raised by. The per-item ceiling in
    // storage/stacks stops the result running away; this stops a typo like
    // 100000 from turning every small stack into a huge one.
    inline constexpr int kMaxStackMultiplier = 1000;

    struct Values
    {
        bool enabled = true;
        bool debugLog = false;
        KeyBind key[kStorages];
        PadBind pad[kStorages];
        KeyBind dumpKey;
        // While Ctrl (or whatever modifier a storage key uses) is held, keep F1 to
        // F12 from the game too, so a slip off Ctrl+F1 onto F2 goes nowhere. Only the
        // function keys: the game uses every other key with Ctrl held.
        bool hideKeysWithModifier = true;
        // Turns hideKeysWithModifier on and off in game and saves it. Ctrl is the
        // game's guard and lock-on key, so a player may want keys back mid-fight.
        // Not in PsmSettings: the API struct shipped with 1.0.0 and keeps its size,
        // and FromC starts from the current values, so Master Looter keeps it too.
        KeyBind hideKeysToggleKey;
        // The Weapon's Pot (MJ7L's Weapon's Pot mod): WeaponsPotKey and WeaponsPotPad open it
        // from anywhere, the same as a storage key. Both start unbound. Only works with that
        // mod installed.
        KeyBind weaponsPotKey;
        PadBind weaponsPotPad;
        // Also read a DualSense or DualSense Edge through HID, for a player who
        // runs it without Steam Input so the game drives its haptics and triggers
        // (on7in3, 26 November). Its buttons count for the combos under their
        // Xbox names. Read once at startup. Off by default, so a player who does
        // not set it gets no HID reads and no extra thread.
        bool nativeDualSense = false;

        bool leaveCapacityAlone = false;
        // Slots per storage; 0 keeps the game's size. Storage 0 (Private Storage)
        // counts purchased expansions in its total, the others are the base size.
        int  slots[kStorages] = {0, 1000, 1000, 1000, 0, 1000, 50, 1000, 1000};
        int  privateStorageExpansions = -1;  // -1: learn them from the save
        // How much of one item a slot holds, as a multiple of the game's own
        // limit for that item. 1 changes nothing and installs no hook. Read once
        // at startup, like the slot counts above.
        int  stackMultiplier = 1;
        bool imported = false;               // settings came from PrivateStorageAnywhere.ini

        // Loot straight into storage. Master Looter reports each pickup through
        // PsmDeposit and storage/deposit moves it. Off until the player turns it on.
        bool autoStore = false;
        // Which storages may receive loot. Private Storage last and only when on; the
        // Wardrobe off so new gear is seen before it is put away. Bird Feed off
        // since 1.1.13: it is the only storage that takes caught fish and raw meat,
        // so every fish Master Looter caught went there, quest hand-ins included
        // (LuxDragon's burbots, 14 November).
        bool autoStoreTo[kStorages] = {false, true, false, true, true, true, false, false, true};
        // AutoStoreWeaponsPot: weapons go to the Weapon's Pot first, when that mod is
        // installed. On by default: the Weapon's Pot takes nothing but weapons, and
        // installing it is asking for somewhere to put them.
        bool autoStoreWeaponsPot = true;
        // Move the amount just picked up, not the whole stack, so what the player
        // already carried stays in the bag.
        bool autoStoreOnlyGained = true;
        // Item numbers. The plain Arrow (1), because an arrow picked back up is
        // ammunition and nothing but Private Storage takes it, so each one left
        // the quiver (Fyreon87, 24 September). Then every currency in the game
        // data: money (1980, which item.paloc names both Copper and Silver), the
        // copper and silver pouches (1981 to 1988), gold bars, camp funds and
        // supplies, Kuku currencies (to 1999), faction contributions, refinement
        // tokens, Marni tokens and the Hernand Bond (2003 to 2018). Private
        // Storage would otherwise take them.
        uint16_t autoStoreNeverMove[kNeverMoveMax] = {1, 1980, 1981, 1982, 1983, 1984, 1985, 1986, 1987, 1988, 1989, 1990, 1991, 1992, 1993, 1994, 1995, 1996, 1997, 1998, 1999, 2003, 2004, 2005, 2006, 2007, 2008, 2009, 2010, 2011, 2012, 2013, 2014, 2015, 2016, 2017, 2018};
        int autoStoreNeverMoveCount = 37;
        // Which default list the ini's own list has taken in. An ini written
        // before 1.1.4 has a list and no version, and reads as 1; the first
        // start then adds the Arrow to it once and saves 2, so a player who
        // takes it off again keeps it off. Raise it with the next item that
        // every existing list should get.
        int autoStoreNeverMoveVersion = kNeverMoveVersion;
        // Which default storage switches the ini has taken in. An ini written
        // before 1.1.13 has none and reads as 1; the first start then turns Bird
        // Feed off once and saves 2, so a player who turns it back on keeps it.
        int autoStoreDefaultsVersion = kAutoStoreDefaultsVersion;
    };

    void Load();                  // once, at startup
    const Values& Get();          // current settings
    const Values& Startup();      // what this launch started with (Enabled and sizes use these)
    Values Defaults();

    // Checks, publishes and writes the ini. False with a reason when a value is refused.
    bool Apply(const Values& v, char* why, size_t whyLen);
    // The same, for a change to some fields: change edits the current settings
    // under the write lock, so two threads changing different fields at once
    // cannot undo each other. change must not call Apply, Update or Reload.
    bool Update(const std::function<void(Values&)>& change, char* why, size_t whyLen);
    // Reads the ini again and publishes it.
    void Reload();
    // True when Enabled or a size setting differs from what this launch started with.
    bool RestartNeeded();

    // "Ctrl+F1", "LB+LS", "None".
    const char* KeyText(const KeyBind& k, char* out, size_t cap);
    const char* PadText(const PadBind& p, char* out, size_t cap);

    // The ini name of each storage, "PrivateStorage", "Gatherables", ...
    const char* StorageKeyName(int storage);
    const char* StorageLabel(int storage);   // the in-game name
}
