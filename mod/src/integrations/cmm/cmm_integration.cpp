// Crimson Mod Menu (CMM) integration for Private Storage Master.
//
// CMM is an alternative front-end for the existing settings: every control here
// reads from and writes through to psm::Settings, so PrivateStorageMaster.ini
// remains the source of truth and the mod works unchanged when
// CrimsonModMenu.asi is absent.
//
// Three tabs mirror the ini's own groups: General, Storage (capacities and
// auto-store) and Keys (every keyboard key and controller combo, editable).
//
// Persistence model: mod owned ini, write-through. Each on_setting_changed applies
// the change through Settings::Update, which validates, publishes and writes the
// ini in one step, so a CMM "Save" (on_save_config) only re-commits the snapshot
// through the same path and "Discard" re-reads the ini. Host persistence
// (enable_host_persistence) is not used.
//（enable_host_persistence）。
//
// The host API table is negotiated with the SDK's crimson::v1::LoadApi
// (crimson_mod_menu.hpp), which performs the GetProcAddress lookup, version
// validation and struct_size checks internally.
//
// Binding controls: keyboard keys use CRIMSON_CONTROL_KEYBIND with the SDK's
// readable format ("Ctrl+F1", empty = unbound), converted with the SDK's
// crimson::ParseBinding/SerializeBinding. Controller combos use text inputs in
// the mod's own "LB+LS" format, because a combo's hold/press order matters here
// and the SDK's gamepad binding value is an unordered button bitmask.
//SerializeBinding

#include "integrations/cmm/cmm_integration.h"

#include <Windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// CMM SDK headers (crimson_mod_menu_api.h, crimson_mod_menu.hpp), on the
// include path via CMakeLists.txt. Runtime detection of CrimsonModMenu.asi
// determines whether the integration activates.
#include <crimson_mod_menu_api.h>
#include <crimson_mod_menu.hpp>

#include "core/log.h"
#include "core/settings.h"
#include "version.h"

namespace psm::cmm
{
    namespace
    {
        constexpr const char* kModId = "PrivateStorageMaster";
        constexpr const char* kTabGeneral = "general";
        constexpr const char* kTabStorage = "storage";
        constexpr const char* kTabKeys = "keys";

        constexpr const char* kKeyDesc =
            "Press to open from anywhere, press again to close. Pressing another storage's key while one is open switches straight to that one. Clear the binding to turn the key off.";
        constexpr const char* kPadDesc =
            "Controller combo. Xbox button names joined with +: every button but the last is held, the last is pressed (LB+LS = hold LB, click the left stick). Names: A, B, X, Y, LB, RB, LS, RS, Up, Down, Left, Right, Start, Back. None turns the combo off.";

        crimson::v1::ModHostSession g_session;

        bool KeyEq(const char* a, const char* b) noexcept { return a && b && std::strcmp(a, b) == 0; }


        bool AsBool(const CrimsonSettingValue& v, bool& out) noexcept
        {
            if (v.type != CRIMSON_VALUE_BOOL) return false;
            out = v.bool_val != 0;
            return true;
        }

        // Integer sliders may arrive as INT or FLOAT depending on the host.
        bool AsInt(const CrimsonSettingValue& v, int& out) noexcept
        {
            if (v.type == CRIMSON_VALUE_INT) { out = v.int_val; return true; }
            if (v.type == CRIMSON_VALUE_FLOAT) { out = static_cast<int>(v.float_val); return true; }
            return false;
        }

        // Modifier bits differ between the two: PSM 1=Ctrl 2=Shift 4=Alt,
        // SDK 1=Ctrl 2=Alt 4=Shift. Key codes are Win32 VKs on both sides.
        unsigned ToSdkMods(uint8_t mods) noexcept
        {
            unsigned m = 0;
            if (mods & Settings::kModCtrl) m |= 1u;
            if (mods & Settings::kModAlt) m |= 2u;
            if (mods & Settings::kModShift) m |= 4u;
            return m;
        }

        uint8_t FromSdkMods(unsigned mods) noexcept
        {
            uint8_t m = 0;
            if (mods & 1u) m |= Settings::kModCtrl;
            if (mods & 2u) m |= Settings::kModAlt;
            if (mods & 4u) m |= Settings::kModShift;
            return m;
        }

        // "" means unbound, matching the SDK convention (empty clears the assignment).
        void ToSdkString(const Settings::KeyBind& k, char* out, size_t cap) noexcept
        {
            crimson::Binding b{};
            b.code = k.vk;
            b.modifiers = ToSdkMods(k.mods);
            const std::string s = crimson::SerializeBinding(b);
            std::snprintf(out, cap, "%s", s.c_str());
        }

        // Button names mirror the ones PadText writes (Menu/View are Start/Back aliases).
        struct PadName { const char* name; uint16_t bit; };
        constexpr PadName kPadNames[] = {
            {"Up", XINPUT_GAMEPAD_DPAD_UP}, {"Down", XINPUT_GAMEPAD_DPAD_DOWN},
            {"Left", XINPUT_GAMEPAD_DPAD_LEFT}, {"Right", XINPUT_GAMEPAD_DPAD_RIGHT},
            {"Start", XINPUT_GAMEPAD_START}, {"Menu", XINPUT_GAMEPAD_START},
            {"Back", XINPUT_GAMEPAD_BACK}, {"View", XINPUT_GAMEPAD_BACK},
            {"LS", XINPUT_GAMEPAD_LEFT_THUMB}, {"RS", XINPUT_GAMEPAD_RIGHT_THUMB},
            {"LB", XINPUT_GAMEPAD_LEFT_SHOULDER}, {"RB", XINPUT_GAMEPAD_RIGHT_SHOULDER},
            {"A", XINPUT_GAMEPAD_A}, {"B", XINPUT_GAMEPAD_B},
            {"X", XINPUT_GAMEPAD_X}, {"Y", XINPUT_GAMEPAD_Y},
        };

        // Parses "LB+LS" (hold LB, press LS). Empty or "None" clears the combo.
        // Unknown names, empty tokens and over-long text are refused.
        bool ParsePadText(const char* text, Settings::PadBind& out) noexcept
        {
            out = Settings::PadBind{};
            char buf[128];
            size_t len = 0;
            while (len < sizeof buf - 1 && text[len]) { buf[len] = text[len]; ++len; }
            if (text[len]) return false;   // over-long
            buf[len] = 0;
            char* s = buf;
            while (*s == ' ' || *s == '\t') ++s;
            char* e = s + std::strlen(s);
            while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
            if (!*s || _stricmp(s, "None") == 0) return true;   // unbound
            uint16_t bits[17];
            int n = 0;
            char* p = s;
            while (true)
            {
                char* plus = std::strchr(p, '+');
                if (plus) *plus = 0;
                while (*p == ' ' || *p == '\t') ++p;
                char* te = p + std::strlen(p);
                while (te > p && (te[-1] == ' ' || te[-1] == '\t')) *--te = 0;
                if (!*p || n == 17) return false;
                uint16_t bit = 0;
                for (const PadName& pn : kPadNames)
                    if (_stricmp(p, pn.name) == 0) { bit = pn.bit; break; }
                if (!bit) return false;
                bits[n++] = bit;
                if (!plus) break;
                p = plus + 1;
            }
            for (int i = 0; i + 1 < n; ++i) out.hold = static_cast<uint16_t>(out.hold | bits[i]);
            out.press = bits[n - 1];
            return true;
        }

        // Runs of three or more consecutive numbers are written as "first-last",
        // everything else as plain numbers, comma-separated, like WriteIni does.
        void SerializeNeverMoveArr(const uint16_t* arr, int count, char* out, size_t cap) noexcept
        {
            size_t used = 0;
            out[0] = 0;
            for (int i = 0; i < count && used < cap - 1;)
            {
                int end = i;
                while (end + 1 < count && arr[end + 1] == static_cast<uint16_t>(arr[end] + 1)) ++end;
                char one[24];
                if (end - i >= 2)
                    std::snprintf(one, sizeof one, "%s%u-%u", used ? "," : "", arr[i], arr[end]);
                else
                {
                    end = i;
                    std::snprintf(one, sizeof one, "%s%u", used ? "," : "", arr[i]);
                }
                const size_t w = std::strlen(one);
                if (used + w >= cap) break;
                std::memcpy(out + used, one, w + 1);
                used += w;
                i = end + 1;
            }
        }

        void SerializeNeverMove(const Settings::Values& v, char* out, size_t cap) noexcept
        {
            SerializeNeverMoveArr(v.autoStoreNeverMove, v.autoStoreNeverMoveCount, out, cap);
        }

        // Strict variant of the ini reader's ParseItemList: any malformed token,
        // out-of-range number or overflow past kNeverMoveMax refuses the whole edit
        // instead of silently truncating it.
        bool ParseItemListStrict(const char* text, uint16_t* out, int& count) noexcept
        {
            count = 0;
            const char* p = text;
            while (*p)
            {
                while (*p == ' ' || *p == ',' || *p == '\t') ++p;
                if (!*p) break;
                char* end = nullptr;
                const unsigned long n = strtoul(p, &end, 10);
                if (end == p) return false;
                unsigned long last = n;
                p = end;
                if (*p == '-')
                {
                    last = strtoul(p + 1, &end, 10);
                    if (end == p + 1 || last < n) return false;
                    p = end;
                }
                if (n >= 0xFFFF || last >= 0xFFFF) return false;   // uint16 item numbers
                for (unsigned long k = n; k <= last; ++k)
                {
                    if (count == Settings::kNeverMoveMax) return false;
                    out[count++] = static_cast<uint16_t>(k);
                }
            }
            return true;
        }

        // Everything is built on the caller's stack: the host deep-copies all strings
        // and structs before a query callback returns (crimson_mod_menu_api.h), so
        // nothing here has to stay alive after the callback.

        CrimsonModSettingItem ToggleItem(const char* key, const char* title, const char* desc,
                                         bool def, bool cur, bool restart, bool readOnly) noexcept
        {
            CrimsonModSettingItem it{};
            it.key = key;
            it.title = title;
            it.description = desc;
            it.control_type = CRIMSON_CONTROL_TOGGLE;
            it.default_value = crimson::Value(def);
            it.current_value = crimson::Value(cur);
            it.requires_restart = static_cast<uint8_t>(restart ? 1 : 0);
            it.read_only = static_cast<uint8_t>(readOnly ? 1 : 0);
            return it;
        }

        CrimsonModSettingItem SliderItem(const char* key, const char* title, const char* desc,
                                         int def, int cur, int lo, int hi, bool restart, bool readOnly) noexcept
        {
            CrimsonModSettingItem it{};
            it.key = key;
            it.title = title;
            it.description = desc;
            it.control_type = CRIMSON_CONTROL_SLIDER;
            it.default_value = crimson::Value(def);
            it.current_value = crimson::Value(cur);
            it.constraints.min_value = static_cast<float>(lo);
            it.constraints.max_value = static_cast<float>(hi);
            it.constraints.step = 1.0f;
            it.constraints.is_integer = 1;
            it.constraints.value_format = "%d";
            it.requires_restart = static_cast<uint8_t>(restart ? 1 : 0);
            it.read_only = static_cast<uint8_t>(readOnly ? 1 : 0);
            return it;
        }

        CrimsonModSettingItem NumberItem(const char* key, const char* title, const char* desc,
                                         int def, int cur, int lo, int hi, bool restart) noexcept
        {
            CrimsonModSettingItem it{};
            it.key = key;
            it.title = title;
            it.description = desc;
            it.control_type = CRIMSON_CONTROL_NUMBER;
            it.default_value = crimson::Value(def);
            it.current_value = crimson::Value(cur);
            it.constraints.min_value = static_cast<float>(lo);
            it.constraints.max_value = static_cast<float>(hi);
            it.constraints.step = 1.0f;
            it.constraints.is_integer = 1;
            it.constraints.value_format = "%d";
            it.requires_restart = static_cast<uint8_t>(restart ? 1 : 0);
            return it;
        }

        // Keyboard key capture; the value is the SDK's readable binding string.
        CrimsonModSettingItem KeybindItem(const char* key, const char* title, const char* desc,
                                          const char* defStr, const char* curStr) noexcept
        {
            CrimsonModSettingItem it{};
            it.key = key;
            it.title = title;
            it.description = desc;
            it.control_type = CRIMSON_CONTROL_KEYBIND;
            it.default_value = crimson::Value(defStr);
            it.current_value = crimson::Value(curStr);
            return it;
        }

        // Single-line text input, used for controller combos and the never-move list.
        CrimsonModSettingItem TextItem(const char* key, const char* title, const char* desc,
                                       const char* defStr, const char* curStr, uint32_t maxLen) noexcept
        {
            CrimsonModSettingItem it{};
            it.key = key;
            it.title = title;
            it.description = desc;
            it.control_type = CRIMSON_CONTROL_TEXT;
            it.default_value = crimson::Value(defStr);
            it.current_value = crimson::Value(curStr);
            it.constraints.max_length = maxLen;
            return it;
        }

        CrimsonModSection Section(const char* key, const char* title,
                                  const CrimsonModSettingItem* items, uint32_t count) noexcept
        {
            CrimsonModSection s{};
            s.key = key;
            s.title = title;
            s.items = items;
            s.item_count = count;
            return s;
        }

        // Item keys mirror the ini key names ("<Storage>Slots", "<Storage>Key",
        // "AutoStore<Storage>", "Enabled", ...), so a CMM entry and its ini line
        // are easy to tell apart.

        enum class Field
        {
            None,
            Enabled, DebugLog, HideKeysWithModifier, NativeDualSense, LeaveCapacityAlone,
            StackMultiplier, Slots, PrivateStorageExpansions,
            AutoStore, AutoStoreOnlyGained, AutoStoreWeaponsPot, AutoStoreTo, AutoStoreNeverMove,
            Key, Pad,
        };

        struct Target
        {
            Field field = Field::None;
            int index = -1;   // storage index, or one of the kBind* constants for Key/Pad
        };

        // Index values for Field::Key / Field::Pad beyond the kStorages storage slots.
        // Field::Key
        constexpr int kBindDumpKey = Settings::kStorages;          // CapacityDumpKey
        constexpr int kBindHideToggle = kBindDumpKey + 1;          // HideKeysToggleKey
        constexpr int kBindWeaponsPotKey = kBindHideToggle + 1;    // WeaponsPotKey
        constexpr int kBindWeaponsPotPad = kBindWeaponsPotKey + 1; // WeaponsPotPad (Field::Pad)

        // "<Storage><suffix>" -> storage index, or -1. Suffixes in use: Slots, Key, Pad.
        int StorageIndexForSuffix(const char* item, const char* suffix) noexcept
        {
            const size_t n = std::strlen(item);
            const size_t s = std::strlen(suffix);
            if (n <= s || std::strcmp(item + n - s, suffix) != 0) return -1;
            for (int i = 0; i < Settings::kStorages; ++i)
            {
                const char* name = Settings::StorageKeyName(i);
                if (std::strlen(name) == n - s && std::strncmp(item, name, n - s) == 0) return i;
            }
            return -1;
        }

        // "AutoStore<Storage>" -> storage index, or -1. "AutoStore", "AutoStoreOnlyGained",
        // "AutoStoreWeaponsPot" and "AutoStoreNeverMove" match no storage name, so they
        // stay scalars.
        int StorageIndexForAutoStoreKey(const char* item) noexcept
        {
            if (std::strncmp(item, "AutoStore", 9) != 0) return -1;
            const char* rest = item + 9;
            for (int i = 0; i < Settings::kStorages; ++i)
                if (KeyEq(rest, Settings::StorageKeyName(i))) return i;
            return -1;
        }

        Target Resolve(const char* tab, const char* item) noexcept
        {
            Target t;
            if (!tab || !item) return t;
            if (KeyEq(tab, kTabGeneral))
            {
                if (KeyEq(item, "Enabled")) t.field = Field::Enabled;
                else if (KeyEq(item, "DebugLog")) t.field = Field::DebugLog;
                else if (KeyEq(item, "HideKeysWithModifier")) t.field = Field::HideKeysWithModifier;
                else if (KeyEq(item, "NativeDualSense")) t.field = Field::NativeDualSense;
                else if (KeyEq(item, "LeaveCapacityAlone")) t.field = Field::LeaveCapacityAlone;
                else if (KeyEq(item, "StackMultiplier")) t.field = Field::StackMultiplier;
            }
            else if (KeyEq(tab, kTabStorage))
            {
                if (KeyEq(item, "AutoStore")) t.field = Field::AutoStore;
                else if (KeyEq(item, "AutoStoreOnlyGained")) t.field = Field::AutoStoreOnlyGained;
                else if (KeyEq(item, "AutoStoreWeaponsPot")) t.field = Field::AutoStoreWeaponsPot;
                else if (KeyEq(item, "AutoStoreNeverMove")) t.field = Field::AutoStoreNeverMove;
                else if (KeyEq(item, "PrivateStorageExpansions")) t.field = Field::PrivateStorageExpansions;
                else if ((t.index = StorageIndexForSuffix(item, "Slots")) >= 0) t.field = Field::Slots;
                else if ((t.index = StorageIndexForAutoStoreKey(item)) >= 0) t.field = Field::AutoStoreTo;
            }
            else if (KeyEq(tab, kTabKeys))
            {
                if (KeyEq(item, "CapacityDumpKey")) { t.field = Field::Key; t.index = kBindDumpKey; }
                else if (KeyEq(item, "HideKeysToggleKey")) { t.field = Field::Key; t.index = kBindHideToggle; }
                else if (KeyEq(item, "WeaponsPotKey")) { t.field = Field::Key; t.index = kBindWeaponsPotKey; }
                else if (KeyEq(item, "WeaponsPotPad")) { t.field = Field::Pad; t.index = kBindWeaponsPotPad; }
                else if ((t.index = StorageIndexForSuffix(item, "Key")) >= 0) t.field = Field::Key;
                else if ((t.index = StorageIndexForSuffix(item, "Pad")) >= 0) t.field = Field::Pad;
            }
            return t;
        }

        // Field accessors for the bind indices. Resolve only produces storage indices
        // 0..kStorages-1 or the kBind* constants; the clamp is defensive only.
        Settings::KeyBind& KeyAt(Settings::Values& v, int index) noexcept
        {
            if (index == kBindDumpKey) return v.dumpKey;
            if (index == kBindHideToggle) return v.hideKeysToggleKey;
            if (index == kBindWeaponsPotKey) return v.weaponsPotKey;
            return v.key[index >= 0 && index < Settings::kStorages ? index : 0];
        }
        const Settings::KeyBind& KeyAt(const Settings::Values& v, int index) noexcept
        {
            if (index == kBindDumpKey) return v.dumpKey;
            if (index == kBindHideToggle) return v.hideKeysToggleKey;
            if (index == kBindWeaponsPotKey) return v.weaponsPotKey;
            return v.key[index >= 0 && index < Settings::kStorages ? index : 0];
        }
        Settings::PadBind& PadAt(Settings::Values& v, int index) noexcept
        {
            if (index == kBindWeaponsPotPad) return v.weaponsPotPad;
            return v.pad[index >= 0 && index < Settings::kStorages ? index : 0];
        }
        const Settings::PadBind& PadAt(const Settings::Values& v, int index) noexcept
        {
            if (index == kBindWeaponsPotPad) return v.weaponsPotPad;
            return v.pad[index >= 0 && index < Settings::kStorages ? index : 0];
        }

        struct ParsedValue
        {
            enum Kind { None, Bool, Int, Key, Pad, NeverMove } kind = None;
            bool b = false;
            int n = 0;
            Settings::KeyBind key{};
            Settings::PadBind pad{};
            crimson::Binding sdk{};        // canonical form of a parsed keyboard binding
            uint16_t never[Settings::kNeverMoveMax]{};
            int neverCount = 0;
        };

        bool IsBoolField(Field f) noexcept
        {
            switch (f)
            {
                case Field::Enabled: case Field::DebugLog: case Field::HideKeysWithModifier:
                case Field::NativeDualSense: case Field::LeaveCapacityAlone:
                case Field::AutoStore: case Field::AutoStoreOnlyGained:
                case Field::AutoStoreWeaponsPot: case Field::AutoStoreTo:
                    return true;
                default: return false;
            }
        }

        bool IsIntField(Field f) noexcept
        {
            return f == Field::StackMultiplier || f == Field::Slots || f == Field::PrivateStorageExpansions;
        }

        // Keyboard binding string -> KeyBind. Empty or "None" clears the binding.
        bool ParseKeyValue(const CrimsonSettingValue& value, ParsedValue& pv) noexcept
        {
            if (value.type != CRIMSON_VALUE_STRING || !value.str_val) return false;
            char text[128];
            size_t len = 0;
            while (len < sizeof text - 1 && value.str_val[len]) { text[len] = value.str_val[len]; ++len; }
            if (value.str_val[len]) return false;   // over-long
            text[len] = 0;
            char* s = text;
            while (*s == ' ' || *s == '\t') ++s;
            char* e = s + std::strlen(s);
            while (e > s && (e[-1] == ' ' || e[-1] == '\t')) *--e = 0;
            if (!*s || _stricmp(s, "None") == 0)
            {
                pv.key = Settings::KeyBind{};
                pv.sdk = crimson::Binding{};
                return true;
            }
            crimson::Binding b{};
            if (!crimson::ParseBinding(s, b, false) || b.gamepad || !b.code || b.code > 255) return false;
            pv.sdk = b;
            pv.key.vk = static_cast<uint8_t>(b.code);
            pv.key.mods = FromSdkMods(b.modifiers);
            return true;
        }

        bool ParsePadValue(const CrimsonSettingValue& value, ParsedValue& pv) noexcept
        {
            if (value.type != CRIMSON_VALUE_STRING || !value.str_val) return false;
            return ParsePadText(value.str_val, pv.pad);
        }

        bool ParseNeverMoveValue(const CrimsonSettingValue& value, ParsedValue& pv) noexcept
        {
            if (value.type != CRIMSON_VALUE_STRING || !value.str_val) return false;
            return ParseItemListStrict(value.str_val, pv.never, pv.neverCount);
        }

        bool ParseFieldValue(const Target& t, const CrimsonSettingValue& value, ParsedValue& pv) noexcept
        {
            pv = ParsedValue{};
            if (IsBoolField(t.field))
            {
                if (!AsBool(value, pv.b)) return false;
                pv.kind = ParsedValue::Bool;
                return true;
            }
            if (IsIntField(t.field))
            {
                if (!AsInt(value, pv.n)) return false;
                pv.kind = ParsedValue::Int;
                return true;
            }
            switch (t.field)
            {
                case Field::Key: pv.kind = ParsedValue::Key; return ParseKeyValue(value, pv);
                case Field::Pad: pv.kind = ParsedValue::Pad; return ParsePadValue(value, pv);
                case Field::AutoStoreNeverMove: pv.kind = ParsedValue::NeverMove; return ParseNeverMoveValue(value, pv);
                default: return false;
            }
        }

        void ApplyParsed(Settings::Values& v, const Target& t, const ParsedValue& pv) noexcept
        {
            if (pv.kind == ParsedValue::Bool)
            {
                switch (t.field)
                {
                    case Field::Enabled: v.enabled = pv.b; break;
                    case Field::DebugLog: v.debugLog = pv.b; break;
                    case Field::HideKeysWithModifier: v.hideKeysWithModifier = pv.b; break;
                    case Field::NativeDualSense: v.nativeDualSense = pv.b; break;
                    case Field::LeaveCapacityAlone: v.leaveCapacityAlone = pv.b; break;
                    case Field::AutoStore: v.autoStore = pv.b; break;
                    case Field::AutoStoreOnlyGained: v.autoStoreOnlyGained = pv.b; break;
                    case Field::AutoStoreWeaponsPot: v.autoStoreWeaponsPot = pv.b; break;
                    case Field::AutoStoreTo:
                        if (t.index >= 0 && t.index < Settings::kStorages) v.autoStoreTo[t.index] = pv.b;
                        break;
                    default: break;
                }
                return;
            }
            if (pv.kind == ParsedValue::Int)
            {
                switch (t.field)
                {
                    case Field::StackMultiplier: v.stackMultiplier = pv.n; break;
                    case Field::Slots:
                        if (t.index >= 0 && t.index < Settings::kStorages) v.slots[t.index] = pv.n;
                        break;
                    case Field::PrivateStorageExpansions: v.privateStorageExpansions = pv.n; break;
                    default: break;
                }
                return;
            }
            if (pv.kind == ParsedValue::Key) { KeyAt(v, t.index) = pv.key; return; }
            if (pv.kind == ParsedValue::Pad) { PadAt(v, t.index) = pv.pad; return; }
            if (pv.kind == ParsedValue::NeverMove)
            {
                std::memcpy(v.autoStoreNeverMove, pv.never, sizeof pv.never);
                v.autoStoreNeverMoveCount = pv.neverCount;
            }
        }

        bool ReadBool(const Settings::Values& v, const Target& t, bool& out) noexcept
        {
            switch (t.field)
            {
                case Field::Enabled: out = v.enabled; return true;
                case Field::DebugLog: out = v.debugLog; return true;
                case Field::HideKeysWithModifier: out = v.hideKeysWithModifier; return true;
                case Field::NativeDualSense: out = v.nativeDualSense; return true;
                case Field::LeaveCapacityAlone: out = v.leaveCapacityAlone; return true;
                case Field::AutoStore: out = v.autoStore; return true;
                case Field::AutoStoreOnlyGained: out = v.autoStoreOnlyGained; return true;
                case Field::AutoStoreWeaponsPot: out = v.autoStoreWeaponsPot; return true;
                case Field::AutoStoreTo:
                    if (t.index >= 0 && t.index < Settings::kStorages) { out = v.autoStoreTo[t.index]; return true; }
                    return false;
                default: return false;
            }
        }

        bool ReadInt(const Settings::Values& v, const Target& t, int& out) noexcept
        {
            switch (t.field)
            {
                case Field::StackMultiplier: out = v.stackMultiplier; return true;
                case Field::Slots:
                    if (t.index >= 0 && t.index < Settings::kStorages) { out = v.slots[t.index]; return true; }
                    return false;
                case Field::PrivateStorageExpansions: out = v.privateStorageExpansions; return true;
                default: return false;
            }
        }

        // Compares the committed value against the request in each side's canonical
        // form, so naming or ordering differences in the host's string do not cause
        // false mismatches.
        bool ReadMatches(const Settings::Values& cur, const Target& t, const ParsedValue& pv) noexcept
        {
            switch (pv.kind)
            {
                case ParsedValue::Bool:
                {
                    bool c = false;
                    return ReadBool(cur, t, c) && c == pv.b;
                }
                case ParsedValue::Int:
                {
                    int c = 0;
                    return ReadInt(cur, t, c) && c == pv.n;
                }
                case ParsedValue::Key:
                {
                    char a[64], b[64];
                    ToSdkString(KeyAt(cur, t.index), a, sizeof a);
                    const std::string s = crimson::SerializeBinding(pv.sdk);
                    std::snprintf(b, sizeof b, "%s", s.c_str());
                    return std::strcmp(a, b) == 0;
                }
                case ParsedValue::Pad:
                {
                    char a[64], b[64];
                    Settings::PadText(PadAt(cur, t.index), a, sizeof a);
                    Settings::PadText(pv.pad, b, sizeof b);
                    return std::strcmp(a, b) == 0;
                }
                case ParsedValue::NeverMove:
                {
                    char a[512], b[512];
                    SerializeNeverMove(cur, a, sizeof a);
                    SerializeNeverMoveArr(pv.never, pv.neverCount, b, sizeof b);
                    return std::strcmp(a, b) == 0;
                }
                default: return false;
            }
        }

        void RefreshTab(const char* tab) noexcept
        {
            if (g_session.IsRegistered() && g_session.Api().refresh && tab)
                g_session.Api().refresh(kModId, tab, CRIMSON_REFRESH_TAB);
        }

        void RefreshAll() noexcept
        {
            RefreshTab(kTabGeneral);
            RefreshTab(kTabStorage);
            RefreshTab(kTabKeys);
        }

        // All of them run on host threads; nothing may throw across the ABI boundary.

        int GetModInfo(const char*, CrimsonModInfo* out, void*)
        {
            try
            {
                if (!out) return 0;
                out->mod_name = PSM_NAME;
                out->mod_description =
                    "Opens Private Storage and the other camp and town storages from anywhere, and can raise "
                    "their capacity. Changes here write straight through to PrivateStorageMaster.ini.";
                return 1;
            }
            catch (...) { return 0; }
        }

        const CrimsonModTabDescriptor kTabs[] = {
            {kTabGeneral, "General"},
            {kTabStorage, "Storage"},
            {kTabKeys, "Keys"},
        };

        int GetTabs(const char*, CrimsonModTabList* out, void*)
        {
            try
            {
                if (!out) return 0;
                out->tabs = kTabs;
                out->tab_count = static_cast<uint32_t>(sizeof kTabs / sizeof kTabs[0]);
                return 1;
            }
            catch (...) { return 0; }
        }

        int GetTabContent(const char* tabKey, const char*, CrimsonModTabContent* out, void*)
        {
            try
            {
                if (!out || !tabKey) return 0;
                const Settings::Values& cur = Settings::Get();
                const Settings::Values def = Settings::Defaults();

                if (KeyEq(tabKey, kTabGeneral))
                {
                    CrimsonModSettingItem items[6];
                    items[0] = ToggleItem("Enabled", "Enabled",
                        "1 turns the mod on. 0 loads it and does nothing. Takes effect next game start.",
                        def.enabled, cur.enabled, true, false);
                    items[1] = ToggleItem("DebugLog", "Debug logging",
                        "Writes everything the mod does to PrivateStorageMaster.log. Turn it on for a bug report.",
                        def.debugLog, cur.debugLog, false, false);
                    items[2] = ToggleItem("HideKeysWithModifier", "Hide function keys with a modifier held",
                        "While a storage key's modifier (Ctrl, Shift, Alt) is held, F1-F12 stay away from the game, so a slip off Ctrl+F1 goes nowhere.",
                        def.hideKeysWithModifier, cur.hideKeysWithModifier, false, false);
                    items[3] = ToggleItem("NativeDualSense", "Native DualSense support",
                        "Also read a DualSense or DualSense Edge through HID for the controller combos. Read once at startup.",
                        def.nativeDualSense, cur.nativeDualSense, true, false);
                    items[4] = ToggleItem("LeaveCapacityAlone", "Leave capacity alone",
                        "Change no storage sizes; only the open-from-anywhere keys work. Takes effect next game start.",
                        def.leaveCapacityAlone, cur.leaveCapacityAlone, true, false);
                    items[5] = SliderItem("StackMultiplier", "Stack size multiplier",
                        "How much of one item a slot holds, as a multiple of the game's own limit. 1 changes nothing.",
                        def.stackMultiplier, cur.stackMultiplier, 1, Settings::kMaxStackMultiplier, false, false);

                    CrimsonModSection sections[1];
                    sections[0] = Section("main", "General", &items[0], 6);
                    out->sections = sections;
                    out->section_count = 1;
                    return 1;
                }

                if (KeyEq(tabKey, kTabStorage))
                {
                    CrimsonModSettingItem items[23];
                    char slotKeys[Settings::kStorages][48];
                    char autoKeys[Settings::kStorages][48];
                    char autoTitles[Settings::kStorages][64];
                    char neverCur[512], neverDef[512];
                    uint32_t n = 0;
                    for (int i = 0; i < Settings::kStorages; ++i)
                    {
                        std::snprintf(slotKeys[i], sizeof slotKeys[i], "%sSlots", Settings::StorageKeyName(i));
                        // kFixedSlots sizes (Bird Feed) are forced by Settings::Clamp, so the
                        // slider is read-only there.
                        const bool fixed = Settings::kFixedSlots[i] != 0;
                        items[n++] = SliderItem(slotKeys[i], Settings::StorageLabel(i),
                            fixed ? "Fixed at the game's own size; the plugin ignores this line."
                                  : "Slots for this storage. 0 keeps the game's size. Takes effect next game start.",
                            def.slots[i], cur.slots[i], 0, Settings::kMaxSlots, true, fixed);
                    }
                    items[n++] = NumberItem("PrivateStorageExpansions", "Story slots to add on top",
                        "How many slots story progress adds to Private Storage. -1 reads it from your save. Takes effect next game start.",
                        def.privateStorageExpansions, cur.privateStorageExpansions, -1, Settings::kMaxSlots, true);
                    items[n++] = ToggleItem("AutoStore", "Auto-store loot",
                        "Loot goes straight into storage when a looting mod reports each pickup; off until you turn it on.",
                        def.autoStore, cur.autoStore, false, false);
                    items[n++] = ToggleItem("AutoStoreOnlyGained", "Move only what you just picked up",
                        "1 moves only the amount just picked up, so what you already carried stays in the bag. 0 moves the whole stack.",
                        def.autoStoreOnlyGained, cur.autoStoreOnlyGained, false, false);
                    items[n++] = ToggleItem("AutoStoreWeaponsPot", "Store loot in the Weapon's Pot",
                        "Sends weapons to the Weapon's Pot (MJ7L's Weapon's Pot mod) before every other storage. It takes weapons only; without that mod this does nothing.",
                        def.autoStoreWeaponsPot, cur.autoStoreWeaponsPot, false, false);
                    for (int i = 0; i < Settings::kStorages; ++i)
                    {
                        std::snprintf(autoKeys[i], sizeof autoKeys[i], "AutoStore%s", Settings::StorageKeyName(i));
                        std::snprintf(autoTitles[i], sizeof autoTitles[i], "Store loot in %s", Settings::StorageLabel(i));
                        // Settings::Clamp forces autoStoreTo[kTownWarehouse] off: Camp
                        // Provisions is never a loot target, so the toggle is read-only.
                        const bool forced = i == Settings::kTownWarehouse;
                        items[n++] = ToggleItem(autoKeys[i], autoTitles[i],
                            forced ? "Camp Provisions holds packaged trade goods and is never a loot target."
                                   : "Allow this storage to receive loot.",
                            def.autoStoreTo[i], cur.autoStoreTo[i], false, forced);
                    }
                    SerializeNeverMove(cur, neverCur, sizeof neverCur);
                    SerializeNeverMove(def, neverDef, sizeof neverDef);
                    items[n++] = TextItem("AutoStoreNeverMove", "Items that never move",
                        "Item numbers that never auto-store, separated by commas, with ranges written as 1980-1999, at most 64. Empty clears the list.",
                        neverDef, neverCur, 512);

                    CrimsonModSection sections[2];
                    sections[0] = Section("capacity", "Capacities", &items[0], 10);
                    sections[1] = Section("autostore", "Auto-store", &items[10], n - 10);
                    out->sections = sections;
                    out->section_count = 2;
                    return 1;
                }

                if (KeyEq(tabKey, kTabKeys))
                {
                    CrimsonModSettingItem items[22];
                    char keyBuf[22][40];
                    char titleBuf[22][72];
                    char curBuf[22][64];
                    char defBuf[22][64];
                    uint32_t n = 0;
                    for (int i = 0; i < Settings::kStorages; ++i)
                    {
                        const char* name = Settings::StorageKeyName(i);
                        const char* label = Settings::StorageLabel(i);
                        std::snprintf(keyBuf[n], sizeof keyBuf[n], "%sKey", name);
                        std::snprintf(titleBuf[n], sizeof titleBuf[n], "%s key", label);
                        ToSdkString(cur.key[i], curBuf[n], sizeof curBuf[n]);
                        ToSdkString(def.key[i], defBuf[n], sizeof defBuf[n]);
                        items[n] = KeybindItem(keyBuf[n], titleBuf[n], kKeyDesc, defBuf[n], curBuf[n]);
                        ++n;
                        std::snprintf(keyBuf[n], sizeof keyBuf[n], "%sPad", name);
                        std::snprintf(titleBuf[n], sizeof titleBuf[n], "%s controller combo", label);
                        Settings::PadText(cur.pad[i], curBuf[n], sizeof curBuf[n]);
                        Settings::PadText(def.pad[i], defBuf[n], sizeof defBuf[n]);
                        items[n] = TextItem(keyBuf[n], titleBuf[n], kPadDesc, defBuf[n], curBuf[n], 64);
                        ++n;
                    }
                    std::snprintf(keyBuf[n], sizeof keyBuf[n], "CapacityDumpKey");
                    std::snprintf(titleBuf[n], sizeof titleBuf[n], "Capacity dump key");
                    ToSdkString(cur.dumpKey, curBuf[n], sizeof curBuf[n]);
                    ToSdkString(def.dumpKey, defBuf[n], sizeof defBuf[n]);
                    items[n] = KeybindItem(keyBuf[n], titleBuf[n],
                        "Writes the size and contents count of every storage to the log. Clear to turn it off.",
                        defBuf[n], curBuf[n]);
                    ++n;
                    std::snprintf(keyBuf[n], sizeof keyBuf[n], "HideKeysToggleKey");
                    std::snprintf(titleBuf[n], sizeof titleBuf[n], "Toggle held-key hiding");
                    ToSdkString(cur.hideKeysToggleKey, curBuf[n], sizeof curBuf[n]);
                    ToSdkString(def.hideKeysToggleKey, defBuf[n], sizeof defBuf[n]);
                    items[n] = KeybindItem(keyBuf[n], titleBuf[n],
                        "Turns Hide function keys with a modifier held on and off while you play, and saves it. Clear for no key.",
                        defBuf[n], curBuf[n]);
                    ++n;
                    std::snprintf(keyBuf[n], sizeof keyBuf[n], "WeaponsPotKey");
                    std::snprintf(titleBuf[n], sizeof titleBuf[n], "Weapon's Pot key");
                    ToSdkString(cur.weaponsPotKey, curBuf[n], sizeof curBuf[n]);
                    ToSdkString(def.weaponsPotKey, defBuf[n], sizeof defBuf[n]);
                    items[n] = KeybindItem(keyBuf[n], titleBuf[n],
                        "Opens the Weapon's Pot (MJ7L's Weapon's Pot mod) from anywhere; press again to close. Does nothing without that mod.",
                        defBuf[n], curBuf[n]);
                    ++n;
                    std::snprintf(keyBuf[n], sizeof keyBuf[n], "WeaponsPotPad");
                    std::snprintf(titleBuf[n], sizeof titleBuf[n], "Weapon's Pot controller combo");
                    Settings::PadText(cur.weaponsPotPad, curBuf[n], sizeof curBuf[n]);
                    Settings::PadText(def.weaponsPotPad, defBuf[n], sizeof defBuf[n]);
                    items[n] = TextItem(keyBuf[n], titleBuf[n],
                        "Controller combo for the Weapon's Pot. Same +/- format as the storage combos. Does nothing without that mod.",
                        defBuf[n], curBuf[n], 64);
                    ++n;

                    CrimsonModSection sections[2];
                    sections[0] = Section("storages", "Storage keys", &items[0], 2 * Settings::kStorages);
                    sections[1] = Section("other", "Other bindings", &items[2 * Settings::kStorages], n - 2 * Settings::kStorages);
                    out->sections = sections;
                    out->section_count = 2;
                    return 1;
                }
                return 0;
            }
            catch (...) { return 0; }
        }

        void OnSettingChanged(const char* tab, const char* item, const CrimsonSettingValue* value, void*)
        {
            try
            {
                if (!tab || !item || !value) return;
                const Target t = Resolve(tab, item);
                if (t.field == Field::None) return;

                ParsedValue pv;
                if (!ParseFieldValue(t, *value, pv))
                {
                    LOG_ERR("[cmm] %s: could not parse the new value; kept the old one", item);
                    RefreshTab(tab);
                    return;
                }

                // Write-through: applies the change through Settings::Update, which
                // validates, publishes and writes PrivateStorageMaster.ini in one step.
                // PrivateStorageMaster.ini。
                char why[160] = {};
                const bool ok = Settings::Update([&](Settings::Values& v) { ApplyParsed(v, t, pv); }, why, sizeof why);
                if (!ok)
                    LOG_ERR("[cmm] %s: %s", item, why[0] ? why : "change refused");

                // CommitLocked validation (Bindable keys, Clamp, Deduplicate) may have
                // adjusted or refused the value; read it back and snap the menu to the
                // real value when it differs from the request.
                if (!ok || !ReadMatches(Settings::Get(), t, pv))
                    RefreshTab(tab);
            }
            catch (...) {}
        }

        void OnSaveConfig(const CrimsonModConfigEntry* entries, uint32_t count, void*)
        {
            try
            {
                if (!entries || !count) return;
                // Every change already wrote through to the ini; re-apply the snapshot in
                // a single commit so a CMM Save always lands through the existing settings
                // path (mod owned ini, not host persistence).
                char why[160] = {};
                Settings::Update([&](Settings::Values& v)
                {
                    for (uint32_t i = 0; i < count; ++i)
                    {
                        const Target t = Resolve(entries[i].tab_key, entries[i].item_key);
                        if (t.field == Field::None) continue;
                        ParsedValue pv;
                        if (!ParseFieldValue(t, entries[i].value, pv))
                        {
                            LOG_ERR("[cmm] %s: could not parse the saved value; skipped", entries[i].item_key);
                            continue;
                        }
                        ApplyParsed(v, t, pv);
                    }
                }, why, sizeof why);
                RefreshAll();
            }
            catch (...) {}
        }

        void OnResetDefaults(const char*, void*)
        {
            try
            {
                // Reset every field this integration exposes; the internal version
                // counters and the one-time import flag are not settings and stay
                // untouched. Handles a null tab (global reset) by refreshing all tabs.
                const Settings::Values def = Settings::Defaults();
                char why[160] = {};
                Settings::Update([&](Settings::Values& v)
                {
                    v.enabled = def.enabled;
                    v.debugLog = def.debugLog;
                    v.hideKeysWithModifier = def.hideKeysWithModifier;
                    v.nativeDualSense = def.nativeDualSense;
                    v.leaveCapacityAlone = def.leaveCapacityAlone;
                    v.stackMultiplier = def.stackMultiplier;
                    v.privateStorageExpansions = def.privateStorageExpansions;
                    v.autoStore = def.autoStore;
                    v.autoStoreOnlyGained = def.autoStoreOnlyGained;
                    v.autoStoreWeaponsPot = def.autoStoreWeaponsPot;
                    for (int i = 0; i < Settings::kStorages; ++i)
                    {
                        v.slots[i] = def.slots[i];
                        v.autoStoreTo[i] = def.autoStoreTo[i];
                        v.key[i] = def.key[i];
                        v.pad[i] = def.pad[i];
                    }
                    v.dumpKey = def.dumpKey;
                    v.hideKeysToggleKey = def.hideKeysToggleKey;
                    v.weaponsPotKey = def.weaponsPotKey;
                    v.weaponsPotPad = def.weaponsPotPad;
                    std::memcpy(v.autoStoreNeverMove, def.autoStoreNeverMove, sizeof v.autoStoreNeverMove);
                    v.autoStoreNeverMoveCount = def.autoStoreNeverMoveCount;
                }, why, sizeof why);
                RefreshAll();
            }
            catch (...) {}
        }

        int OnDiscard(const char* const*, uint32_t, void*)
        {
            try
            {
                // Write-through keeps memory and the ini in step, so the last save IS the
                // ini: discarding pending edits re-reads it (and picks up any external edit).
                Settings::Reload();
                return 1;
            }
            catch (...) { return 0; }
        }

        // Negotiation uses the SDK's crimson::v1::LoadApi (crimson_mod_menu.hpp);
        // it performs the GetProcAddress lookup, the version validation and the
        // struct_size checks internally. The host stays loaded for the whole
        // session (ASI plugins are never freed here), which keeps the table's
        // function pointers valid.
    }

    void Initialize()
    {
        if (g_session.IsRegistered()) return;

        if (!GetModuleHandleW(L"CrimsonModMenu.asi"))
        {
            LOG_NOTE("[cmm] Crimson Mod Menu not available; running standalone");
            return;
        }

        CrimsonModRegistration reg{};
        reg.abi_version = CRIMSON_MOD_SETTINGS_ABI_VERSION;
        reg.struct_size = sizeof(reg);
        reg.mod_id = kModId;
        reg.fallback_name = PSM_NAME;
        reg.mod_version = PSM_VERSION_FULL;
        reg.mod_author = "Seth";
        reg.get_mod_info = &GetModInfo;
        reg.get_tabs = &GetTabs;
        reg.get_tab_content = &GetTabContent;
        reg.on_setting_changed = &OnSettingChanged;
        reg.reset_defaults = &OnResetDefaults;
        reg.on_save_config = &OnSaveConfig;

        if (!g_session.Register(reg))
        {
            LOG_ERR("[cmm] Crimson Mod Menu registration failed; running standalone");
            return;
        }

        if (CRIMSON_API_HAS(g_session.Api(), set_discard_callback))
            g_session.Api().set_discard_callback(kModId, &OnDiscard, nullptr);

        LOG_NOTE("[cmm] registered with Crimson Mod Menu as \"%s\"", kModId);
    }

    void Shutdown(bool processExiting)
    {
        g_session.Unregister(processExiting);
    }
}
