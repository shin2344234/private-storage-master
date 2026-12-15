#include "game/farhook.h"

#include "core/log.h"
#include "game/mem.h"

#include <Windows.h>
#include <TlHelp32.h>
#include <cstdio>
#include <cstring>

extern "C" {
#include <hde64.h>
}

namespace psm::farhook
{
    // name and patch are kept for DiagCheck: the name is a literal from the
    // caller, the patch the bytes this module wrote over the entry.
    struct Entry { uintptr_t target; unsigned stolen; unsigned char orig[32]; unsigned char patch[32]; const char* name; int state; };
    static Entry g_entries[96];
    static int   g_n = 0;
    static unsigned char* g_page = nullptr;
    static unsigned g_used = 0;

    static unsigned char* Alloc(unsigned n)
    {
        if (!g_page || g_used + n > 4096)
        {
            g_page = static_cast<unsigned char*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
            g_used = 0;
            if (!g_page) return nullptr;
        }
        unsigned char* p = g_page + g_used;
        g_used += (n + 15) & ~15u;
        return p;
    }

    // Bytes to steal: whole instructions totalling at least 12, none of them
    // rip-relative (a jump, call or memory operand that would point elsewhere
    // once moved), none ending the function early.
    static unsigned Measure(uintptr_t target, char* why, unsigned whyLen)
    {
        // Data can decode as instructions. Refusing a target that is not in
        // executable memory is the check that would have stopped session
        // five patching a jump over an RTTI locator in .arch.
        if (!psm::mem::Executable(target, 16))
        {
            snprintf(why, whyLen, "target is not in executable memory");
            return 0;
        }
        unsigned len = 0;
        while (len < 12)
        {
            hde64s hs;
            const unsigned l = hde64_disasm(reinterpret_cast<const void*>(target + len), &hs);
            if (hs.flags & F_ERROR) { snprintf(why, whyLen, "undecodable instruction at +%u", len); return 0; }
            // A `call rel32` (E8) is relocated into the trampoline as an
            // absolute call, so a prologue like `sub rsp,28h; call X` can be
            // hooked. Every other relative form is still refused.
            if ((hs.flags & F_RELATIVE) && !(hs.opcode == 0xE8 && l == 5))
            { snprintf(why, whyLen, "relative branch at +%u", len); return 0; }
            if ((hs.flags & F_MODRM) && hs.modrm_mod == 0 && hs.modrm_rm == 5) { snprintf(why, whyLen, "rip-relative operand at +%u", len); return 0; }
            if (hs.opcode == 0xC3 || hs.opcode == 0xC2 || hs.opcode == 0xCC) { snprintf(why, whyLen, "function ends before 12 bytes"); return 0; }
            len += l;
            if (len > 31) { snprintf(why, whyLen, "prologue too long"); return 0; }
        }
        return len;
    }

    // Suspends every other thread; refuses (returns false) while one of them
    // sits inside the bytes about to change, so the caller can retry.
    static int SuspendOthers(HANDLE* handles, int max, uintptr_t lo, uintptr_t hi, bool* inside)
    {
        *inside = false;
        int n = 0;
        const DWORD me = GetCurrentThreadId(), pid = GetCurrentProcessId();
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) return 0;
        THREADENTRY32 te; te.dwSize = sizeof te;
        if (Thread32First(snap, &te))
        {
            do
            {
                if (te.th32OwnerProcessID != pid || te.th32ThreadID == me || n >= max) continue;
                HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
                if (!h) continue;
                if (SuspendThread(h) == static_cast<DWORD>(-1)) { CloseHandle(h); continue; }
                CONTEXT ctx; ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(h, &ctx) && ctx.Rip >= lo && ctx.Rip < hi) *inside = true;
                handles[n++] = h;
            } while (Thread32Next(snap, &te));
        }
        CloseHandle(snap);
        return n;
    }
    static void ResumeAll(HANDLE* handles, int n)
    {
        for (int i = 0; i < n; ++i) { ResumeThread(handles[i]); CloseHandle(handles[i]); }
    }

    // Fails rather than patch under a thread that keeps sitting inside the
    // bytes: a thread resumed halfway through a rewritten instruction crashes
    // the game, while a missing hook only costs a fallback or one feature.
    static bool WriteCode(uintptr_t dst, const void* src, unsigned n, char* why, unsigned whyLen)
    {
        DWORD old;
        if (!VirtualProtect(reinterpret_cast<void*>(dst), n, PAGE_EXECUTE_READWRITE, &old)) { snprintf(why, whyLen, "VirtualProtect failed"); return false; }
        HANDLE handles[512]; bool inside = false; int cnt = 0;
        for (int attempt = 0; attempt < 40; ++attempt)
        {
            cnt = SuspendOthers(handles, 512, dst, dst + n, &inside);
            if (!inside) break;
            ResumeAll(handles, cnt);
            cnt = 0;
            Sleep(1);
        }
        if (inside)
        {
            VirtualProtect(reinterpret_cast<void*>(dst), n, old, &old);
            snprintf(why, whyLen, "a thread stayed inside the prologue");
            return false;
        }
        memcpy(reinterpret_cast<void*>(dst), src, n);
        FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(dst), n);
        ResumeAll(handles, cnt);
        VirtualProtect(reinterpret_cast<void*>(dst), n, old, &old);
        return true;
    }

    // Where a jump at `at` goes, or 0 when the bytes there are not one of the
    // shapes hooking libraries write over an entry: jmp rel32, jmp rel8,
    // jmp [rip+disp] (MinHook's relay and most others), and mov rax or r11 to
    // an address then jmp to it (this module's own shape, and a common one).
    // `len`, when given, receives the jump's length in bytes.
    static uintptr_t JumpDest(uintptr_t at, unsigned* len = nullptr)
    {
        unsigned char b[13] = {};
        if (len) *len = 0;
        if (!psm::mem::ReadBytes(at, b, sizeof b)) return 0;
        if (b[0] == 0xE9) { if (len) *len = 5; return at + 5 + *reinterpret_cast<int32_t*>(b + 1); }
        if (b[0] == 0xEB) { if (len) *len = 2; return at + 2 + static_cast<int8_t>(b[1]); }
        if (b[0] == 0xFF && b[1] == 0x25)
        {
            uint64_t dest = 0;
            if (!psm::mem::Read64(at + 6 + *reinterpret_cast<int32_t*>(b + 2), &dest)) return 0;
            if (len) *len = 6;
            return static_cast<uintptr_t>(dest);
        }
        uintptr_t dest = 0;
        if (b[0] == 0x48 && b[1] == 0xB8 && b[10] == 0xFF && b[11] == 0xE0) { memcpy(&dest, b + 2, 8); if (len) *len = 12; return dest; }
        if (b[0] == 0x49 && b[1] == 0xBB && b[10] == 0x41 && b[11] == 0xFF && b[12] == 0xE3) { memcpy(&dest, b + 2, 8); if (len) *len = 13; return dest; }
        return 0;
    }

    static bool InReach(uintptr_t from, uintptr_t to)
    {
        const long long d = static_cast<long long>(to) - static_cast<long long>(from);
        return d > -0x7FF00000LL && d < 0x7FF00000LL;
    }

    // A page that a `jmp rel32` written at `site` can reach, for the relays a
    // jump of five or six bytes needs. Searches down from `site` first, then up,
    // the way MinHook does, but over the whole 2 GB a rel32 covers rather than
    // MinHook's 1 GB, since the game's own DLLs fill the space nearest it.
    static unsigned char* g_nearPage = nullptr;
    static unsigned g_nearUsed = 0;
    static unsigned char* AllocNear(uintptr_t site, unsigned n)
    {
        const uintptr_t from = site + 5;
        if (g_nearPage && g_nearUsed + n <= 4096 && InReach(from, reinterpret_cast<uintptr_t>(g_nearPage)) &&
            InReach(from, reinterpret_cast<uintptr_t>(g_nearPage) + 4096))
        {
            unsigned char* p = g_nearPage + g_nearUsed;
            g_nearUsed += (n + 15) & ~15u;
            return p;
        }
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        const uintptr_t gran = si.dwAllocationGranularity;
        const uintptr_t minApp = reinterpret_cast<uintptr_t>(si.lpMinimumApplicationAddress);
        const uintptr_t maxApp = reinterpret_cast<uintptr_t>(si.lpMaximumApplicationAddress);
        const uintptr_t lo = from > 0x7FE00000ULL + minApp ? from - 0x7FE00000ULL : minApp;
        const uintptr_t hi = from + 0x7FE00000ULL < maxApp ? from + 0x7FE00000ULL : maxApp;
        auto tryAt = [&](uintptr_t a) -> unsigned char* {
            void* p = VirtualAlloc(reinterpret_cast<void*>(a), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (!p) return nullptr;
            if (!InReach(from, reinterpret_cast<uintptr_t>(p)) || !InReach(from, reinterpret_cast<uintptr_t>(p) + 4096))
            { VirtualFree(p, 0, MEM_RELEASE); return nullptr; }
            return static_cast<unsigned char*>(p);
        };
        unsigned char* page = nullptr;
        MEMORY_BASIC_INFORMATION mbi;
        for (uintptr_t a = (from - from % gran) - gran; !page && a >= lo && a > gran;)
        {
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi)) break;
            if (mbi.State == MEM_FREE && (page = tryAt(a)) != nullptr) break;
            const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase ? mbi.AllocationBase : mbi.BaseAddress);
            if (base < 2 * gran) break;
            a = (base - base % gran) - gran;
        }
        for (uintptr_t a = (from - from % gran) + gran; !page && a <= hi;)
        {
            if (!VirtualQuery(reinterpret_cast<void*>(a), &mbi, sizeof mbi)) break;
            if (mbi.State == MEM_FREE && (page = tryAt(a)) != nullptr) break;
            a = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            a += gran - 1;
            a -= a % gran;
        }
        if (!page) return nullptr;
        g_nearPage = page;
        g_nearUsed = (n + 15) & ~15u;
        return page;
    }

    // Another mod that hooked the same function first has put its jump over the
    // entry, and stealing those bytes would either be refused or cut through
    // its patch. Hook where the jump lands instead: callers reach this detour
    // first, its original runs the other mod's detour, and that one still
    // returns into the game's function through its own trampoline. Logs the
    // module each hop lands in, so a report names the other mod.
    static uintptr_t FollowHooks(const char* name, uintptr_t target)
    {
        for (int hop = 0; hop < 4; ++hop)
        {
            const uintptr_t dest = JumpDest(target);
            if (!dest || !psm::mem::Executable(dest, 16)) return target;
            HMODULE m = nullptr;
            wchar_t path[MAX_PATH] = L"";
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCWSTR>(dest), &m) && m)
                GetModuleFileNameW(m, path, MAX_PATH);
            const wchar_t* where = path[0] ? path : L"no module (a relay or trampoline page)";
            if (hop == 0)
                ::psm::Log::Write("note ", "[hook] %s: the entry at %p already jumps to %p in %ls, so another mod hooks it; hooking there so both run",
                                  name ? name : "?", reinterpret_cast<void*>(target), reinterpret_cast<void*>(dest), where);
            else
                ::psm::Log::Write("note ", "[hook] %s: that jumps on to %p in %ls", name ? name : "?", reinterpret_cast<void*>(dest), where);
            target = dest;
        }
        return target;
    }

    // The other mod's detour could not be hooked, usually because it opens with
    // a rip-relative read (MSVC loads its original pointer or the stack cookie
    // that way). Take over the other mod's jump at the game's entry instead:
    // write a jump to this detour over exactly the bytes its jump fills, and
    // make the original a jump to where its jump went. Callers reach this detour
    // first, and its original runs the other mod's hook as before. The bytes
    // after its jump are left alone, because its trampoline returns into them.
    static bool TakeOver(const char* name, uintptr_t entry, void* detour, void** original, char* why, unsigned whyLen)
    {
        unsigned jlen = 0;
        const uintptr_t dest = JumpDest(entry, &jlen);
        if (!dest || jlen < 5)
        {
            char first[128];
            snprintf(first, sizeof first, "%s", why);
            snprintf(why, whyLen, "%s, and the jump at the entry is too short to take over", first);
            return false;
        }

        unsigned char* tramp = Alloc(14);
        if (!tramp) { snprintf(why, whyLen, "trampoline page allocation failed"); return false; }
        tramp[0] = 0xFF; tramp[1] = 0x25; tramp[2] = tramp[3] = tramp[4] = tramp[5] = 0;
        memcpy(tramp + 6, &dest, 8);

        unsigned char patch[32];
        memset(patch, 0xCC, sizeof patch);
        if (jlen >= 12)
        {
            patch[0] = 0x48; patch[1] = 0xB8;
            memcpy(patch + 2, &detour, 8);
            patch[10] = 0xFF; patch[11] = 0xE0;
        }
        else
        {
            unsigned char* relay = AllocNear(entry, 14);
            if (!relay) { snprintf(why, whyLen, "no free page within a 2 GB jump of the entry for a relay"); return false; }
            relay[0] = 0xFF; relay[1] = 0x25; relay[2] = relay[3] = relay[4] = relay[5] = 0;
            memcpy(relay + 6, &detour, 8);
            const int32_t rel = static_cast<int32_t>(reinterpret_cast<uintptr_t>(relay) - (entry + 5));
            patch[0] = 0xE9;
            memcpy(patch + 1, &rel, 4);
        }

        Entry& e = g_entries[g_n];
        e.target = entry; e.stolen = jlen;
        memcpy(e.orig, reinterpret_cast<const void*>(entry), jlen);
        memcpy(e.patch, patch, sizeof patch);
        e.name = name ? name : "?";
        e.state = 0;

        *original = tramp;
        if (!WriteCode(entry, patch, jlen, why, whyLen)) { *original = nullptr; return false; }
        ++g_n;
        why[0] = 0;
        ::psm::Log::Write("note ", "[hook] %s: took over the other mod's %u-byte jump at %p; this hook runs first and then goes on to %p",
                          name ? name : "?", jlen, reinterpret_cast<void*>(entry), reinterpret_cast<void*>(dest));
        return true;
    }

    bool Install(const char* name, uintptr_t target, void* detour, void** original, char* why, unsigned whyLen)
    {
        why[0] = 0;
        if (!target) { snprintf(why, whyLen, "no target"); return false; }
        const uintptr_t entry = target;
        target = FollowHooks(name, target);
        if (g_n >= static_cast<int>(sizeof g_entries / sizeof g_entries[0]))
        { snprintf(why, whyLen, "hook table full"); return false; }
        const unsigned stolen = Measure(target, why, whyLen);
        if (!stolen)
        {
            if (target == entry) return false;
            ::psm::Log::Write("note ", "[hook] %s: the other mod's code at %p cannot be hooked (%s), so the jump at the entry is taken over instead",
                              name ? name : "?", reinterpret_cast<void*>(target), why);
            return TakeOver(name, entry, detour, original, why, whyLen);
        }

        // Trampoline: the stolen bytes, then `jmp [rip+0]` to the rest of the
        // function. That form keeps every register, which matters for entries
        // like `mov rax, rsp` whose value the function still needs. A stolen
        // `call rel32` becomes `mov rax, abs; call rax` (12 bytes for 5), which
        // is fine because rax is volatile at a call boundary and the callee
        // returns into the trampoline, which then carries on.
        unsigned char* tramp = Alloc(stolen + 14 + 3 * 7);
        if (!tramp) { snprintf(why, whyLen, "trampoline page allocation failed"); return false; }
        unsigned char* p = tramp;
        for (unsigned off = 0; off < stolen;)
        {
            hde64s hs;
            const unsigned l = hde64_disasm(reinterpret_cast<const void*>(target + off), &hs);
            if (hs.opcode == 0xE8 && l == 5)
            {
                const uintptr_t callee = target + off + 5 + static_cast<int32_t>(hs.imm.imm32);
                p[0] = 0x48; p[1] = 0xB8; memcpy(p + 2, &callee, 8); p[10] = 0xFF; p[11] = 0xD0;
                p += 12;
            }
            else
            {
                memcpy(p, reinterpret_cast<const void*>(target + off), l);
                p += l;
            }
            off += l;
        }
        p[0] = 0xFF; p[1] = 0x25; p[2] = p[3] = p[4] = p[5] = 0;
        const uintptr_t back = target + stolen;
        memcpy(p + 6, &back, 8);

        // Entry patch: `mov rax, detour; jmp rax`, padded with int3. rax is
        // volatile and carries nothing at a call boundary.
        unsigned char patch[32];
        memset(patch, 0xCC, sizeof patch);
        patch[0] = 0x48; patch[1] = 0xB8;
        memcpy(patch + 2, &detour, 8);
        patch[10] = 0xFF; patch[11] = 0xE0;

        Entry& e = g_entries[g_n];
        e.target = target; e.stolen = stolen;
        memcpy(e.orig, reinterpret_cast<const void*>(target), stolen);
        memcpy(e.patch, patch, sizeof patch);
        e.name = name ? name : "?";
        e.state = 0;   // intact, as far as DiagCheck knows

        // Publish the trampoline before the entry patch, never after.
        //
        // The patch is what sends callers to the detour, and every detour calls
        // its original straight away: hkMove opens with oMove(...) and nothing
        // checks it first. Writing the patch first leaves a window, a few
        // instructions wide, in which a game thread already inside the process
        // can enter the detour and call through a null pointer. The movement
        // tick runs thousands of times a second and these hooks go in during
        // world load, so the window is small but it is aimed at a firehose.
        //
        // Publishing early is safe in a way publishing late is not: the
        // trampoline is complete here, and until the patch lands nothing can
        // reach the detour that would use it.
        *original = tramp;
        if (!WriteCode(target, patch, stolen, why, whyLen)) { *original = nullptr; return false; }
        ++g_n;
        return true;
    }

    int DiagCheck(bool logAll)
    {
#ifdef PSM_DIAG
        int broken = 0;
        for (int i = 0; i < g_n; ++i)
        {
            Entry& e = g_entries[i];
            unsigned char now[32] = {};
            const bool read = psm::mem::ReadBytes(e.target, now, e.stolen);
            // 0 intact, 1 our patch replaced by something, 2 original bytes back,
            // 3 unreadable. Only the first 12 bytes are ours to compare: the rest
            // of the stolen span is int3 padding nobody else would care about.
            // With 13 stolen bytes the last one is padding too.
            // A taken-over jump is only five or six bytes, so compare no more than were written.
            const unsigned ours = e.stolen < 12 ? e.stolen : 12;
            int state = !read ? 3 : memcmp(now, e.patch, ours) == 0 ? 0 : memcmp(now, e.orig, e.stolen) == 0 ? 2 : 1;
            if (state) ++broken;
            if (state == e.state && !logAll) continue;
            e.state = state;
            char hex[3 * 16 + 1] = {};
            for (unsigned k = 0; k < 16 && k < e.stolen; ++k) snprintf(hex + 3 * k, 4, "%02X ", now[k]);
            // What a replaced entry jumps to: E9 rel32, or FF 25 [rip] abs64, or
            // our own mov rax / jmp rax shape with someone else's address.
            uintptr_t dest = 0;
            if (state == 1)
            {
                if (now[0] == 0xE9) dest = e.target + 5 + *reinterpret_cast<int32_t*>(now + 1);
                else if (now[0] == 0xFF && now[1] == 0x25) psm::mem::Read64(e.target + 6 + *reinterpret_cast<int32_t*>(now + 2), &dest);
                else if (now[0] == 0x48 && now[1] == 0xB8) memcpy(&dest, now + 2, 8);
            }
            char mod[160] = "";
            if (dest)
            {
                HMODULE m = nullptr;
                wchar_t p[MAX_PATH] = L"";
                if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       reinterpret_cast<LPCWSTR>(dest), &m) && m)
                    GetModuleFileNameW(m, p, MAX_PATH);
                snprintf(mod, sizeof mod, ", now jumps to %p in %ls", reinterpret_cast<void*>(dest), p[0] ? p : L"no module (a trampoline)");
            }
            static const char* const kState[] = {"intact", "OVERWRITTEN by something else", "REMOVED (the original bytes are back)",
                                                 "unreadable"};
            ::psm::Log::Write(state ? "error" : "note ", "[diag] hook %s at %p: %s; entry bytes %s%s", e.name,
                              reinterpret_cast<void*>(e.target), kState[state], hex, mod);
        }
        return broken;
#else
        (void)logAll;
        return 0;
#endif
    }

    void RemoveFrom(int first)
    {
        if (first < 0) first = 0;
        char why[64];
        for (int i = g_n - 1; i >= first; --i) WriteCode(g_entries[i].target, g_entries[i].orig, g_entries[i].stolen, why, sizeof why);
        if (first < g_n) g_n = first;
        // The trampoline page stays: a game thread may still be running through it.
    }

    void RemoveAll() { RemoveFrom(0); }

    int Count() { return g_n; }
}
