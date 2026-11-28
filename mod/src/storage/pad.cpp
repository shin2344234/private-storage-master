#include "storage/pad.h"

#include <Windows.h>
#include <Xinput.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "core/diag.h"
#include "core/log.h"
#include "core/settings.h"
#include "storage/deposit.h"
#include "game/mem.h"

namespace psm::pad
{
    namespace
    {
        using GetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
        GetStateFn g_get = nullptr;        // our own XInput, never the game's import
        GetStateFn g_gameGet = nullptr;    // what the game's import slot held
        uintptr_t* g_slot = nullptr;       // the game's import slot, patched

        constexpr uint16_t kB = XINPUT_GAMEPAD_B;
        std::atomic<bool> g_hideB{false};
        std::atomic<uint16_t> g_hiding{0};   // pressed buttons of combos in progress, hidden until released

        std::atomic<uint16_t> g_last{0};
        bool g_present[XUSER_MAX_COUNT] = {};
        DWORD g_lastHunt = 0;

        uint16_t HideMask(uint16_t buttons)
        {
            const Settings::Values& v = Settings::Get();
            uint16_t hiding = static_cast<uint16_t>(g_hiding.load() & buttons);   // keep hiding until the button is up
            for (int i = 0; i < Settings::kStorages; ++i)
            {
                const Settings::PadBind& p = v.pad[i];
                if (p.press && (buttons & p.press) && (buttons & p.hold) == p.hold) hiding |= p.press;
            }
            if (deposit::WeaponsPotInstalled())
            {
                const Settings::PadBind& p = v.weaponsPotPad;
                if (p.press && (buttons & p.press) && (buttons & p.hold) == p.hold) hiding |= p.press;
            }
            g_hiding.store(hiding);
            uint16_t mask = hiding;
            if (g_hideB.load())
            {
                if (buttons & kB) mask |= kB;
                else g_hideB = false;
            }
            return mask;
        }

        DWORD WINAPI FilteredGetState(DWORD user, XINPUT_STATE* st)
        {
            const DWORD r = g_gameGet(user, st);
            if (r == ERROR_SUCCESS && st)
            {
                const uint16_t mask = HideMask(st->Gamepad.wButtons);
                st->Gamepad.wButtons = static_cast<uint16_t>(st->Gamepad.wButtons & ~mask);
            }
            return r;
        }

        // The game imports XInputGetState by ordinal 2 from XINPUT1_4.dll (R3E 5.2).
        uintptr_t* FindImportSlot()
        {
            const uintptr_t base = mem::Game().base;
            const auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
            const auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
            const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
            if (!dir.VirtualAddress) return nullptr;
            for (auto* d = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); d->Name; ++d)
            {
                const char* dll = reinterpret_cast<const char*>(base + d->Name);
                // Any loaded library that exports XInputGetState is an XInput, whatever its version.
                HMODULE lib = GetModuleHandleA(dll);
                if (!lib || !GetProcAddress(lib, "XInputGetState")) continue;
                auto* names = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
                auto* slots = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + d->FirstThunk);
                for (; names->u1.AddressOfData; ++names, ++slots)
                {
                    bool match = false;
                    if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) match = IMAGE_ORDINAL64(names->u1.Ordinal) == 2;
                    else
                    {
                        const auto* byName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                        match = strcmp(reinterpret_cast<const char*>(byName->Name), "XInputGetState") == 0;
                    }
                    if (match) return reinterpret_cast<uintptr_t*>(&slots->u1.Function);
                }
            }
            return nullptr;
        }

        bool WriteSlot(uintptr_t* slot, uintptr_t value)
        {
            DWORD old = 0;
            if (!VirtualProtect(slot, sizeof *slot, PAGE_READWRITE, &old)) return false;
            *slot = value;
            VirtualProtect(slot, sizeof *slot, old, &old);
            return true;
        }

        // ------------------------------------------------------------ DualSense
        // hid.dll and cfgmgr32.dll are loaded only when NativeDualSense=1, so the
        // plugin's import table is what it was and nothing changes for anyone else.
        namespace ds
        {
            using GetHidGuidFn = void(__stdcall*)(LPGUID);
            using GetAttributesFn = BOOLEAN(__stdcall*)(HANDLE, PHIDD_ATTRIBUTES);
            using GetPreparsedFn = BOOLEAN(__stdcall*)(HANDLE, PHIDP_PREPARSED_DATA*);
            using FreePreparsedFn = BOOLEAN(__stdcall*)(PHIDP_PREPARSED_DATA);
            using GetCapsFn = LONG(__stdcall*)(PHIDP_PREPARSED_DATA, PHIDP_CAPS);
            using ListSizeFn = CONFIGRET(WINAPI*)(PULONG, LPGUID, DEVINSTID_W, ULONG);
            using ListFn = CONFIGRET(WINAPI*)(LPGUID, DEVINSTID_W, PZZWSTR, ULONG, ULONG);

            GetHidGuidFn g_hidGuid = nullptr;
            GetAttributesFn g_attributes = nullptr;
            GetPreparsedFn g_preparsed = nullptr;
            FreePreparsedFn g_freePreparsed = nullptr;
            GetCapsFn g_caps = nullptr;
            ListSizeFn g_listSize = nullptr;
            ListFn g_list = nullptr;

            constexpr uint16_t kSony = 0x054C;
            constexpr uint16_t kDualSense = 0x0CE6;
            constexpr uint16_t kDualSenseEdge = 0x0DF2;
            constexpr int kMaxPads = 4;
            constexpr DWORD kMaxReport = 128;   // 64 over USB, 78 over Bluetooth

            struct Pad
            {
                HANDLE file = INVALID_HANDLE_VALUE;
                OVERLAPPED ov{};
                uint8_t buf[kMaxReport] = {};
                DWORD len = 0;           // the device's input report length
                bool bluetooth = false;
                bool pending = false;    // a read is out
                bool reported = false;   // the first report has been logged
                uint16_t product = 0;
                uint16_t buttons = 0;    // XInput bits, from the last report
                std::wstring path;
            };
            Pad g_pads[kMaxPads];
            std::vector<std::wstring> g_notOurs;     // HID paths already checked and not a DualSense
            std::vector<std::wstring> g_saidFailed;  // DualSense paths whose open failure is logged

            HANDLE g_thread = nullptr;
            HANDLE g_stop = nullptr;
            std::atomic<uint16_t> g_buttons{0};      // every DualSense's buttons, OR-ed
            std::atomic<bool> g_sawButtons{false};

            bool Contains(const std::vector<std::wstring>& list, const wchar_t* path)
            {
                for (const std::wstring& s : list)
                    if (_wcsicmp(s.c_str(), path) == 0) return true;
                return false;
            }

            std::string Narrow(const std::wstring& w)
            {
                std::string out;
                for (wchar_t c : w) out += c < 0x80 ? static_cast<char>(c) : '?';
                return out;
            }

            bool Load()
            {
                HMODULE hid = LoadLibraryW(L"hid.dll");
                HMODULE cfg = LoadLibraryW(L"cfgmgr32.dll");
                if (!hid || !cfg) return false;
                g_hidGuid = reinterpret_cast<GetHidGuidFn>(GetProcAddress(hid, "HidD_GetHidGuid"));
                g_attributes = reinterpret_cast<GetAttributesFn>(GetProcAddress(hid, "HidD_GetAttributes"));
                g_preparsed = reinterpret_cast<GetPreparsedFn>(GetProcAddress(hid, "HidD_GetPreparsedData"));
                g_freePreparsed = reinterpret_cast<FreePreparsedFn>(GetProcAddress(hid, "HidD_FreePreparsedData"));
                g_caps = reinterpret_cast<GetCapsFn>(GetProcAddress(hid, "HidP_GetCaps"));
                g_listSize = reinterpret_cast<ListSizeFn>(GetProcAddress(cfg, "CM_Get_Device_Interface_List_SizeW"));
                g_list = reinterpret_cast<ListFn>(GetProcAddress(cfg, "CM_Get_Device_Interface_ListW"));
                return g_hidGuid && g_attributes && g_preparsed && g_freePreparsed && g_caps && g_listSize && g_list;
            }

            // The DualSense report's first three button bytes as XInput bits. Byte 0
            // has the d-pad as a hat in its low four bits (8 is centred) and Square,
            // Cross, Circle, Triangle above; byte 1 has L1, R1, L2, R2, Create,
            // Options, L3, R3. L2, R2, PS, the touchpad and Mute have no Xbox name
            // the combos take, so they are left out.
            uint16_t Map(uint8_t b0, uint8_t b1)
            {
                static const uint16_t kHat[8] = {0x0001, 0x0009, 0x0008, 0x000A, 0x0002, 0x0006, 0x0004, 0x0005};
                uint16_t x = (b0 & 0x0F) < 8 ? kHat[b0 & 0x0F] : 0;
                if (b0 & 0x10) x |= XINPUT_GAMEPAD_X;
                if (b0 & 0x20) x |= XINPUT_GAMEPAD_A;
                if (b0 & 0x40) x |= XINPUT_GAMEPAD_B;
                if (b0 & 0x80) x |= XINPUT_GAMEPAD_Y;
                if (b1 & 0x01) x |= XINPUT_GAMEPAD_LEFT_SHOULDER;
                if (b1 & 0x02) x |= XINPUT_GAMEPAD_RIGHT_SHOULDER;
                if (b1 & 0x10) x |= XINPUT_GAMEPAD_BACK;
                if (b1 & 0x20) x |= XINPUT_GAMEPAD_START;
                if (b1 & 0x40) x |= XINPUT_GAMEPAD_LEFT_THUMB;
                if (b1 & 0x80) x |= XINPUT_GAMEPAD_RIGHT_THUMB;
                return x;
            }

            // Report 0x01 over USB has the buttons at byte 8. Over Bluetooth the pad
            // sends the short 0x01 report (buttons at 5) until a program asks it for
            // the full one, and 0x31 (buttons at 9) after; the game asks for it
            // when it drives the triggers. Any other report is left alone.
            void Parse(Pad& p, DWORD got)
            {
                int at = -1;
                if (p.buf[0] == 0x31) at = 9;
                else if (p.buf[0] == 0x01) at = p.bluetooth ? 5 : 8;
                if (at < 0 || got < static_cast<DWORD>(at + 2)) return;
                p.buttons = Map(p.buf[at], p.buf[at + 1]);
                if (!p.reported)
                {
                    p.reported = true;
                    LOG_NOTE("[pad] DualSense reports arriving: report %02X, %lu bytes, buttons at byte %d", p.buf[0], got, at);
                }
            }

            void Close(Pad& p, DWORD error)
            {
                if (p.file == INVALID_HANDLE_VALUE) return;
                if (p.pending)
                {
                    DWORD got = 0;
                    CancelIoEx(p.file, &p.ov);
                    GetOverlappedResult(p.file, &p.ov, &got, TRUE);
                }
                CloseHandle(p.file);
                if (p.ov.hEvent) CloseHandle(p.ov.hEvent);
                if (error) LOG_NOTE("[pad] DualSense gone (read error %lu)", error);
                p = Pad{};
            }

            void Open(const wchar_t* path, uint16_t product)
            {
                Pad* slot = nullptr;
                for (Pad& p : g_pads)
                    if (p.file == INVALID_HANDLE_VALUE) { slot = &p; break; }
                if (!slot) return;
                HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
                if (f == INVALID_HANDLE_VALUE)
                {
                    if (!Contains(g_saidFailed, path))
                    {
                        g_saidFailed.emplace_back(path);
                        LOG_ERR("[pad] found a DualSense but could not open it for reading (%lu). A tool that takes the pad for itself "
                                "can cause this. %s",
                                GetLastError(), Narrow(path).c_str());
                    }
                    return;
                }
                HIDP_CAPS caps{};
                PHIDP_PREPARSED_DATA pre = nullptr;
                if (g_preparsed(f, &pre))
                {
                    g_caps(pre, &caps);
                    g_freePreparsed(pre);
                }
                if (!caps.InputReportByteLength || caps.InputReportByteLength > kMaxReport)
                {
                    if (!Contains(g_saidFailed, path))
                    {
                        g_saidFailed.emplace_back(path);
                        LOG_ERR("[pad] a DualSense reports %u-byte input, which this mod does not read", caps.InputReportByteLength);
                    }
                    CloseHandle(f);
                    return;
                }
                slot->file = f;
                slot->ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                slot->len = caps.InputReportByteLength;
                slot->bluetooth = caps.InputReportByteLength != 64;
                slot->product = product;
                slot->path = path;
                if (!slot->ov.hEvent) { Close(*slot, 0); return; }
                LOG_NOTE("[pad] DualSense%s found over %s (product %04X, %u-byte reports); its buttons count for the combos",
                         product == kDualSenseEdge ? " Edge" : "", slot->bluetooth ? "Bluetooth" : "USB", product, slot->len);
                LOG("[pad] DualSense path %s", Narrow(path).c_str());
            }

            // Every present HID interface. A path seen once and found not to be a
            // DualSense is not opened again.
            void Scan()
            {
                GUID guid{};
                g_hidGuid(&guid);
                ULONG chars = 0;
                if (g_listSize(&chars, &guid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || chars < 2) return;
                std::vector<wchar_t> list(chars);
                if (g_list(&guid, nullptr, list.data(), chars, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return;
                static bool s_first = true;
                int seen = 0;
                for (const wchar_t* path = list.data(); *path; path += wcslen(path) + 1)
                {
                    ++seen;
                    bool open = false;
                    for (const Pad& p : g_pads)
                        if (p.file != INVALID_HANDLE_VALUE && _wcsicmp(p.path.c_str(), path) == 0) open = true;
                    if (open || Contains(g_notOurs, path)) continue;
                    // No access asked for: enough to read the ids of any HID device,
                    // keyboards and mice included, without reading from it.
                    HANDLE probe = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                    if (probe == INVALID_HANDLE_VALUE) continue;
                    HIDD_ATTRIBUTES a{};
                    a.Size = sizeof a;
                    const bool got = g_attributes(probe, &a) != FALSE;
                    CloseHandle(probe);
                    if (!got) continue;
                    if (a.VendorID != kSony || (a.ProductID != kDualSense && a.ProductID != kDualSenseEdge))
                    {
                        g_notOurs.emplace_back(path);
                        continue;
                    }
                    Open(path, a.ProductID);
                }
                if (s_first)
                {
                    s_first = false;
                    int open = 0;
                    for (const Pad& p : g_pads) open += p.file != INVALID_HANDLE_VALUE;
                    LOG_NOTE("[pad] first HID scan: %d devices, %d of them a DualSense open for reading", seen, open);
                }
            }

            // Starts a read, and reads on while reports are already waiting.
            void Read(Pad& p)
            {
                for (int n = 0; n < 16 && p.file != INVALID_HANDLE_VALUE && !p.pending; ++n)
                {
                    HANDLE ev = p.ov.hEvent;
                    p.ov = OVERLAPPED{};
                    p.ov.hEvent = ev;
                    ResetEvent(ev);
                    if (ReadFile(p.file, p.buf, p.len, nullptr, &p.ov))
                    {
                        DWORD got = 0;
                        if (GetOverlappedResult(p.file, &p.ov, &got, FALSE)) Parse(p, got);
                        continue;
                    }
                    const DWORD e = GetLastError();
                    if (e == ERROR_IO_PENDING) p.pending = true;
                    else Close(p, e);
                }
            }

            DWORD WINAPI Reader(void*)
            {
                const ULONGLONG start = GetTickCount64();
                ULONGLONG nextScan = 0;
                bool everFound = false, saidNone = false;
                for (;;)
                {
                    const ULONGLONG now = GetTickCount64();
                    if (now >= nextScan)
                    {
                        Scan();
                        nextScan = now + 2000;
                    }
                    HANDLE waits[kMaxPads + 1];
                    DWORD n = 0;
                    waits[n++] = g_stop;
                    int open = 0;
                    for (Pad& p : g_pads)
                    {
                        Read(p);
                        if (p.file == INVALID_HANDLE_VALUE) continue;
                        ++open;
                        if (p.pending) waits[n++] = p.ov.hEvent;
                    }
                    everFound |= open > 0;
                    if (!everFound && !saidNone && now - start > 60000)
                    {
                        saidNone = true;
                        LOG_NOTE("[pad] NativeDualSense is on and no DualSense has turned up through HID in a minute. "
                                 "HidHide or a tool that takes the pad for itself can hide it.");
                    }
                    if (WaitForMultipleObjects(n, waits, FALSE, 250) == WAIT_OBJECT_0) break;
                    uint16_t all = 0;
                    for (Pad& p : g_pads)
                    {
                        if (p.file == INVALID_HANDLE_VALUE) continue;
                        if (p.pending)
                        {
                            DWORD got = 0;
                            if (GetOverlappedResult(p.file, &p.ov, &got, FALSE))
                            {
                                p.pending = false;
                                Parse(p, got);
                            }
                            else if (GetLastError() != ERROR_IO_INCOMPLETE)
                            {
                                p.pending = false;
                                Close(p, GetLastError());
                                continue;
                            }
                        }
                        all |= p.buttons;
                    }
                    g_buttons = all;
                }
                for (Pad& p : g_pads) Close(p, 0);
                g_buttons = 0;
                return 0;
            }

            void Start()
            {
                if (!Load())
                {
                    LOG_ERR("[pad] NativeDualSense is on but hid.dll or cfgmgr32.dll could not be loaded, so a DualSense is not read");
                    return;
                }
                g_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
                if (g_stop) g_thread = CreateThread(nullptr, 0, Reader, nullptr, 0, nullptr);
                if (!g_thread)
                {
                    LOG_ERR("[pad] NativeDualSense is on but its reader thread could not start (%lu)", GetLastError());
                    return;
                }
                LOG_NOTE("[pad] NativeDualSense is on; reading a DualSense through HID alongside XInput");
            }

            void Stop()
            {
                if (!g_thread) return;
                SetEvent(g_stop);
                WaitForSingleObject(g_thread, 1000);
                CloseHandle(g_thread);
                g_thread = nullptr;
            }

            // "LB+LS" for the log.
            void Names(uint16_t bits, char* out, size_t cap)
            {
                static const struct { uint16_t bit; const char* name; } kNames[] = {
                    {XINPUT_GAMEPAD_LEFT_SHOULDER, "LB"}, {XINPUT_GAMEPAD_RIGHT_SHOULDER, "RB"}, {XINPUT_GAMEPAD_LEFT_THUMB, "LS"},
                    {XINPUT_GAMEPAD_RIGHT_THUMB, "RS"}, {XINPUT_GAMEPAD_A, "A"}, {XINPUT_GAMEPAD_B, "B"}, {XINPUT_GAMEPAD_X, "X"},
                    {XINPUT_GAMEPAD_Y, "Y"}, {XINPUT_GAMEPAD_DPAD_UP, "Up"}, {XINPUT_GAMEPAD_DPAD_DOWN, "Down"},
                    {XINPUT_GAMEPAD_DPAD_LEFT, "Left"}, {XINPUT_GAMEPAD_DPAD_RIGHT, "Right"}, {XINPUT_GAMEPAD_START, "Start"},
                    {XINPUT_GAMEPAD_BACK, "Back"},
                };
                out[0] = 0;
                for (const auto& n : kNames)
                    if (bits & n.bit)
                    {
                        if (out[0]) strcat_s(out, cap, "+");
                        strcat_s(out, cap, n.name);
                    }
            }
        }
    }

    bool Init()
    {
        // Before XInput, which a DualSense read this way does not need.
        if (Settings::Startup().nativeDualSense) ds::Start();
        for (const wchar_t* n : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"})
        {
            if (HMODULE h = LoadLibraryW(n))
            {
                g_get = reinterpret_cast<GetStateFn>(GetProcAddress(h, "XInputGetState"));
                if (g_get) break;
            }
        }
        if (!g_get)
        {
            LOG_ERR("[pad] no XInput library, so controller combos do not work");
            return false;
        }
        bool anyCombo = false;
        for (int i = 0; i < Settings::kStorages; ++i) anyCombo |= Settings::Get().pad[i].press != 0;
        anyCombo |= Settings::Get().weaponsPotPad.press != 0;
        if (!anyCombo) return true;

        g_slot = FindImportSlot();
        uintptr_t cur = 0;
        if (!g_slot || !mem::Read64(reinterpret_cast<uintptr_t>(g_slot), &cur) || !cur)
        {
            LOG_ERR("[pad] the game's XInputGetState import was not found; combos work but the game also sees them");
            g_slot = nullptr;
            return true;
        }
        g_gameGet = reinterpret_cast<GetStateFn>(cur);
        if (!WriteSlot(g_slot, reinterpret_cast<uintptr_t>(&FilteredGetState)))
        {
            LOG_ERR("[pad] could not patch the game's XInputGetState import (%lu); combos work but the game also sees them", GetLastError());
            g_slot = nullptr;
            return true;
        }
        LOG("[pad] filtering the game's XInputGetState import at %p", static_cast<void*>(g_slot));
        return true;
    }

    uint16_t Poll()
    {
        const uint16_t native = ds::g_buttons.load();
        if (native && !ds::g_sawButtons.exchange(true))
        {
            char t[96];
            ds::Names(native, t, sizeof t);
            LOG_NOTE("[pad] first DualSense buttons this session: %s", t[0] ? t : "none the combos use");
        }
        if (!g_get)
        {
            g_last = native;
            return native;
        }
        const DWORD now = GetTickCount();
        // Asking an empty slot is the slow XInput call, so empty slots are asked once a second.
        const bool hunt = now - g_lastHunt >= 1000;
        if (hunt) g_lastHunt = now;
        uint16_t buttons = 0;
        for (DWORD i = 0; i < XUSER_MAX_COUNT; ++i)
        {
            if (!g_present[i] && !hunt) continue;
            XINPUT_STATE st{};
            const bool ok = g_get(i, &st) == ERROR_SUCCESS;
            if (ok != g_present[i]) LOG("[pad] controller %s XInput slot %lu", ok ? "found on" : "gone from", i);
            g_present[i] = ok;
            if (ok) buttons |= st.Gamepad.wButtons;
        }
        buttons |= native;
        g_last = buttons;
        return buttons;
    }

    uint16_t Last() { return g_last.load(); }

    int Slot()
    {
        for (int i = 0; i < XUSER_MAX_COUNT; ++i)
            if (g_present[i]) return i;
        return -1;
    }

    void HideBUntilReleased() { g_hideB = true; }

    void DiagState(char* out, size_t cap)
    {
        if (!cap) return;
        out[0] = 0;
#ifdef PSM_DIAG
        char from[160] = "none";
        if (g_get) diag::ModuleOf(reinterpret_cast<const void*>(g_get), from, sizeof from);
        // What sits in the game's XInputGetState import now. Ours, the game's
        // original, or a third party's (another mod's filter installed later).
        const char* slot = "not patched";
        char other[160] = "";
        if (g_slot)
        {
            uintptr_t cur = 0;
            if (!mem::Read64(reinterpret_cast<uintptr_t>(g_slot), &cur)) slot = "unreadable";
            else if (cur == reinterpret_cast<uintptr_t>(&FilteredGetState)) slot = "ours";
            else if (cur == reinterpret_cast<uintptr_t>(g_gameGet)) slot = "the game's original again";
            else
            {
                slot = "replaced by";
                diag::ModuleOf(reinterpret_cast<const void*>(cur), other, sizeof other);
            }
        }
        snprintf(out, cap, "pad: polling %s, import slot %s%s%s, pads in slots %s%s%s%s, buttons %04X", from, slot, other[0] ? " " : "",
                 other, g_present[0] ? "0" : "-", g_present[1] ? "1" : "-", g_present[2] ? "2" : "-", g_present[3] ? "3" : "-",
                 static_cast<unsigned>(g_last.load()));
#endif
    }

    void Shutdown()
    {
        ds::Stop();
        if (!g_slot || !g_gameGet) return;
        uintptr_t cur = 0;
        if (mem::Read64(reinterpret_cast<uintptr_t>(g_slot), &cur) && cur == reinterpret_cast<uintptr_t>(&FilteredGetState))
            WriteSlot(g_slot, reinterpret_cast<uintptr_t>(g_gameGet));
        g_slot = nullptr;
    }
}
