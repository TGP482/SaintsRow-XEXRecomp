// diag: from 10 s after the game starts, every 5 s where the busy threads' time goes, self and inclusive
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/log.h"
#include "cpu/dispatch.h"

#pragma comment(lib, "dbghelp.lib")

namespace {

struct Sampled {
    HANDLE handle;
    std::string name;
    uint64_t cpu_start;
    double busy = 0;  // percent of one core over the second before sampling
    std::unordered_map<uint64_t, uint32_t> hits;
    uint32_t total = 0;
    std::map<std::array<uint64_t, 4>, uint32_t> waits;  // the exe's return addresses above a wait
    std::vector<std::vector<uint64_t>> stacks;          // each sample's frames, innermost first
};

// the frames of a suspended thread, by its unwind data; a frame without any is a leaf. No allocation
uint64_t g_frames[48];
size_t Walk(CONTEXT c) {
    size_t n = 0;
    while (n < std::size(g_frames) && c.Rip) {
        g_frames[n++] = c.Rip;
        DWORD64 image = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &image, nullptr);
        if (!fn) {
            c.Rip = *reinterpret_cast<uint64_t*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        void* handler = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, fn, &c, &handler, &frame, nullptr);
    }
    return n;
}

// the exe's code, where the waits' callers are
uint64_t g_text_lo = 0;
uint64_t g_text_hi = 0;
uint64_t g_ntdll_lo = 0;
uint64_t g_ntdll_hi = 0;
uint64_t g_win32u_lo = 0;
uint64_t g_win32u_hi = 0;

void ModuleRange(const wchar_t* name, uint64_t& lo, uint64_t& hi) {
    auto* m = reinterpret_cast<uint8_t*>(GetModuleHandleW(name));
    if (!m) return;
    auto* nh = reinterpret_cast<IMAGE_NT_HEADERS*>(m + reinterpret_cast<IMAGE_DOS_HEADER*>(m)->e_lfanew);
    lo = uint64_t(m);
    hi = lo + nh->OptionalHeader.SizeOfImage;
}
uint64_t g_stack[2048];

void FindText() {
    auto* base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + reinterpret_cast<IMAGE_DOS_HEADER*>(base)->e_lfanew);
    IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
        if (!std::strncmp(reinterpret_cast<char*>(sec->Name), ".text", 5)) {
            g_text_lo = uint64_t(base) + sec->VirtualAddress;
            g_text_hi = g_text_lo + sec->Misc.VirtualSize;
        }
    ModuleRange(L"ntdll.dll", g_ntdll_lo, g_ntdll_hi);
    ModuleRange(L"win32u.dll", g_win32u_lo, g_win32u_hi);
}

// while suspended: a copy of the stack's top, no allocation
size_t CopyStack(uint64_t rsp) {
    for (size_t bytes = sizeof(g_stack); bytes >= 1024; bytes /= 2) {
        SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(rsp), g_stack, bytes, &got)) return got / 8;
    }
    return 0;
}

std::array<uint64_t, 4> Callers(size_t words) {
    std::array<uint64_t, 4> out{};
    size_t n = 0;
    for (size_t i = 0; i < words && n < out.size(); i++)
        if (g_stack[i] >= g_text_lo && g_stack[i] < g_text_hi) out[n++] = g_stack[i];
    return out;
}

uint64_t CpuTime(HANDLE h) {
    FILETIME c, e, k, u;
    if (!GetThreadTimes(h, &c, &e, &k, &u)) return 0;
    return (uint64_t(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (uint64_t(u.dwHighDateTime) << 32 | u.dwLowDateTime);
}

std::string NameOf(HANDLE h, DWORD tid) {
    PWSTR w = nullptr;
    std::string s;
    if (SUCCEEDED(GetThreadDescription(h, &w)) && w) {
        for (PWSTR p = w; *p; p++) s += char(*p);
        LocalFree(w);
    }
    return s.empty() ? "tid " + std::to_string(tid) : s;
}

// threads of this process busier than a quarter of a core over one second
std::vector<Sampled> BusyThreads() {
    std::vector<Sampled> all;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te{sizeof(te)};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE,
                              te.th32ThreadID);
        if (h) all.push_back({h, NameOf(h, te.th32ThreadID), CpuTime(h)});
    }
    CloseHandle(snap);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    std::vector<Sampled> busy;
    for (Sampled& s : all) {
        s.busy = (CpuTime(s.handle) - s.cpu_start) / 1e5;
        if (s.busy > 25) busy.push_back(s);
        else CloseHandle(s.handle);
    }
    return busy;
}

struct Names {
    std::vector<std::pair<uint64_t, uint32_t>> bodies;  // host start, guest address
    HMODULE code = nullptr;
    std::map<uint64_t, std::string> cache;

    Names() {
        for (uint64_t va = 0x82000000; va < 0x90000000; va += 4)
            if (PPCFunc* f = dispatch::Find(uint32_t(va))) bodies.push_back({uint64_t(f), uint32_t(va)});
        std::sort(bodies.begin(), bodies.end());
        // overrides live in the exe, so the code DLL is found from a recompiled body
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(dispatch::Body(0)), &code);
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    }

    std::string Of(uint64_t rip) {
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(rip), &m);
        if (m && m == code) {
            auto it = std::upper_bound(bodies.begin(), bodies.end(), std::make_pair(rip, UINT32_MAX));
            if (it != bodies.begin()) return "sub_" + Hex((--it)->second);
        }
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 off = 0;
        char mod[MAX_PATH] = "?";
        if (m) GetModuleFileNameA(m, mod, MAX_PATH);
        std::string file = mod;
        file = file.substr(file.find_last_of('\\') + 1);
        if (SymFromAddr(GetCurrentProcess(), rip, &off, sym)) return file + "!" + sym->Name;
        return file;
    }

    static std::string Hex(uint32_t v) {
        char b[16];
        std::snprintf(b, sizeof(b), "%08X", v);
        return b;
    }
};

void Report(Names& names, Sampled& s) {
    std::unordered_map<std::string, uint32_t> by;
    for (auto& [rip, n] : s.hits) {
        auto c = names.cache.find(rip);
        if (c == names.cache.end()) c = names.cache.emplace(rip, names.Of(rip)).first;
        by[c->second] += n;
    }
    std::vector<std::pair<uint32_t, std::string>> top;
    uint32_t guest = 0;
    uint32_t waits = 0;
    for (auto& [name, n] : by) {
        top.push_back({n, name});
        if (name.rfind("sub_", 0) == 0) guest += n;
        if (name.rfind("ntdll.dll!Zw", 0) == 0 || name.find("SleepConditionVariable") != std::string::npos) waits += n;
    }
    std::sort(top.rbegin(), top.rend());
    LOGR("sampler: %s, busy %.0f%%, %u samples, guest code %.1f%%, ntdll waits %.1f%%", s.name.c_str(), s.busy,
         s.total, 100.0 * guest / s.total, 100.0 * waits / s.total);
    for (size_t i = 0; i < top.size() && i < 25; i++)
        LOGR("sampler:   %5.1f%% %s", 100.0 * top[i].first / s.total, top[i].second.c_str());
    // inclusive: each function counted once per sample it is on the stack of
    std::unordered_map<std::string, uint32_t> incl;
    for (auto& frames : s.stacks) {
        std::vector<std::string> seen;
        for (uint64_t rip : frames) {
            auto c = names.cache.find(rip);
            if (c == names.cache.end()) c = names.cache.emplace(rip, names.Of(rip)).first;
            if (std::find(seen.begin(), seen.end(), c->second) == seen.end()) seen.push_back(c->second);
        }
        for (auto& n : seen) incl[n]++;
    }
    std::vector<std::pair<uint32_t, std::string>> itop;
    for (auto& [name, n] : incl) itop.push_back({n, name});
    std::sort(itop.rbegin(), itop.rend());
    for (size_t i = 0; i < itop.size() && i < 60; i++)
        LOGR("sampler:   incl %5.1f%% %s", 100.0 * itop[i].first / s.total, itop[i].second.c_str());
    std::vector<std::pair<uint32_t, std::array<uint64_t, 4>>> stacks;
    for (auto& [k, n] : s.waits) stacks.push_back({n, k});
    std::sort(stacks.rbegin(), stacks.rend());
    for (size_t i = 0; i < stacks.size() && i < 10; i++) {
        std::string text;
        for (uint64_t a : stacks[i].second)
            if (a) text += " < " + names.Of(a - 1);
        LOGR("sampler:   wait %5.1f%%%s", 100.0 * stacks[i].first / s.total, text.c_str());
    }
}

void Run() {
    // the game code DLL loads after the first start compile
    while (!dispatch::Table()) std::this_thread::sleep_for(std::chrono::seconds(1));
    std::this_thread::sleep_for(std::chrono::seconds(10));
    Names names;
    FindText();
    LOGR("sampler: started, %zu guest functions", names.bodies.size());
    for (int window = 1;; window++) {
        std::this_thread::sleep_for(std::chrono::seconds(3));
        LOGR("sampler: window %d", window);
        std::vector<Sampled> threads = BusyThreads();
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < end) {
            for (Sampled& s : threads) {
                if (SuspendThread(s.handle) == DWORD(-1)) continue;
                CONTEXT c{};
                c.ContextFlags = CONTEXT_FULL;
                bool got = GetThreadContext(s.handle, &c);
                size_t depth = got ? Walk(c) : 0;
                bool waiting = got && ((c.Rip >= g_ntdll_lo && c.Rip < g_ntdll_hi) || (c.Rip >= g_win32u_lo && c.Rip < g_win32u_hi));
                size_t words = waiting ? CopyStack(c.Rsp) : 0;
                // resumed before recording: the thread may hold the heap lock
                ResumeThread(s.handle);
                if (!got) continue;
                s.stacks.emplace_back(g_frames, g_frames + depth);
                if (words) s.waits[Callers(words)]++;
                s.hits[c.Rip]++;
                s.total++;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        for (Sampled& s : threads) {
            Report(names, s);
            CloseHandle(s.handle);
        }
        logx::Flush();
    }
}

const bool g_started = [] {
    std::thread(Run).detach();
    return true;
}();

}  // namespace
#endif
