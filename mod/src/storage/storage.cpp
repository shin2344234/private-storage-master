#include "storage/storage.h"

#include <Windows.h>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "core/diag.h"
#include "core/log.h"
#include "core/settings.h"
#include "game/addresses.h"
#include "game/farhook.h"
#include "game/mem.h"
#include "storage/capacity.h"
#include "storage/deposit.h"
#include "storage/inventory.h"
#include "storage/pad.h"

namespace psm::storage
{
    namespace
    {
        addr::Storage A;
        std::atomic<bool> g_stop{false};
        HANDLE g_poller = nullptr;

        // ------------------------------------------------------------ game structures
        // staticstringA node (R3A 2). A negative refcount makes the game skip every
        // addref and release, so these nodes are never freed by it, and the mod
        // keeps them for the life of the process.
        struct SsNode
        {
            const char* p;
            uint32_t len;
            uint32_t hash;     // 0xFFFFFFFF until the game caches one
            int32_t  ref;
            uint8_t  flag;
            uint8_t  pad[3];
            char     text[1];  // allocated past the end
        };
        static_assert(offsetof(SsNode, len) == 0x08 && offsetof(SsNode, ref) == 0x10 &&
                      offsetof(SsNode, flag) == 0x14 && offsetof(SsNode, text) == 0x18, "staticstringA node layout");

        SsNode* MakeSs(const char* s)
        {
            const size_t n = strlen(s);
            auto* node = static_cast<SsNode*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(SsNode) + n + 1));
            if (!node) return nullptr;
            node->len = static_cast<uint32_t>(n);
            node->hash = 0xFFFFFFFF;
            node->ref = -1;
            memcpy(node->text, s, n + 1);
            node->p = node->text;
            return node;
        }

        struct Arg  { uint8_t type; uint8_t pad[7]; uint64_t value; };
        struct Sub  { uint8_t kind; uint8_t pad[7]; Arg* args; uint32_t count; uint32_t cap; };
        struct Data { uint8_t kind; uint8_t pad[7]; Sub* subs; uint32_t count; uint32_t cap; };
        static_assert(sizeof(Arg) == 0x10 && sizeof(Sub) == 0x18 && offsetof(Data, subs) == 8 && offsetof(Data, count) == 0x10, "packet layout");

        using PostFn  = void(__fastcall*)(uintptr_t wrap, uint32_t actor, uintptr_t* view, uintptr_t* selector, uint64_t* stageId, Data* data);
        using PhaseFn = uintptr_t(__fastcall*)(uintptr_t pm, uint32_t phase, uint32_t on);
        using InputBlockFn = void(__fastcall*)(uintptr_t stageMgr, uint64_t* key, uint32_t mode);
        using Fn4 = uintptr_t(__fastcall*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);

        constexpr uint32_t kPlayerActor     = 0xA0100001;  // what every natural open carried
        constexpr uint8_t  kPhaseIngameMenu = 0x0E;
        // Ingame's index in the phase manager's screen name table. It was 16 from
        // 1.0.0.2850 to 1.0.0.2976, and the DLC build inserted InteractionSubMenu
        // at 16, which pushed Ingame to 17. Every screen up to IngameMenu (0x0E)
        // kept its number. The byte holding the value is derived
        // (A.phaseScreenOff); the value stays written down.
        constexpr uint8_t  kScreenIngame    = 0x11;

        struct Chest
        {
            const char* label;
            const char* setInventory;
            const char* title;
            const char* modalHash;   // sub 0x07 of the 0x0D packet; nullptr: the chart sends no 0x0D
            const char* titleHash;   // sub 0x08 of the 0x14 header: lookup3 of the lowercased title key
            const char* icon;        // sub 0x0B of the 0x14 header; nullptr: the chart leaves it empty
            const char* extra;       // another 0x15 command sent before SetInventory, or nullptr
        };
        // Order matches Settings. Commands come from the game's stage charts.
        const Chest kChests[Settings::kStorages + 1] = {
            { "Private Storage", "SetInventory(Character,Focus,True,Default;CampWareHouse,Focus,True,Default)",
              "SetWareHouseInventoryName(UI_WareHouse_CampStroage)", "197270237", "1494912655", "cd_icon_map_bank", nullptr },
            { "Gatherables Chest", "SetInventory(Character,Focus,True;Housing_GatheredMaterials,Focus,True)",
              "SetWareHouseInventoryName(UI_WareHouse_HousingGatheredMaterials)", "2520550823", "1329171849", "cd_icon_map_bank", nullptr },
            { "Wardrobe", "SetInventory(Character,Focus,True;Housing_Dresser,Focus,True)",
              "SetWareHouseInventoryName(UI_WareHouse_HousingFurnitureDresser)", "2520550823", "1469492791", "cd_icon_map_bank", nullptr },
            { "Kuku Cooler", "SetInventory(Character,Focus,True;Housing_Refrigerator,Focus,True)",
              "SetWareHouseInventoryName(UI_WareHouse_HousingRefrigerator)", "2520550823", "295797541", "cd_icon_map_bank", nullptr },
            { "Collectibles Chest", "SetInventory(Character,Focus,True;Housing_Collecting,Focus,True)",
              "SetWareHouseInventoryName(UI_WareHouse_HousingCollecting)", "2520550823", "52739647", "cd_icon_map_bank", nullptr },
            { "Camp Straw", "SetInventory(Character,Focus,True;CampStraw,Focus,True)",
              "SetWareHouseInventoryName(UI_WareHouse_CampStraw)", "2520550823", "502364378", "cd_icon_map_bank", nullptr },
            { "Bird Feed", "SetInventory(Character,Focus,True;BirdFeed,Focus,True)",
              "SetWareHouseInventoryName(UI_WareHouse_BirdFeed)", "2933432374", "3229017175", "cd_icon_map_bank", nullptr },
            // The town warehouse NPC's WareHouse variant, without SetDonationFaction
            // (it needs the NPC actor) and without the 0x09 NPC packet.
            { "Town Warehouse",
              "SetInventory(Character,Focus,True,Default;WareHouse,Focus,True;Wagon,NearWagon,False;PetAndVehicle,NearMercenary_Vehicle,False;Ship,Ship,False)",
              "SetWareHouseInventoryName(UI_WareHouse_Stroage)", nullptr, "2638607143", nullptr, "ShowPackageCampMoneyList()" },
            // The Kuku inventory, where Abyss gears are kept. The game shows it at the
            // Kuku pot NPC on its own panel; it opens fine in the warehouse screen.
            { "Abyss gear storage", "SetInventory(Character,Focus,True;Kuku,Focus,True)",
              "SetWareHouseInventoryName(UI_Inventory_KukuItemList)", "2520550823", "3472366085", "cd_icon_map_kukushop", nullptr },
            // Settings::kWeaponsPot. MJ7L's Weapon's Pot: the same Kuku Pot bag screen, opened while
            // WeaponsPot.asi lets the Weapon's Pot answer as the Kuku Pot (WP_ScreenBegin), the way its
            // own pot screen works, so every move in it is the game's own Kuku Pot move. That plugin
            // sets the two titles (WP_ScreenTitle).
            { "Weapon's Pot", "SetInventory(Character,Focus,True;Kuku,Focus,True)",
              "SetWareHouseInventoryName(UI_Inventory_KukuItemList)", "2520550823", "3472366085", "cd_icon_map_kukushop", nullptr },
        };

        // Stage ids for the mod's screens. Live ids are small and count up from boot,
        // so an id at or past kOwnIdBase was never a game stage's.
        constexpr uint64_t kOwnIdBase = 900000000;
        uint64_t g_nextId = kOwnIdBase;
        SsNode* g_view = nullptr, *g_selector = nullptr;
        SsNode* g_itemText[Settings::kStorages + 1][8] = {};   // per chest (and the Weapon's Pot): icon, title hash, modal hash, extra, setInventory, title

        // ------------------------------------------------------------ shared state
        // Requests from the keyboard and pad, run on the main thread by the mode switch.
        enum : int { kActNone = -1 };
        std::atomic<int> g_pending{kActNone};

        std::atomic<uintptr_t> g_warehouse{0};   // UIGamePlayControlRootWarehouse2 instance
        std::atomic<uintptr_t> g_stageMgr{0};    // player's ClientSequencerStageManager

        // Main thread. The atomics are also read by the poller and the hooks.
        std::atomic<bool>     g_open{false};
        std::atomic<uint64_t> g_openId{0};
        std::atomic<int>      g_openChest{-1};
        std::atomic<bool>     g_saw0E{false};
        std::atomic<bool>     g_closeRequested{false};
        uint32_t g_frames = 0;
        uintptr_t g_blockMgr = 0;
        uint64_t  g_blockKey = 0;
        // An open dropped because the game left play. Its input block and menu
        // phase request are still ours to give back once play resumes.
        bool      g_orphan = false;
        int      g_switchTo = -1;       // open this one once the last close has gone through
        uint32_t g_switchFrames = 0;
        std::atomic<DWORD> g_closedAt{0};
        std::atomic<DWORD> g_openedAt{0};
        constexpr DWORD kReopenCooldownMs = 250;
        // When PsmPauseInput's hold ends, in GetTickCount64 milliseconds. It was
        // a 32-bit GetTickCount deadline in 1.1.10 and earlier, compared as
        // int32_t(until - now) > 0. With nothing ever paused, until is 0, and
        // once Windows had been up 2^31 ms (24.86 days) that difference turned
        // positive and stayed so: every key and combo was ignored as "paused"
        // until the PC restarted or reached 49.7 days. A player hit it on
        // 9 November 2026 at 25.4 days of uptime, the day a DMM update made it
        // look like DMM's fault; 1.1.10-diag1's log showed "paused" with no
        // PsmPauseInput call at all. The 64-bit count does not wrap.
        std::atomic<ULONGLONG> g_pauseUntil{0};
        std::atomic<bool> g_ready{false};
        // Published by Tick for the capacity worker, which runs on its own thread.
        std::atomic<bool>  g_freePlay{false};
        std::atomic<DWORD> g_lastTick{0};
        std::atomic<bool>  g_hidingKeys{false};   // published by the poller for PsmHidingKeys
        bool Paused() { return g_pauseUntil.load() > GetTickCount64(); }

        // MJ7L's Weapon's Pot plugin (WeaponsPot.asi), looked up by name; nothing links against it.
        struct WpScreen { int (*begin)(); void (*end)(); void (*title)(uintptr_t); };
        WpScreen WpScreenLink()
        {
            WpScreen w{};
            if (const HMODULE h = GetModuleHandleW(L"WeaponsPot.asi"))
            {
                w.begin = reinterpret_cast<int (*)()>(GetProcAddress(h, "WP_ScreenBegin"));
                w.end = reinterpret_cast<void (*)()>(GetProcAddress(h, "WP_ScreenEnd"));
                w.title = reinterpret_cast<void (*)(uintptr_t)>(GetProcAddress(h, "WP_ScreenTitle"));
                if (!w.begin || !w.end || !w.title) w = WpScreen{};
            }
            return w;
        }
        bool g_wpScreen = false;   // the Weapon's Pot answers as the Kuku Pot for our open screen
        void WpScreenEnd()
        {
            if (!g_wpScreen) return;
            const WpScreen w = WpScreenLink();
            if (w.end) w.end();
            g_wpScreen = false;
        }
#ifdef PSM_DIAG
        // Milliseconds of hold left, 0 when not paused. For the diagnostic lines.
        long PauseLeftMs() { const ULONGLONG u = g_pauseUntil.load(), n = GetTickCount64(); return u > n ? static_cast<long>(u - n) : 0L; }
#endif

#ifdef PSM_DIAG
        // ------------------------------------------------------------ diagnostics
        // Counters for the heartbeat. Written by the frame tick and the window
        // procedure (game threads) and read and reset by the poller, so all are
        // atomics, and an exchange(0) reads and resets in one go.
        std::atomic<uint32_t> g_dTicks{0};       // frame ticks since the last heartbeat
        std::atomic<int>      g_dMode{-1};       // phase manager mode byte on the last frame
        std::atomic<int>      g_dScreen{-1};     // and its screen byte
        std::atomic<uint32_t> g_dWndMsgs{0};     // messages through our window procedure
        std::atomic<uint32_t> g_dWndKeys{0};     // WM_KEYDOWN/WM_SYSKEYDOWN among them
        std::atomic<uint32_t> g_dWndInput{0};    // WM_INPUT among them (raw input)
        std::atomic<uint32_t> g_dSwallowed{0};   // key messages our procedure kept from the game
        std::atomic<DWORD>    g_dPollMax{0};     // slowest pad::Poll since the last heartbeat, ms
        std::atomic<uint32_t> g_dLoops{0};       // poller iterations since the last heartbeat

        // "Ctrl+Shift" for a kMod* mask, "none" for 0.
        const char* ModsText(uint8_t m, char* out, size_t cap)
        {
            snprintf(out, cap, "%s%s%s%s", m & Settings::kModCtrl ? "Ctrl+" : "", m & Settings::kModShift ? "Shift+" : "",
                     m & Settings::kModAlt ? "Alt+" : "", m ? "" : "none");
            const size_t l = strlen(out);
            if (l && out[l - 1] == '+') out[l - 1] = 0;
            return out;
        }

        // The keys the diagnostic watches: every function key, the number pad
        // in both its NumLock states, and anything a binding uses. Ctrl+F1 to
        // Ctrl+F9 are the defaults, and the reporter had been on Ctrl+Numpad.
        bool DiagWatched(uint8_t vk)
        {
            if (vk >= VK_F1 && vk <= VK_F12) return true;
            if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return true;
            switch (vk)
            {
            case VK_END: case VK_DOWN: case VK_NEXT: case VK_LEFT: case VK_CLEAR: case VK_RIGHT: case VK_HOME: case VK_UP:
            case VK_PRIOR: case VK_INSERT: case VK_DELETE: return true;
            default: break;
            }
            const Settings::Values& v = Settings::Get();
            for (int i = 0; i < Settings::kStorages; ++i)
                if (v.key[i].vk == vk) return true;
            return v.dumpKey.vk == vk || v.hideKeysToggleKey.vk == vk;
        }
#endif

        void* oHandler = nullptr, *oModeSwitch = nullptr, *oStageClose = nullptr, *oInputBlock = nullptr;

        // ------------------------------------------------------------ posting
        uintptr_t EventWrap()
        {
            uintptr_t mgr = 0, wrap = 0, vt = 0;
            if (!mem::ReadPtr(A.eventManagerGlobal, &mgr) || !mem::ReadPtr(mgr + A.eventWrapOff, &wrap) || !mem::ReadPtr(wrap, &vt)) return 0;
            // Without RTTI (3999) there is no vtable to compare, and the slot was picked
            // by the registration's own name, so any object with a vtable in the game is it.
            if (A.eventWrapFromSlot) return mem::InImage(vt) ? wrap : 0;
            return vt == A.eventWrapVtable ? wrap : 0;
        }

        bool PostGuarded(uintptr_t wrap, uintptr_t* view, uintptr_t* sel, uint64_t* id, Data* d)
        {
            __try { static_cast<PostFn>(reinterpret_cast<void*>(A.eventPost))(wrap, kPlayerActor, view, sel, id, d); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }
        bool PhaseGuarded(uintptr_t pm, uint8_t phase, bool on)
        {
            __try { static_cast<PhaseFn>(reinterpret_cast<void*>(A.requestPhase))(pm, phase, on ? 1 : 0); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }
        // Set around the mod's own InputBlock calls, which pass through the hook,
        // so the hook can tell them from the game's.
        thread_local bool t_ownInputBlock = false;

        bool InputBlockCall(uintptr_t mgr, uint64_t key, uint32_t mode)
        {
            __try { static_cast<InputBlockFn>(reinterpret_cast<void*>(A.inputBlockSet))(mgr, &key, mode); return true; }
            __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
        }
        bool InputBlockGuarded(uintptr_t mgr, uint64_t key, uint32_t mode)
        {
            t_ownInputBlock = true;
            const bool ok = InputBlockCall(mgr, key, mode);
            t_ownInputBlock = false;
            return ok;
        }

        bool Post(uint8_t kind, uint64_t stageId, const SsNode* idText, Sub* extra, uint32_t extraCount)
        {
            const uintptr_t wrap = EventWrap();
            if (!wrap) { LOG_ERR("[storage] the stage chart event wrap is gone"); return false; }
            Arg idArg{}; idArg.type = 5; idArg.value = reinterpret_cast<uint64_t>(idText);
            Sub subs[4]{};
            subs[0].kind = 0x00; subs[0].args = &idArg; subs[0].count = subs[0].cap = 1;
            if (extraCount > 3) extraCount = 3;
            for (uint32_t i = 0; i < extraCount; ++i) subs[1 + i] = extra[i];
            Data d{};
            d.kind = kind; d.subs = subs; d.count = d.cap = 1 + extraCount;
            uintptr_t view = reinterpret_cast<uintptr_t>(g_view), sel = reinterpret_cast<uintptr_t>(g_selector);
            uint64_t id = stageId;
            const bool ok = PostGuarded(wrap, &view, &sel, &id, &d);
            if (!ok) LOG_ERR("[storage] posting event 0x%02X for stage %llu faulted", kind, stageId);
            else LOG("[storage] posted 0x%02X for stage %llu", kind, stageId);
            return ok;
        }

        // Set when StageManager() found the manager through the sequencer
        // component, so the hook can say once whether the game's own InputBlock
        // names the same one.
        std::atomic<uintptr_t> g_stageMgrFromComponent{0};
        std::atomic<bool>      g_stageMgrCompared{false};

        // The actor's sequencer component holds the stage manager one pointer
        // further in: [actor+0x68] is an array of components by type, and
        // ClientSelfSequencerActorComponent keeps the manager it builds at +0x18
        // (3732 and 3840). Both vtables are checked, so nothing else in the
        // array is taken for them. Components keep their actor at +0x08 (the
        // inventory holder's does), and the log says whether this one does, but
        // that is not required: which of the user actor and the character owns
        // the component has not been seen in a log yet.
        uintptr_t StageManagerFromComponent(uintptr_t owner, const char* ownerName)
        {
            uintptr_t comps = 0, v = 0;
            if (!A.seqComponentVtable || !owner || !mem::ReadPtr(owner + 0x68, &comps) || !comps) return 0;
            for (unsigned off = 0; off < 0x800; off += 8)
            {
                uintptr_t comp = 0, back = 0;
                if (!mem::ReadPtr(comps + off, &comp) || !mem::ReadPtr(comp, &v) || (v != A.seqComponentVtable && (!A.seqComponentVtable2 || v != A.seqComponentVtable2))) continue;
                mem::ReadPtr(comp + 8, &back);
                for (unsigned f = 0x10; f < 0x80; f += 8)
                {
                    uintptr_t q = 0;
                    if (!mem::ReadPtr(comp + f, &q) || !mem::ReadPtr(q, &v) || v != A.stageMgrVtable) continue;
                    LOG_NOTE("[storage] stage manager found through the %s's sequencer component (component +0x%X, manager at +0x%X, %s), before the game had named it",
                             ownerName, off, f, back == owner ? "the component names this actor" : "the component names another actor");
                    g_stageMgrFromComponent = q;
                    return q;
                }
                LOG_ERR("[storage] the %s's sequencer component (+0x%X) holds no stage manager", ownerName, off);
                return 0;
            }
            return 0;
        }

        // The player's ClientSequencerStageManager. The game's own InputBlock calls
        // name it; failing that, look in the user actor and controlled character,
        // first for a direct pointer and then through the sequencer component.
        // Before #37 only the direct look existed, and it never reaches the
        // manager, so the keys stayed dead until the game opened a menu.
        uintptr_t StageManager()
        {
            uintptr_t known = g_stageMgr.load(), v = 0;
            if (known && mem::ReadPtr(known, &v) && v == A.stageMgrVtable) return known;
            uintptr_t g = 0, mgr = 0, user = 0, ch = 0;
            if (!mem::ReadPtr(A.actorManagerGlobal, &g) || !mem::ReadPtr(g + 0x30, &mgr) || !mem::ReadPtr(mgr + 0x58, &user)) return 0;
            mem::ReadPtr(user + 0xD8, &ch);
            const uintptr_t owners[2] = {user, ch};
            for (uintptr_t owner : owners)
            {
                if (!owner) continue;
                uintptr_t comps = 0;
                const uintptr_t tables[2] = {owner, mem::ReadPtr(owner + 0x68, &comps) ? comps : 0};
                for (uintptr_t table : tables)
                {
                    if (!table) continue;
                    for (unsigned off = 0; off < 0x800; off += 8)
                    {
                        uintptr_t q = 0;
                        if (!mem::ReadPtr(table + off, &q) || !mem::ReadPtr(q, &v) || v != A.stageMgrVtable) continue;
                        g_stageMgr = q;
                        return q;
                    }
                }
            }
            const char* const names[2] = {"user actor", "character"};
            for (int i = 0; i < 2; ++i)
            {
                const uintptr_t q = StageManagerFromComponent(owners[i], names[i]);
                if (!q) continue;
                g_stageMgr = q;
                return q;
            }
            if (!A.seqComponentVtable) LOG_ERR("[storage] no stage manager yet, and the sequencer component's vtable was not found to look for one");
            return 0;
        }

        bool GateOpen(uintptr_t pm, char* why, size_t cap)
        {
            uint8_t mode = 0, screen = 0, blocked = 0;
            uint32_t queued = 0;
            uintptr_t proc = 0;
            mem::Read8(pm + A.phaseModeOff, &mode);
            mem::Read8(pm + A.phaseScreenOff, &screen);
            mem::Read32(pm + A.phaseQueuedOff, &queued);
            if (mem::ReadPtr(pm + 0x10, &proc)) mem::Read8(proc + A.procBlockedOff, &blocked);
            snprintf(why, cap, "mode %u screen 0x%02X queued %u blocked %u", mode, screen, queued, blocked);
            return mode == 4 && screen == kScreenIngame && queued == 0 && proc && blocked == 0;
        }

        void Forget()
        {
            WpScreenEnd();
            g_blockMgr = 0;
            g_blockKey = 0;
            g_orphan = false;
            g_open = false;
            g_openChest = -1;
            g_closedAt = GetTickCount();
        }

        // The screen is no longer the mod's, and the game has not been told. Gives
        // back what Open took: the menu phase request, without which the game stays
        // on the chest screen with nobody to close it (Esc goes to a stage id the
        // game no longer knows, and the gate refuses every storage key because the
        // screen is not Ingame), and the input block. `phase` is false when a game
        // stage has the screen and will end the phase itself.
        void ReleaseScreen(uintptr_t pm, bool phase)
        {
            if (phase && !PhaseGuarded(pm, kPhaseIngameMenu, false)) LOG_ERR("[storage] leaving the menu phase faulted");
            if (g_blockMgr && !InputBlockGuarded(g_blockMgr, g_blockKey, 0)) LOG_ERR("[storage] removing the input block faulted");
            Forget();
        }

        // The game left play (mode other than 4) with a storage open. A quit to the
        // title tears the stage manager down, so nothing is posted or released
        // while the game is away. The block and the phase request are kept for
        // SettleOrphan, which runs when the mode is 4 again.
        void Orphan()
        {
            WpScreenEnd();
            g_orphan = true;
            g_open = false;
            g_openChest = -1;
            g_closedAt = GetTickCount();
        }

        // Back in play after Orphan. The phase request survives a loading screen
        // or a cutscene, and with it the chest screen, so it is turned off here
        // whatever the screen byte says. The input block goes back only to the
        // stage manager that took it: after a logout that one is gone.
        void SettleOrphan(uintptr_t pm, uint8_t screen)
        {
            const uintptr_t mgr = g_blockMgr ? StageManager() : 0;
            LOG_NOTE("[storage] back in play (screen 0x%02X) after the game left it with a storage open; giving the screen back%s",
                     screen, g_blockMgr && mgr != g_blockMgr ? " (the stage manager it was opened on is gone)" : "");
            if (mgr != g_blockMgr) g_blockMgr = 0;
            ReleaseScreen(pm, true);
        }

        void Close(uintptr_t pm, const char* reason)
        {
            const uint64_t id = g_openId.load();
            const int chest = g_openChest.load();
            LOG("[storage] close %s (stage %llu): %s", chest >= 0 ? kChests[chest].label : "?", id, reason);
            char text[32];
            snprintf(text, sizeof text, "%llu", id);
            Post(0x0F, id, MakeSs(text), nullptr, 0);
            if (!PhaseGuarded(pm, kPhaseIngameMenu, false)) LOG_ERR("[storage] leaving the menu phase faulted");
            if (g_blockMgr && !InputBlockGuarded(g_blockMgr, g_blockKey, 0)) LOG_ERR("[storage] removing the input block faulted");
            if (pad::Last() & 0x2000) pad::HideBUntilReleased();   // B held: keep it from the game so it does not dodge
            Forget();
        }

        bool Open(uintptr_t pm, int chest)
        {
            const Chest& c = kChests[chest];
            char why[128];
            if (!GateOpen(pm, why, sizeof why)) { LOG_NOTE("[storage] %s not opened, the game is not in free play (%s)", c.label, why); return false; }
            if (!EventWrap()) { LOG_ERR("[storage] %s not opened: the stage chart event wrap was not found", c.label); return false; }
            const uintptr_t mgr = StageManager();
            if (!mgr) { LOG_ERR("[storage] %s not opened: the player's stage manager was not found", c.label); return false; }
            if (chest == Settings::kWeaponsPot)
            {
                const WpScreen w = WpScreenLink();
                if (!w.begin) { LOG_NOTE("[storage] Weapon's Pot not opened: the Weapon's Pot mod (WeaponsPot.asi from Weapon's Pot 1.1 or later) is not loaded"); return false; }
                if (!w.begin()) { LOG_NOTE("[storage] Weapon's Pot not opened: the Weapon's Pot plugin is busy (its own screen or an auto-store)"); return false; }
                g_wpScreen = true;
            }

            const uint64_t id = ++g_nextId;
            char idText[32];
            snprintf(idText, sizeof idText, "%llu", id);
            SsNode* idNode = MakeSs(idText);
            SsNode** t = g_itemText[chest];
            if (!idNode || !t[4]) { LOG_ERR("[storage] out of memory"); return false; }
            LOG("[storage] open %s, stage %llu", c.label, id);

            g_openId = id;
            g_saw0E = false;
            g_openChest = chest;
            g_frames = 0;
            g_openedAt = GetTickCount();
            g_open = true;

            // Chart order: input block, phase, then the UIControl events.
            if (InputBlockGuarded(mgr, id, 2)) { g_blockMgr = mgr; g_blockKey = id; }
            else LOG_ERR("[storage] the input block faulted");
            if (!PhaseGuarded(pm, kPhaseIngameMenu, true)) LOG_ERR("[storage] the menu phase request faulted");

            Post(0x12, id, idNode, nullptr, 0);
            Arg iconArg{};  iconArg.type = 1;  iconArg.value = reinterpret_cast<uint64_t>(t[0]);
            Arg titleArg{}; titleArg.type = 9; titleArg.value = reinterpret_cast<uint64_t>(t[1]);
            Sub header[2]{};
            header[0].kind = 0x0B; header[0].args = c.icon ? &iconArg : nullptr; header[0].count = header[0].cap = c.icon ? 1 : 0;
            header[1].kind = 0x08; header[1].args = &titleArg; header[1].count = header[1].cap = 1;
            Post(0x14, id, idNode, header, 2);
            if (c.modalHash)
            {
                Arg hashArg{}; hashArg.type = 9; hashArg.value = reinterpret_cast<uint64_t>(t[2]);
                Sub s7{}; s7.kind = 0x07; s7.args = &hashArg; s7.count = s7.cap = 1;
                Post(0x0D, id, idNode, &s7, 1);
            }
            Arg extraArg{}; extraArg.type = 5; extraArg.value = reinterpret_cast<uint64_t>(t[3]);
            Arg invArg{};   invArg.type = 5;   invArg.value = reinterpret_cast<uint64_t>(t[4]);
            Arg nameArg{};  nameArg.type = 5;  nameArg.value = reinterpret_cast<uint64_t>(t[5]);
            Sub cmds[3]{};
            uint32_t n = 0;
            if (c.extra) { cmds[n].kind = 0x0E; cmds[n].args = &extraArg; cmds[n].count = cmds[n].cap = 1; ++n; }
            cmds[n].kind = 0x0E; cmds[n].args = &invArg;  cmds[n].count = cmds[n].cap = 1; ++n;
            cmds[n].kind = 0x0E; cmds[n].args = &nameArg; cmds[n].count = cmds[n].cap = 1; ++n;
            Post(0x15, id, idNode, cmds, n);
            Post(0x0E, id, idNode, nullptr, 0);
            return true;
        }

        // A key or combo for storage `chest`.
        void Request(uintptr_t pm, int chest)
        {
            if (g_open.load())
            {
                const int cur = g_openChest.load();
                if (cur == chest) { Close(pm, "its key again"); return; }
                LOG("[storage] switching from %s to %s", cur >= 0 ? kChests[cur].label : "?", kChests[chest].label);
                Close(pm, "switching");
                g_switchTo = chest;
                g_switchFrames = 0;
                return;
            }
            if (GetTickCount() - g_closedAt.load() < kReopenCooldownMs) { LOG("[storage] %s ignored, a storage closed just now", kChests[chest].label); return; }
            Open(pm, chest);
        }

        // Once per frame, after the game's own mode switch.
        void Tick(uintptr_t pm)
        {
            uint8_t mode = 0, screen = 0;
            mem::Read8(pm + A.phaseModeOff, &mode);
            mem::Read8(pm + A.phaseScreenOff, &screen);
            // Before anything can open: an open dropped on leaving play is settled
            // on the first frame back, so a new one does not overwrite its block.
            if (g_orphan && mode == 4) SettleOrphan(pm, screen);

            const int act = g_pending.exchange(kActNone);
            if (act >= 0 && act <= Settings::kWeaponsPot)
            {
                g_switchTo = -1;
                deposit::EndWeaponsPotSend();   // no storage opens while the Kuku Pot answers as the Weapon's Pot
                Request(pm, act);
            }

            if (g_closeRequested.exchange(false) && g_open.load()) Close(pm, "Esc or B");

            g_freePlay = mode == 4 && screen == kScreenIngame;
#ifdef PSM_DIAG
            // The first frame is a note, every change of play mode or screen a
            // line: "no key works" with no frame ever reaching here is a hook
            // problem, with frames stuck in a mode other than 4 a gate problem.
            if (!g_lastTick.load())
                LOG_NOTE("[diag] first frame tick reached the mod: mode %u, screen 0x%02X (free play is mode 4, screen 0x%02X)", mode, screen,
                         kScreenIngame);
            ++g_dTicks;
            const int lastMode = g_dMode.exchange(mode), lastScreen = g_dScreen.exchange(screen);
            if (lastMode != mode || lastScreen != screen)
                LOG("[diag] frame: mode %d -> %u, screen 0x%02X -> 0x%02X, free play %s", lastMode, mode, lastScreen & 0xFF, screen,
                    g_freePlay.load() ? "yes" : "no");
            if (act >= 0) LOG("[diag] frame picked up the key request for %s", act <= Settings::kWeaponsPot ? kChests[act].label : "?");
#endif
            g_lastTick = GetTickCount();
            // Loot moves only in free play, with no storage open or about to open,
            // so a deposit never races the warehouse screen.
            inv::RefreshPlayerBag();
            deposit::Tick(g_freePlay.load() && !g_open.load() && g_switchTo < 0);
            if (g_freePlay.load()) capacity::GameTick();

            if (g_switchTo >= 0 && !g_open.load())
            {
                char why[128];
                if (GateOpen(pm, why, sizeof why)) { const int to = g_switchTo; g_switchTo = -1; Open(pm, to); }
                else if (++g_switchFrames > 120) { LOG("[storage] gave up switching to %s: %s", kChests[g_switchTo].label, why); g_switchTo = -1; }
            }

            if (!g_open.load()) return;
            ++g_frames;
            // Quitting to the title with a screen open tears down the stage manager
            // and the UI (mode 5, then 7), and a loading screen leaves play too.
            // Touch neither now; SettleOrphan gives the screen back when play resumes.
            if (mode != 4)
            {
                LOG_NOTE("[storage] the game left play (mode %u) with %s open; it is given back when play resumes", mode,
                         kChests[g_openChest.load()].label);
                Orphan();
                return;
            }
            // The Weapon's Pot's titles: the game sets the Kuku Pot's while the screen builds, so
            // the plugin sets its own a few times a second while it is open.
            if (g_wpScreen && g_frames % 10 == 1)
            {
                const WpScreen w = WpScreenLink();
                if (w.title) w.title(g_warehouse.load());
            }
            if (g_frames == 150)
            {
                if (!g_saw0E.load()) { Close(pm, "the warehouse screen never received the open"); return; }
                if (screen != kPhaseIngameMenu) { Close(pm, "the menu phase never started"); return; }
            }
            if (g_frames > 150)
            {
                uint64_t cur = 0;
                const uintptr_t c = g_warehouse.load();
                // A cutscene, a dialog, a minigame or a fade has taken the screen (every
                // id below the main menu's 0x0D). The chest screen would come back when
                // it ends, with no way to close it, so close it now, the way Esc does.
                if (screen < 0x0D)
                {
                    LOG_NOTE("[storage] the game moved to screen 0x%02X while %s was open; closing it", screen, kChests[g_openChest.load()].label);
                    Close(pm, "another screen took over");
                }
                else if (c && mem::Read64(c + 0x128, &cur) && cur != g_openId.load())
                {
                    if (cur == 0 || cur >= kOwnIdBase)
                    {
                        // No game stage has the screen, so the menu phase it is showing under
                        // is the mod's and nobody else will end it.
                        LOG_NOTE("[storage] the warehouse screen is held by stage %llu, not ours (%llu), and that is not a game stage; closing it",
                                 cur, g_openId.load());
                        ReleaseScreen(pm, true);
                    }
                    else
                    {
                        // A game stage has the screen and ends its own phase.
                        LOG_NOTE("[storage] the warehouse screen now belongs to game stage %llu, not ours; letting it go", cur);
                        ReleaseScreen(pm, false);
                    }
                }
                else if (screen == kScreenIngame)
                {
                    LOG("[storage] back in play without the mod's close running; letting the screen go");
                    if (g_blockMgr) InputBlockGuarded(g_blockMgr, g_blockKey, 0);
                    Forget();
                }
            }
        }

        // ------------------------------------------------------------ hooks
        // First type-5 argument of the first kind-0 sub-command, as a number.
        bool PacketStageId(uintptr_t pkt, uint64_t* out)
        {
            uintptr_t subs = 0;
            uint32_t n = 0;
            if (!mem::ReadPtr(pkt + 8, &subs) || !mem::Read32(pkt + 0x10, &n) || n > 64) return false;
            for (uint32_t i = 0; i < n; ++i)
            {
                const uintptr_t s = subs + 0x18ull * i;
                uint8_t kind = 0;
                uintptr_t args = 0, node = 0, text = 0;
                uint32_t an = 0;
                if (!mem::Read8(s, &kind) || kind != 0) continue;
                if (!mem::ReadPtr(s + 8, &args) || !mem::Read32(s + 0x10, &an) || !an) return false;
                char t[32];
                if (!mem::ReadPtr(args + 8, &node) || !mem::ReadPtr(node, &text) || !mem::ReadCString(text, t, sizeof t)) return false;
                char* end = nullptr;
                *out = strtoull(t, &end, 10);
                return end && end != t && *end == 0;
            }
            return false;
        }

        // Warehouse2 command handler: remembers the controller, and notes when our
        // show packet arrives.
        uintptr_t __fastcall hkHandler(uintptr_t self, uintptr_t rdx, uintptr_t r8, uintptr_t pkt)
        {
            uintptr_t vt = 0;
            if (mem::ReadPtr(self, &vt) && vt == A.warehouseVtable) g_warehouse = self;
            if (g_open.load() && pkt)
            {
                uint8_t kind = 0;
                uint64_t id = 0;
                if (mem::Read8(pkt, &kind) && kind == 0x0E && PacketStageId(pkt, &id) && id == g_openId.load()) g_saw0E = true;
            }
            return static_cast<Fn4>(oHandler)(self, rdx, r8, pkt);
        }

        uintptr_t __fastcall hkModeSwitch(uintptr_t pm, uintptr_t rdx, uintptr_t r8, uintptr_t r9)
        {
            const uintptr_t r = static_cast<Fn4>(oModeSwitch)(pm, rdx, r8, r9);
            Tick(pm);
            return r;
        }

        // "Close" to a stage. Esc and B in the warehouse call it with &controller+0x128.
        uintptr_t __fastcall hkStageClose(uintptr_t rcx, uintptr_t idPtr, uintptr_t root, uintptr_t name)
        {
            uint64_t id = 0;
            char n[8] = {};
            if (g_open.load() && mem::Read64(idPtr, &id) && id == g_openId.load() && mem::ReadCString(name, n, sizeof n) && strcmp(n, "Close") == 0)
            {
                g_closeRequested = true;
                return 0;
            }
            return static_cast<Fn4>(oStageClose)(rcx, idPtr, root, name);
        }

        uintptr_t __fastcall hkInputBlock(uintptr_t mgr, uintptr_t keyPtr, uintptr_t mode, uintptr_t r9)
        {
            uintptr_t vt = 0;
            if (mem::ReadPtr(mgr, &vt) && vt == A.stageMgrVtable)
            {
                // Once a session: does the game block input on the manager the
                // component lookup found? The mod's own calls are left out.
                const uintptr_t found = g_stageMgrFromComponent.load();
                if (found && !t_ownInputBlock && !g_stageMgrCompared.exchange(true))
                {
                    if (found == mgr) LOG_NOTE("[storage] the game's InputBlock names the same stage manager the sequencer component gave");
                    else LOG_ERR("[storage] the game's InputBlock names a different stage manager from the one the sequencer component gave; using the game's");
                }
                if (g_stageMgr.load() != mgr) g_stageMgr = mgr;
            }
            return static_cast<Fn4>(oInputBlock)(mgr, keyPtr, mode, r9);
        }

        // ------------------------------------------------------------ keyboard
        // The game reads the keyboard from window messages (R3E 5.1), so bound keys
        // are taken out there. Modifiers are read the same way the game would.
        //
        // The game has two top-level windows of its own, "Root" and
        // "WindowsLauncherClassName", and shows one of them: Root in the probe
        // sessions of 16 September, the launcher class on 18 September with Root
        // hidden at 0x0. Both are taken, each with its own original procedure, so
        // the one that is showing is covered even if the game swaps them.
        //
        // The poller fills an entry and only then publishes it through the count;
        // the window procedure runs on the game's thread and reads entries below
        // the count. An entry's original procedure is stored before our procedure
        // goes in, so no message can arrive with nothing to pass it on to.
        struct HookedWindow { HWND hwnd; WNDPROC old; bool unicode; };
        constexpr int kMaxWindows = 4;
        HookedWindow g_windows[kMaxWindows] = {};
        std::atomic<int> g_windowCount{0};
        bool    g_swallowed[256] = {};
        bool    g_eatChar = false;

        uint8_t HeldMods()
        {
            uint8_t m = 0;
            if (GetKeyState(VK_CONTROL) & 0x8000) m |= Settings::kModCtrl;
            if (GetKeyState(VK_SHIFT) & 0x8000) m |= Settings::kModShift;
            if (GetKeyState(VK_MENU) & 0x8000) m |= Settings::kModAlt;
            return m;
        }

        // -2: the dump key; -1: not bound; else a storage.
        int Binding(uint8_t vk, uint8_t mods)
        {
            const Settings::Values& v = Settings::Get();
            for (int i = 0; i < Settings::kStorages; ++i)
                if (v.key[i].vk == vk && v.key[i].mods == mods) return i;
            if (v.dumpKey.vk == vk && v.dumpKey.mods == mods) return -2;
            if (v.hideKeysToggleKey.vk == vk && v.hideKeysToggleKey.mods == mods) return -3;
            if (v.weaponsPotKey.vk == vk && v.weaponsPotKey.mods == mods && deposit::WeaponsPotInstalled()) return Settings::kWeaponsPot;
            return -1;
        }

        // A modifier combination some storage key (or the dump key) is bound to.
        bool ModsInUse(uint8_t mods)
        {
            if (!mods) return false;
            const Settings::Values& v = Settings::Get();
            if (v.dumpKey.vk && v.dumpKey.mods == mods) return true;
            if (v.hideKeysToggleKey.vk && v.hideKeysToggleKey.mods == mods) return true;
            for (int i = 0; i < Settings::kStorages; ++i)
                if (v.key[i].vk && v.key[i].mods == mods) return true;
            if (v.weaponsPotKey.vk && v.weaponsPotKey.mods == mods && deposit::WeaponsPotInstalled()) return true;
            return false;
        }

        // Keys held back from the game while a storage modifier is down: the
        // function keys, the row every default storage key sits on, so a slip
        // from Ctrl+F1 to F2 or F3 cannot fire the game's own F key. Nothing else.
        // Ctrl is the game's guard and Examine, and players press every other key
        // with it held: Ctrl+F kicks while guarding (Key_KickAttack, plain F), and
        // while Examine is up the game reads Q, E, R, T and G as plain keys to
        // talk, trade and give gifts (GimmickInput, InteractionX to B). 1.0.1 and
        // 1.1.0 held back everything but a pass list and kept losing those. Alt+F4
        // always goes through.
        bool HoldBackWithModifier(uint8_t vk, uint8_t mods)
        {
            if (vk < VK_F1 || vk > VK_F12) return false;
            return !(vk == VK_F4 && (mods & Settings::kModAlt));
        }

        // Hands a message to the procedure that window had before ours.
        LRESULT PassOn(HWND h, UINT m, WPARAM w, LPARAM l)
        {
            const int n = g_windowCount.load(std::memory_order_acquire);
            for (int i = 0; i < n; ++i)
            {
                const HookedWindow& e = g_windows[i];
                if (e.hwnd == h) return e.unicode ? CallWindowProcW(e.old, h, m, w, l) : CallWindowProcA(e.old, h, m, w, l);
            }
            return DefWindowProcW(h, m, w, l);   // not a window we took; never reached, but never call through nothing
        }

#ifdef PSM_DIAG
        // Everything about a message worth knowing for "the keys do nothing":
        // whether key messages reach the game window at all, which ones, with
        // what modifiers, and when the window gains or loses focus.
        void DiagWndMsg(HWND h, UINT m, WPARAM w, LPARAM l)
        {
            ++g_dWndMsgs;
            char cls[32] = {};
            switch (m)
            {
            case WM_INPUT: ++g_dWndInput; return;
            case WM_KEYDOWN:
            case WM_SYSKEYDOWN:
            {
                ++g_dWndKeys;
                const uint8_t vk = static_cast<uint8_t>(w & 0xFF);
                // Auto-repeat (bit 30) is the same press again; one line per press.
                if ((l & 0x40000000) || !DiagWatched(vk)) return;
                const uint8_t mods = HeldMods();
                char mt[32], kt[32];
                Settings::KeyBind k{vk, 0};
                Settings::KeyText(k, kt, sizeof kt);
                GetClassNameA(h, cls, sizeof cls);
                LOG("[diag] window %s got %s %s (scan %02lX%s) with %s held, binding %d, %s", cls, m == WM_SYSKEYDOWN ? "WM_SYSKEYDOWN" : "WM_KEYDOWN",
                    kt, (l >> 16) & 0xFF, (l & 0x01000000) ? " extended" : "", ModsText(mods, mt, sizeof mt), Binding(vk, mods),
                    Paused() ? "while paused" : "not paused");
                return;
            }
            case WM_ACTIVATEAPP:
                GetClassNameA(h, cls, sizeof cls);
                LOG("[diag] window %s: WM_ACTIVATEAPP %s (other thread %lu)", cls, w ? "activated" : "deactivated", static_cast<unsigned long>(l));
                return;
            case WM_ACTIVATE:
                GetClassNameA(h, cls, sizeof cls);
                LOG("[diag] window %s: WM_ACTIVATE %s", cls, LOWORD(w) == WA_INACTIVE ? "inactive" : LOWORD(w) == WA_CLICKACTIVE ? "click-active" : "active");
                return;
            case WM_SETFOCUS:
            case WM_KILLFOCUS:
                GetClassNameA(h, cls, sizeof cls);
                LOG("[diag] window %s: %s (other window %p)", cls, m == WM_SETFOCUS ? "WM_SETFOCUS" : "WM_KILLFOCUS", reinterpret_cast<void*>(w));
                return;
            default: return;
            }
        }
#endif

        LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
        {
#ifdef PSM_DIAG
            DiagWndMsg(h, m, w, l);
#endif
            if ((m == WM_KEYDOWN || m == WM_SYSKEYDOWN) && !Paused())
            {
                const uint8_t vk = static_cast<uint8_t>(w & 0xFF);
                const uint8_t mods = HeldMods();
                const int b = Binding(vk, mods);
                g_eatChar = false;
                const bool lockout = b == -1 && Settings::Get().hideKeysWithModifier && ModsInUse(mods) && HoldBackWithModifier(vk, mods);
                if (b != -1 || lockout)
                {
                    // Only hidden here. The poller acts on it, reading the keyboard the way
                    // probe 2 did, so a message that never reaches this window still works.
                    g_swallowed[vk] = true;
                    g_eatChar = true;
#ifdef PSM_DIAG
                    ++g_dSwallowed;
#endif
                    return 0;
                }
            }
            else if (m == WM_KEYUP || m == WM_SYSKEYUP)
            {
                const uint8_t vk = static_cast<uint8_t>(w & 0xFF);
                if (g_swallowed[vk]) { g_swallowed[vk] = false; return 0; }
            }
            else if ((m == WM_CHAR || m == WM_SYSCHAR) && g_eatChar)
            {
                g_eatChar = false;
                return 0;
            }
            return PassOn(h, m, w, l);
        }

        // The game's own window classes. Anything else in the process, the IME
        // window or another mod's, is left alone.
        bool GameWindowClass(HWND h)
        {
            char cls[64] = {};
            GetClassNameA(h, cls, sizeof cls);
            return strcmp(cls, "Root") == 0 || strcmp(cls, "WindowsLauncherClassName") == 0;
        }

        struct Found { HWND h[kMaxWindows]; int n; };

        BOOL CALLBACK FindGameWindows(HWND h, LPARAM out)
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != GetCurrentProcessId() || GetWindow(h, GW_OWNER) || !GameWindowClass(h)) return TRUE;
            auto* f = reinterpret_cast<Found*>(out);
            if (f->n < kMaxWindows) f->h[f->n++] = h;
            return TRUE;
        }

        // Takes every game window not taken yet, and returns how many of the taken
        // ones are showing. A window already in the table is never taken twice,
        // even when its procedure is no longer ours: Master Looter's overlay
        // subclasses after us, and taking the window again would store its
        // procedure as the original and send the two in a loop.
        int SubclassGameWindows()
        {
            Found f{};
            EnumWindows(FindGameWindows, reinterpret_cast<LPARAM>(&f));
            for (int k = 0; k < f.n; ++k)
            {
                const HWND h = f.h[k];
                const int n = g_windowCount.load(std::memory_order_relaxed);
                bool known = false;
                for (int i = 0; i < n; ++i) known |= g_windows[i].hwnd == h;
                if (known || n >= kMaxWindows) continue;

                const bool unicode = IsWindowUnicode(h) != 0;
                const LONG_PTR cur = unicode ? GetWindowLongPtrW(h, GWLP_WNDPROC) : GetWindowLongPtrA(h, GWLP_WNDPROC);
                if (!cur) continue;
                g_windows[n] = HookedWindow{h, reinterpret_cast<WNDPROC>(cur), unicode};
                g_windowCount.store(n + 1, std::memory_order_release);
                const LONG_PTR prev = unicode ? SetWindowLongPtrW(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProc))
                                              : SetWindowLongPtrA(h, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(WndProc));
                char cls[64] = {};
                GetClassNameA(h, cls, sizeof cls);
                if (!prev)
                {
                    LOG_ERR("[keys] could not take the keys of game window %s (%lu)", cls, GetLastError());
                    continue;
                }
                // Something swapped the procedure between the read and ours going in.
                if (prev != cur) g_windows[n].old = reinterpret_cast<WNDPROC>(prev);
                LOG("[keys] hiding bound keys from game window %p, class %s%s", static_cast<void*>(h), cls,
                    IsWindowVisible(h) ? "" : ", hidden for now");
            }
            int showing = 0;
            const int n = g_windowCount.load(std::memory_order_acquire);
            for (int i = 0; i < n; ++i)
                if (IsWindow(g_windows[i].hwnd) && IsWindowVisible(g_windows[i].hwnd)) ++showing;
            return showing;
        }

        void RestoreGameWindows()
        {
            const int n = g_windowCount.load(std::memory_order_acquire);
            for (int i = 0; i < n; ++i)
            {
                const HookedWindow& e = g_windows[i];
                if (!IsWindow(e.hwnd)) continue;
                const LONG_PTR cur = e.unicode ? GetWindowLongPtrW(e.hwnd, GWLP_WNDPROC) : GetWindowLongPtrA(e.hwnd, GWLP_WNDPROC);
                if (cur != reinterpret_cast<LONG_PTR>(WndProc)) continue;   // someone chained after us; leave it
                if (e.unicode) SetWindowLongPtrW(e.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(e.old));
                else SetWindowLongPtrA(e.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(e.old));
            }
        }

        // ------------------------------------------------------------ controller
        bool GameInFront()
        {
            DWORD pid = 0;
            GetWindowThreadProcessId(GetForegroundWindow(), &pid);
            return pid == GetCurrentProcessId();
        }

        constexpr DWORD kHoldCloseMs = 700;


        bool KeyDown(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }

        // Flips HideKeysWithModifier and saves it, the same way Master Looter's
        // Storage tab changes a setting. Always logged, since it is something the
        // player did on purpose and the next log should say which way it went.
        void ToggleHideKeys()
        {
            bool on = false;
            char why[160];
            const bool saved = Settings::Update([&on](Settings::Values& v) { on = v.hideKeysWithModifier = !v.hideKeysWithModifier; }, why, sizeof why);
            LOG_NOTE("[keys] HideKeysWithModifier is now %s%s%s", on ? "on" : "off",
                     saved ? "" : ", but it was not saved: ", saved ? "" : why);
        }

#ifdef PSM_DIAG
        // The poller's half of the diagnostics, once per iteration. Reads the
        // keyboard itself, whether or not the game is in front, so a press the
        // poller would ignore still gets a line saying why it was ignored.
        struct DiagPollState
        {
            HWND fg = reinterpret_cast<HWND>(-1);   // last foreground window seen
            HWND guiFocus = reinterpret_cast<HWND>(-1), guiActive = reinterpret_cast<HWND>(-1);
            bool keyWas[256] = {};
            DWORD lastBeat = 0;
            DWORD started = 0;
            int beats = 0;
            UINT rawCount = 0xFFFFFFFF;
            RAWINPUTDEVICE raw[16] = {};
            bool firstHooks = true;
        };

        void DiagHeartbeat(DiagPollState& d, DWORD now, bool front, bool paused, uint8_t mods)
        {
            char mt[32], pads[256], pauses[512];
            const DWORD last = g_lastTick.load();
            const long pauseLeft = PauseLeftMs();
            const int open = g_open.load() ? g_openChest.load() : -1;
            const int pending = g_pending.load();
            LOG("[diag] heartbeat %d: game in front %s, paused %s%ld ms, mods %s, %u frames since the last beat, last frame %ld ms ago, "
                "mode %d screen 0x%02X, free play %s, open %s, pending %s, poller loops %u, slowest pad poll %lu ms, hiding keys %s",
                ++d.beats, front ? "yes" : "NO", paused ? "YES " : "no, ", paused ? pauseLeft : 0L, ModsText(mods, mt, sizeof mt),
                g_dTicks.exchange(0), last ? static_cast<long>(now - last) : -1L, g_dMode.load(), g_dScreen.load() & 0xFF,
                g_freePlay.load() ? "yes" : "no", open >= 0 ? kChests[open].label : "none",
                pending >= 0 && pending <= Settings::kWeaponsPot ? kChests[pending].label : "none", g_dLoops.exchange(0), g_dPollMax.exchange(0),
                g_hidingKeys.load() ? "yes" : "no");
            LOG("[diag] heartbeat %d: window procedure saw %u messages, %u key downs, %u WM_INPUT, kept %u key messages from the game; %ld faults logged",
                d.beats, g_dWndMsgs.exchange(0), g_dWndKeys.exchange(0), g_dWndInput.exchange(0), g_dSwallowed.exchange(0), diag::FaultsLogged());

            // Our window procedures: still in place, or did someone go on top
            // (fine, they chain to us) or replace us outright (not fine).
            const int n = g_windowCount.load(std::memory_order_acquire);
            for (int i = 0; i < n; ++i)
            {
                const HookedWindow& e = g_windows[i];
                if (!IsWindow(e.hwnd)) { LOG("[diag] heartbeat %d: window %p is gone", d.beats, static_cast<void*>(e.hwnd)); continue; }
                const LONG_PTR cur = e.unicode ? GetWindowLongPtrW(e.hwnd, GWLP_WNDPROC) : GetWindowLongPtrA(e.hwnd, GWLP_WNDPROC);
                char cls[32] = {}, who[160] = "ours";
                GetClassNameA(e.hwnd, cls, sizeof cls);
                if (cur != reinterpret_cast<LONG_PTR>(WndProc)) diag::ModuleOf(reinterpret_cast<const void*>(cur), who, sizeof who);
                LOG("[diag] heartbeat %d: window %s %p %s, procedure %s", d.beats, cls, static_cast<void*>(e.hwnd),
                    IsWindowVisible(e.hwnd) ? "visible" : "hidden", who);
            }

            // Focus inside the game's GUI thread: which of its windows has the
            // keyboard. Logged when it changes.
            if (n)
            {
                GUITHREADINFO gti{};
                gti.cbSize = sizeof gti;
                const DWORD tid = GetWindowThreadProcessId(g_windows[0].hwnd, nullptr);
                if (GetGUIThreadInfo(tid, &gti) && (gti.hwndFocus != d.guiFocus || gti.hwndActive != d.guiActive))
                {
                    d.guiFocus = gti.hwndFocus;
                    d.guiActive = gti.hwndActive;
                    char f[400], a[400];
                    diag::DescribeWindow(gti.hwndFocus, f, sizeof f);
                    diag::DescribeWindow(gti.hwndActive, a, sizeof a);
                    LOG("[diag] game GUI thread %lu: keyboard focus %s; active %s", tid, f, a);
                }
            }

            // Raw input the process registered. A keyboard registered with
            // RIDEV_NOLEGACY (flag 0x30) gets no WM_KEYDOWN at all.
            UINT count = 16;
            RAWINPUTDEVICE raw[16] = {};
            const UINT got = GetRegisteredRawInputDevices(raw, &count, sizeof(RAWINPUTDEVICE));
            if (got != static_cast<UINT>(-1) && (got != d.rawCount || memcmp(raw, d.raw, sizeof(RAWINPUTDEVICE) * got) != 0))
            {
                d.rawCount = got;
                memcpy(d.raw, raw, sizeof raw);
                LOG("[diag] raw input registered by this thread's process: %u device(s)", got);
                for (UINT i = 0; i < got; ++i)
                    LOG("[diag]   usage page %02X usage %02X (%s), flags %08lX%s, target %p", raw[i].usUsagePage, raw[i].usUsage,
                        raw[i].usUsagePage == 1 && raw[i].usUsage == 6 ? "keyboard" : raw[i].usUsagePage == 1 && raw[i].usUsage == 2 ? "mouse" : "other",
                        raw[i].dwFlags, (raw[i].dwFlags & RIDEV_NOLEGACY) ? " NOLEGACY: no key messages" : "", static_cast<void*>(raw[i].hwndTarget));
            }

            pad::DiagState(pads, sizeof pads);
            LOG("[diag] heartbeat %d: %s", d.beats, pads);
            diag::TakePauses(pauses, sizeof pauses);
            if (pauses[0]) LOG("[diag] heartbeat %d: %s", d.beats, pauses);

            // Hooks: every one listed on the first beat, then only changes.
            farhook::DiagCheck(d.firstHooks);
            d.firstHooks = false;
            diag::WatchModules();
        }

        void DiagPoll(DiagPollState& d, DWORD now, bool front, bool paused, uint8_t polledMods)
        {
            if (!d.started) d.started = now;

            // Foreground changes, with the window's process. "Game in front: NO"
            // in a heartbeat says the keys are ignored; this says who has them.
            const HWND fg = GetForegroundWindow();
            if (fg != d.fg)
            {
                d.fg = fg;
                char desc[400];
                diag::DescribeWindow(fg, desc, sizeof desc);
                LOG("[diag] foreground window is now %s", desc);
            }

            // Every watched key's press, read straight from the keyboard state
            // with the modifiers held at that moment, and what the poller does
            // with it. The modifiers are read here too, not taken from the
            // poller, which reads none while the game is not in front.
            uint8_t mods = 0;
            if (GetAsyncKeyState(VK_CONTROL) & 0x8000) mods |= Settings::kModCtrl;
            if (GetAsyncKeyState(VK_SHIFT) & 0x8000) mods |= Settings::kModShift;
            if (GetAsyncKeyState(VK_MENU) & 0x8000) mods |= Settings::kModAlt;
            for (int vk = 1; vk < 256; ++vk)
            {
                if (vk == VK_CONTROL || vk == VK_SHIFT || vk == VK_MENU || !DiagWatched(static_cast<uint8_t>(vk))) continue;
                const bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
                if (down && !d.keyWas[vk])
                {
                    char kt[32], mt[32], why[200];
                    Settings::KeyBind k{static_cast<uint8_t>(vk), 0};
                    Settings::KeyText(k, kt, sizeof kt);
                    const int b = Binding(static_cast<uint8_t>(vk), mods);
                    if (!front) snprintf(why, sizeof why, "IGNORED: the game is not the foreground window");
                    else if (paused)
                        snprintf(why, sizeof why, "IGNORED: PsmPauseInput holds the keys for %ld ms more",
                                 PauseLeftMs());
                    else if (b >= 0) snprintf(why, sizeof why, "acted on: opens or closes %s", kChests[b].label);
                    else if (b == -2) snprintf(why, sizeof why, "acted on: the capacity dump key");
                    else if (b == -3) snprintf(why, sizeof why, "acted on: the HideKeysWithModifier toggle");
                    else
                    {
                        // Bound with other modifiers? Then say which, since a
                        // stuck or missing Ctrl is a cause of its own.
                        const Settings::Values& v = Settings::Get();
                        int other = -1;
                        for (int i = 0; i < Settings::kStorages && other < 0; ++i)
                            if (v.key[i].vk == vk) other = i;
                        if (other >= 0)
                        {
                            char want[32];
                            snprintf(why, sizeof why, "not acted on: %s is bound with %s, and %s is held", kChests[other].label,
                                     ModsText(v.key[other].mods, want, sizeof want), ModsText(mods, mt, sizeof mt));
                        }
                        else snprintf(why, sizeof why, "not bound with these modifiers");
                    }
                    // The poller's own modifier read is shown beside ours: it
                    // reads none while the game is not in front, so a gap
                    // between the two is expected then and a clue otherwise.
                    char pt[32];
                    LOG("[diag] key %s pressed with %s held (poller read %s): %s", kt, ModsText(mods, mt, sizeof mt),
                        ModsText(polledMods, pt, sizeof pt), why);
                }
                d.keyWas[vk] = down;
            }

            // A beat every 5 s for the first two minutes, then every 15 s. Measured
            // as time since the last beat, since a DWORD deadline wraps after 49.7
            // days of uptime and then stays ahead of now (#20).
            if (!d.beats || now - d.lastBeat >= (now - d.started < 120000 ? 5000u : 15000u))
            {
                DiagHeartbeat(d, now, front, paused, mods);
                d.lastBeat = now;
            }
        }
#endif

        DWORD WINAPI Poller(LPVOID)
        {
#ifdef PSM_DIAG
            DiagPollState diagState;
            LOG_NOTE("[diag] key poller thread %lu started", GetCurrentThreadId());
#endif
            bool was[Settings::kStorages] = {};
            bool keyWas[Settings::kStorages + 2] = {};   // the storages, then the dump key, then the block toggle
            DWORD since[Settings::kStorages] = {};
            bool held[Settings::kStorages] = {};
            ULONGLONG nextWindowCheck = 0;   // 64-bit, so it survives the 49.7-day wrap
            // 1.0.0 looked for one window class, found nothing on either game
            // build and said nothing, for 24 sessions. Missing it is worth an
            // error line, once, and finding it later is worth a note, once.
            const DWORD pollStart = GetTickCount();
            bool saidMissing = false, saidFound = false;
            // "The keys do nothing" has two causes that look alike from outside: a key
            // press that never reached this thread, and one that did and was refused.
            // The first press is a note, so a default log shows which, and a per-frame
            // hook that never runs is an error, since nothing else can act then.
            bool sawKey = false, saidNoTick = false;
            while (!g_stop.load())
            {
                diag::Beat("Sleep");
                Sleep(16);
                const DWORD now = GetTickCount();
#ifdef PSM_DIAG
                ++g_dLoops;
#endif
                if (GetTickCount64() >= nextWindowCheck)
                {
                    diag::Beat("finding the game windows");
                    const int showing = SubclassGameWindows();
                    if (!showing && !saidMissing && now - pollStart > 60000)
                    {
                        LOG_ERR("[keys] no game window to take keys from after a minute (looked for Root and WindowsLauncherClassName). "
                                "Storage keys still work, but bound keys also reach the game and HideKeysWithModifier does nothing.");
                        saidMissing = true;
                    }
                    else if (showing && saidMissing && !saidFound)
                    {
                        LOG_NOTE("[keys] found the game window after all; bound keys are hidden from the game now");
                        saidFound = true;
                    }
                    nextWindowCheck = GetTickCount64() + 500;
                }

                if (!saidNoTick && now - pollStart > 120000 && !g_lastTick.load())
                {
                    LOG_ERR("[keys] The game's per-frame update has not reached this mod in two minutes, so the storage keys cannot act. "
                            "Another mod may have replaced ModeSwitch.");
                    saidNoTick = true;
                }

                diag::Beat("reading the foreground window");
                const bool front = GameInFront();
                const bool paused = Paused();
                diag::Beat("pad::Poll (XInputGetState)");
#ifdef PSM_DIAG
                const DWORD padStart = GetTickCount();
#endif
                const uint16_t buttons = front ? pad::Poll() : 0;
#ifdef PSM_DIAG
                {
                    const DWORD took = GetTickCount() - padStart;
                    if (took > g_dPollMax.load()) g_dPollMax = took;
                }
#endif
                diag::Beat("reading the keyboard");
                const Settings::Values& v = Settings::Get();

                uint8_t mods = 0;
                if (front)
                {
                    if (KeyDown(VK_CONTROL)) mods |= Settings::kModCtrl;
                    if (KeyDown(VK_SHIFT)) mods |= Settings::kModShift;
                    if (KeyDown(VK_MENU)) mods |= Settings::kModAlt;
                }
                g_hidingKeys.store(v.hideKeysWithModifier && ModsInUse(mods), std::memory_order_relaxed);
#ifdef PSM_DIAG
                diag::Beat("diagnostics");
                DiagPoll(diagState, now, front, paused, mods);
                diag::Beat("reading the keyboard");
#endif
                for (int i = 0; i <= Settings::kStorages + 1; ++i)
                {
                    const Settings::KeyBind& k = i < Settings::kStorages ? v.key[i] : i == Settings::kStorages ? v.dumpKey : v.hideKeysToggleKey;
                    const bool down = front && k.vk && k.mods == mods && KeyDown(k.vk);
                    if (down && !keyWas[i] && !paused)
                    {
                        char t[32];
                        Settings::KeyText(k, t, sizeof t);
                        if (!sawKey) { sawKey = true; LOG_NOTE("[keys] first bound key this session: %s", t); }
                        else LOG("[keys] %s", t);
                        if (i < Settings::kStorages) g_pending = i;
                        else if (i == Settings::kStorages) capacity::RequestDump();
                        else ToggleHideKeys();
                    }
                    keyWas[i] = down;
                }
                {
                    // The Weapon's Pot key.
                    static bool wpKeyWas = false;
                    const Settings::KeyBind& k = v.weaponsPotKey;
                    const bool down = front && k.vk && k.mods == mods && KeyDown(k.vk) && deposit::WeaponsPotInstalled();
                    if (down && !wpKeyWas && !paused)
                    {
                        char t[32];
                        Settings::KeyText(k, t, sizeof t);
                        LOG("[keys] %s", t);
                        g_pending = Settings::kWeaponsPot;
                    }
                    wpKeyWas = down;
                }
#ifdef PSM_DEPOSIT_TEST_KEY
                {
                    // Deposit test (auto-store): Ctrl+F11 with DebugLog=1, in test builds only.
                    // A release leaves it out, because players set DebugLog=1 to send a log.
                    static bool probeWas = false;
                    const bool down = front && v.debugLog && mods == Settings::kModCtrl && KeyDown(VK_F11);
                    if (down && !probeWas && !paused) deposit::DebugNextBagStack();
                    probeWas = down;
                }
#endif
                for (int i = 0; i < Settings::kStorages; ++i)
                {
                    const Settings::PadBind& p = v.pad[i];
                    const bool down = p.press && (buttons & p.press) && (buttons & p.hold) == p.hold;
                    if (down && !was[i])
                    {
                        since[i] = now;
                        held[i] = paused;   // a combo that began while paused never acts
                        if (!paused) g_pending = i;
                    }
                    // Holding a combo for most of a second closes a storage that was
                    // already open when the hold began, in case the press itself was lost.
                    if (down && !held[i] && now - since[i] >= kHoldCloseMs)
                    {
                        held[i] = true;
                        const int cur = g_openChest.load();
                        if (g_open.load() && cur >= 0 && static_cast<int32_t>(since[i] - g_openedAt.load()) > 0)
                        {
                            LOG("[pad] combo held, closing %s", kChests[cur].label);
                            g_pending = cur;
                        }
                    }
                    was[i] = down;
                }
                {
                    // The Weapon's Pot combo, the same as a storage's.
                    static bool wpWas = false, wpHeld = false;
                    static DWORD wpSince = 0;
                    const Settings::PadBind& p = v.weaponsPotPad;
                    const bool down = p.press && (buttons & p.press) && (buttons & p.hold) == p.hold && deposit::WeaponsPotInstalled();
                    if (down && !wpWas)
                    {
                        wpSince = now;
                        wpHeld = paused;
                        if (!paused) g_pending = Settings::kWeaponsPot;
                    }
                    if (down && !wpHeld && now - wpSince >= kHoldCloseMs)
                    {
                        wpHeld = true;
                        const int cur = g_openChest.load();
                        if (g_open.load() && cur >= 0 && static_cast<int32_t>(wpSince - g_openedAt.load()) > 0) g_pending = cur;
                    }
                    wpWas = down;
                }
            }
            g_hidingKeys = false;
#ifdef PSM_DIAG
            LOG_NOTE("[diag] key poller thread stopping");
#endif
            return 0;
        }

        bool Hook(const char* name, uintptr_t target, void* detour, void** orig)
        {
            char why[128];
            if (!farhook::Install(name, target, detour, orig, why, sizeof why))
            {
                LOG_ERR("[storage] hooking %s failed: %s", name, why);
                return false;
            }
            LOG_OK("[storage] hooked %s", name);
            return true;
        }
    }

    bool Start()
    {
        if (!addr::ResolveStorage(A))
        {
            // This is the line Master Looter's Status tab shows as the last error, so
            // it names what was missing and the build, and fits in its 255 characters.
            LOG_ERR("[storage] Storage keys are off: this game build (image %zu bytes) has no match for %s. The [addr] lines in PrivateStorageMaster.log say why.",
                    mem::Game().size, A.missing);
            return false;
        }
        g_view = MakeSs("WareHouseView");
        g_selector = MakeSs("selector-stagechart-self");
        for (int i = 0; i <= Settings::kWeaponsPot; ++i)
        {
            const Chest& c = kChests[i];
            g_itemText[i][0] = MakeSs(c.icon ? c.icon : "");
            g_itemText[i][1] = MakeSs(c.titleHash);
            g_itemText[i][2] = MakeSs(c.modalHash ? c.modalHash : "");
            g_itemText[i][3] = MakeSs(c.extra ? c.extra : "");
            g_itemText[i][4] = MakeSs(c.setInventory);
            g_itemText[i][5] = MakeSs(c.title);
        }
        if (!g_view || !g_selector) { LOG_ERR("[storage] out of memory"); return false; }

        // The open path must never run without the close hook and the frame tick.
        // A failure backs out these four only: the size and stack hooks went in
        // earlier and still have saves to apply to.
        const int firstHook = farhook::Count();
        const bool ok = Hook("WarehouseHandler", A.warehouseHandler, hkHandler, &oHandler) &&
                        Hook("StageClose", A.stageClose, hkStageClose, &oStageClose) &&
                        Hook("InputBlockSet", A.inputBlockSet, hkInputBlock, &oInputBlock) &&
                        Hook("ModeSwitch", A.modeSwitch, hkModeSwitch, &oModeSwitch);
        if (!ok)
        {
            LOG_ERR("[storage] Storage keys are off: a hook could not go in (see the line above). Another mod may have hooked the same place.");
            farhook::RemoveFrom(firstHook);
            return false;
        }
        pad::Init();
        DWORD pollerTid = 0;
        g_poller = CreateThread(nullptr, 0, Poller, nullptr, 0, &pollerTid);
        if (!g_poller) LOG_ERR("[storage] the key poller thread could not start (%lu); no key or combo will work", GetLastError());
        // Diagnostic builds: faults in the plugin or on the poller thread, and
        // a watchdog that says when the poller stops making progress.
        diag::InstallFaultLogger(pollerTid);
        diag::StartWatchdog();
        g_ready = true;
        return true;
    }

    bool Ready() { return g_ready.load(); }
    bool KeyWindowFound()
    {
        const int n = g_windowCount.load(std::memory_order_acquire);
        for (int i = 0; i < n; ++i)
            if (IsWindow(g_windows[i].hwnd) && IsWindowVisible(g_windows[i].hwnd)) return true;
        return false;
    }
    int OpenStorage() { return g_open.load() ? g_openChest.load() : -1; }
    void PauseInput(unsigned ms) { g_pauseUntil = GetTickCount64() + ms; }
    bool HidingKeys() { return g_hidingKeys.load(std::memory_order_relaxed); }

    Play PlayState()
    {
        if (!g_ready.load()) return Play::Unknown;
        const DWORD last = g_lastTick.load();
        if (!last || GetTickCount() - last > 1000) return Play::NotFree;
        return g_freePlay.load() ? Play::Free : Play::NotFree;
    }

    void Stop()
    {
        g_stop = true;
        if (g_poller)
        {
            WaitForSingleObject(g_poller, 1000);
            CloseHandle(g_poller);
            g_poller = nullptr;
        }
        diag::StopWatchdog();
        diag::RemoveFaultLogger();
        RestoreGameWindows();
        pad::Shutdown();
    }
}
