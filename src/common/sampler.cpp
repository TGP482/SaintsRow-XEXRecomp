// diag: every 3 s where the busy threads' time goes, self and on the stack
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
#include "xdk/hle.h"

#pragma comment(lib, "dbghelp.lib")

namespace {

constexpr uint32_t kGameFps = 0x827AA6D0;  // the game's fps averaged over 16 frames

struct Range {
    uint64_t lo = 0;
    uint64_t hi = 0;
    bool Has(uint64_t a) const { return a >= lo && a < hi; }
};

Range g_exe;
Range g_code;
Range g_ntdll;
Range g_win32u;

Range ModuleOf(HMODULE m) {
    if (!m) return {};
    auto* b = reinterpret_cast<uint8_t*>(m);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(b + reinterpret_cast<IMAGE_DOS_HEADER*>(b)->e_lfanew);
    return {uint64_t(b), uint64_t(b) + nt->OptionalHeader.SizeOfImage};
}

struct Sampled {
    HANDLE handle;
    std::string name;
    uint64_t cpu_start;
    double busy = 0;  // percent of one core over the window
    uint32_t total = 0;
    std::unordered_map<uint64_t, uint32_t> self;
    std::vector<std::vector<uint64_t>> stacks;          // return addresses into the exe and the code DLL
    std::map<std::array<uint64_t, 4>, uint32_t> waits;  // the first of them above a wait
};

uint64_t g_stack[2048];

// while suspended: the stack's top through ReadProcessMemory, which never faults
size_t CopyStack(uint64_t rsp) {
    for (size_t bytes = sizeof(g_stack); bytes >= 512; bytes /= 2) {
        SIZE_T got = 0;
        if (ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<void*>(rsp), g_stack, bytes, &got)) return got / 8;
    }
    return 0;
}

// a word that follows a call instruction
bool ReturnAddress(uint64_t a) {
    if (!(g_exe.Has(a) || g_code.Has(a))) return false;
    // code starts past the headers page, so the bytes before it are mapped
    if (a < (g_exe.Has(a) ? g_exe.lo : g_code.lo) + 0x1000) return false;
    auto* p = reinterpret_cast<const uint8_t*>(a);
    if (p[-5] == 0xE8) return true;
    for (int len : {2, 3, 6, 7})
        if (p[-len] == 0xFF && (p[-len + 1] & 0x38) == 0x10) return true;
    return false;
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

// every thread of this process but this one
std::vector<Sampled> Threads() {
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
    return all;
}

struct Names {
    std::vector<std::pair<uint64_t, uint32_t>> bodies;  // host start, guest address
    std::unordered_map<uint64_t, std::string> cache;

    Names() {
        for (uint64_t va = 0x82000000; va < 0x90000000; va += 4)
            if (PPCFunc* f = dispatch::Find(uint32_t(va))) bodies.push_back({uint64_t(f), uint32_t(va)});
        std::sort(bodies.begin(), bodies.end());
        SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
        SymInitialize(GetCurrentProcess(), nullptr, TRUE);
    }

    const std::string& Of(uint64_t rip) {
        auto c = cache.find(rip);
        if (c == cache.end()) c = cache.emplace(rip, Lookup(rip)).first;
        return c->second;
    }

    std::string Lookup(uint64_t rip) {
        if (g_code.Has(rip)) {
            auto it = std::upper_bound(bodies.begin(), bodies.end(), std::make_pair(rip, UINT32_MAX));
            if (it != bodies.begin()) {
                char b[16];
                std::snprintf(b, sizeof(b), "sub_%08X", (--it)->second);
                return b;
            }
        }
        HMODULE m = nullptr;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(rip), &m);
        char mod[MAX_PATH] = "?";
        if (m) GetModuleFileNameA(m, mod, MAX_PATH);
        std::string file = mod;
        file = file.substr(file.find_last_of('\\') + 1);
        alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
        auto* sym = reinterpret_cast<SYMBOL_INFO*>(buf);
        sym->SizeOfStruct = sizeof(SYMBOL_INFO);
        sym->MaxNameLen = 255;
        DWORD64 off = 0;
        if (SymFromAddr(GetCurrentProcess(), rip, &off, sym)) return file + "!" + sym->Name;
        return file;
    }
};

void Top(const std::unordered_map<std::string, uint32_t>& by, uint32_t total, size_t n, const char* tag) {
    std::vector<std::pair<uint32_t, std::string>> top;
    for (auto& [name, hits] : by) top.push_back({hits, name});
    std::sort(top.rbegin(), top.rend());
    for (size_t i = 0; i < top.size() && i < n; i++)
        LOGR("sampler:   %s%5.1f%% %s", tag, 100.0 * top[i].first / total, top[i].second.c_str());
}

void Report(Names& names, Sampled& s) {
    std::unordered_map<std::string, uint32_t> self;
    uint32_t waits = 0;
    for (auto& [rip, n] : s.self) {
        const std::string& name = names.Of(rip);
        self[name] += n;
        if (g_ntdll.Has(rip) || g_win32u.Has(rip)) waits += n;
    }
    LOGR("sampler: %s, busy %.0f%%, %u samples, in ntdll/win32u %.1f%%", s.name.c_str(), s.busy, s.total,
         100.0 * waits / s.total);
    Top(self, s.total, 25, "");
    // each function once per sample whose stack holds it
    std::unordered_map<std::string, uint32_t> incl;
    for (auto& frames : s.stacks) {
        std::vector<const std::string*> seen;
        for (uint64_t a : frames) {
            const std::string* n = &names.Of(a - 1);
            if (std::find(seen.begin(), seen.end(), n) == seen.end()) seen.push_back(n);
        }
        for (const std::string* n : seen) incl[*n]++;
    }
    Top(incl, s.total, 80, "stack ");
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

void Sample(Sampled& s) {
    if (SuspendThread(s.handle) == DWORD(-1)) return;
    CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL;
    bool got = GetThreadContext(s.handle, &c);
    size_t words = got ? CopyStack(c.Rsp) : 0;
    // resumed before recording: the thread may hold the heap lock
    ResumeThread(s.handle);
    if (!got) return;
    std::vector<uint64_t> frames;
    for (size_t i = 0; i < words && frames.size() < 64; i++)
        if (ReturnAddress(g_stack[i])) frames.push_back(g_stack[i]);
    if (g_ntdll.Has(c.Rip) || g_win32u.Has(c.Rip)) {
        std::array<uint64_t, 4> key{};
        for (size_t i = 0; i < frames.size() && i < key.size(); i++) key[i] = frames[i];
        s.waits[key]++;
    }
    s.self[c.Rip]++;
    s.stacks.push_back(std::move(frames));
    s.total++;
}

void Run() {
    // the game code DLL loads after the first start compile
    while (!dispatch::Table()) std::this_thread::sleep_for(std::chrono::seconds(1));
    HMODULE code = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(dispatch::Body(0)), &code);
    g_exe = ModuleOf(GetModuleHandleW(nullptr));
    g_code = ModuleOf(code);
    g_ntdll = ModuleOf(GetModuleHandleW(L"ntdll.dll"));
    g_win32u = ModuleOf(GetModuleHandleW(L"win32u.dll"));
    Names names;
    LOGR("sampler: started, %zu guest functions", names.bodies.size());
    for (int window = 1;; window++) {
        std::vector<Sampled> threads = Threads();
        auto begin = std::chrono::steady_clock::now();
        double fps = 0;
        uint32_t reads = 0;
        while (std::chrono::steady_clock::now() - begin < std::chrono::seconds(3)) {
            for (Sampled& s : threads) Sample(s);
            fps += GF(kGameFps);
            reads++;
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count();
        LOGR("sampler: window %d, fps %.1f, threads over a quarter of a core", window, fps / reads);
        for (Sampled& s : threads) {
            s.busy = (CpuTime(s.handle) - s.cpu_start) / 1e5 / secs;
            if (s.busy > 25 && s.total) Report(names, s);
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
