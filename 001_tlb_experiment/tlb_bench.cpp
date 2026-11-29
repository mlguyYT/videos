// tlb_bench.cpp — Same code, same data, only the page size changes. (Windows, macOS on Intel, Linux)
//
// Follows random pointers (and, as a control, streams sequentially) through a large
// array that is backed either by normal 4 KB pages or by 2 MB large pages.
// With 4 KB pages, random access over gigabytes misses the TLB on almost every hop
// and the CPU has to walk the page table; one 2 MB page covers 512x more memory.
//
// Build (pick one):
//   MSVC  (x64 Native Tools Command Prompt):  cl /O2 /EHsc /std:c++17 tlb_bench.cpp
//   MinGW / MSYS2:                            g++ -O2 -march=native -std=c++17 -o tlb_bench.exe tlb_bench.cpp
//   macOS (Intel):                            clang++ -O2 -march=native -std=c++17 -o tlb_bench tlb_bench.cpp
//   Linux (test build):                       g++ -O2 -march=native -std=c++17 -o tlb_bench tlb_bench.cpp
//
// Large pages per OS:
//   Windows  VirtualAlloc(MEM_LARGE_PAGES); needs the "Lock pages in memory" right (see README)
//   macOS    mmap with VM_FLAGS_SUPERPAGE_SIZE_2MB (Intel Macs only; Apple Silicon has no 2 MB superpages)
//   Linux    madvise(MADV_HUGEPAGE), transparent huge pages
//
// Run:
//   tlb_bench.exe                 main comparison: random + sequential, 4 KB vs 2 MB, 5 runs each
//   tlb_bench.exe --sweep         plus array sizes from 1 MB up to --size-mb
//   options: --size-mb 2048  --runs 5  --hops 50000000
//
// Writes results\setup.txt, results\main.csv, results\summary.txt, results\sweep.csv.
// The CSV files have the same format as the Linux version, so plot.py makes the same charts.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
  #ifndef NOMINMAX
  #define NOMINMAX
  #endif
  #include <windows.h>
  #include <intrin.h>
  #include <direct.h>
  #define MKDIR(d) _mkdir(d)
#else
  #include <sys/mman.h>
  #include <sys/stat.h>
  #include <cerrno>
  #include <cpuid.h>
  #define MKDIR(d) mkdir(d, 0755)
  #ifdef __APPLE__
    #include <mach/vm_statistics.h>
    #include <sys/sysctl.h>
    #include <mach/mach.h>
    // declared here instead of <mach/mach_vm.h>, which some SDK setups don't ship
    extern "C" kern_return_t mach_vm_allocate(vm_map_t target, mach_vm_address_t* address, mach_vm_size_t size, int flags);
    #include <sys/resource.h>
  #endif
#endif

static constexpr size_t LINE = 64;                       // one node per cache line
static constexpr size_t HUGE_SZ = 2ull * 1024 * 1024;

struct alignas(64) Node { uint64_t next; uint64_t pad[7]; };
static_assert(sizeof(Node) == LINE, "node must be one cache line");

// ---------------------------------------------------------------- helpers
static uint64_t rng_state = 88172645463325252ull;
static inline uint64_t rng() {                           // xorshift64*
    rng_state ^= rng_state >> 12; rng_state ^= rng_state << 25; rng_state ^= rng_state >> 27;
    return rng_state * 2685821657736338717ull;
}

static std::string cpu_brand() {
#ifdef __APPLE__
    char b[256] = {0}; size_t len = sizeof b;
    if (sysctlbyname("machdep.cpu.brand_string", b, &len, nullptr, 0) == 0) return std::string(b);
#endif
    char brand[49] = {0};
    unsigned int regs[4];
#ifdef _WIN32
    int r[4]; __cpuid(r, 0x80000000);
    if ((unsigned)r[0] >= 0x80000004u)
        for (int i = 0; i < 3; i++) { __cpuid(r, 0x80000002 + i); memcpy(brand + 16 * i, r, 16); }
#else
    if (__get_cpuid(0x80000000, &regs[0], &regs[1], &regs[2], &regs[3]) && regs[0] >= 0x80000004u)
        for (unsigned i = 0; i < 3; i++) { __get_cpuid(0x80000002 + i, &regs[0], &regs[1], &regs[2], &regs[3]); memcpy(brand + 16 * i, regs, 16); }
#endif
    (void)regs;
    std::string s(brand);
    s.erase(0, s.find_first_not_of(' '));
    return s.empty() ? "unknown" : s;
}

// ---------------------------------------------------------------- allocation
#ifdef _WIN32
static std::string last_error() {
    DWORD e = GetLastError(); char buf[512] = {0};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, sizeof buf, nullptr);
    std::string s(buf); while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    return "error " + std::to_string(e) + ": " + s;
}

static bool enable_lock_memory_privilege(std::string& why) {
    HANDLE tok;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) { why = last_error(); return false; }
    TOKEN_PRIVILEGES tp{}; tp.PrivilegeCount = 1; tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!LookupPrivilegeValueA(nullptr, "SeLockMemoryPrivilege", &tp.Privileges[0].Luid)) { why = last_error(); CloseHandle(tok); return false; }
    AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
    DWORD err = GetLastError(); CloseHandle(tok);
    if (err == ERROR_NOT_ALL_ASSIGNED) { why = "your account doesn't have the 'Lock pages in memory' right yet"; return false; }
    if (err != ERROR_SUCCESS) { why = "AdjustTokenPrivileges failed"; return false; }
    return true;
}
#endif

struct Buffer { Node* p = nullptr; size_t bytes = 0; bool large = false; const char* method = "default"; };

static bool alloc_buffer(Buffer& b, size_t bytes, bool large, std::string& why) {
    b.bytes = (bytes + HUGE_SZ - 1) & ~(HUGE_SZ - 1);
    b.large = large;
#ifdef _WIN32
    DWORD flags = MEM_RESERVE | MEM_COMMIT;
    if (large) {
        SIZE_T lp = GetLargePageMinimum();
        if (lp == 0) { why = "this CPU/Windows doesn't support large pages"; return false; }
        b.bytes = (b.bytes + lp - 1) & ~(lp - 1);
        flags |= MEM_LARGE_PAGES;
    }
    b.p = static_cast<Node*>(VirtualAlloc(nullptr, b.bytes, flags, PAGE_READWRITE));
    if (!b.p) { why = last_error(); return false; }
#elif defined(__APPLE__)
  #if defined(__x86_64__) && defined(VM_FLAGS_SUPERPAGE_SIZE_2MB)
    if (!large) {
        void* m = mmap(nullptr, b.bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (m == MAP_FAILED) { why = std::string("mmap failed: ") + std::strerror(errno); return false; }
        b.p = static_cast<Node*>(m); b.method = "4KB";
    } else {
        // 1) whole array in one request. For anonymous mmap, macOS takes VM flags in the fd argument.
        void* m = mmap(nullptr, b.bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, VM_FLAGS_SUPERPAGE_SIZE_2MB, 0);
        if (m != MAP_FAILED) { b.p = static_cast<Node*>(m); b.method = "mmap superpage"; }
        // 2) same through the Mach VM call
        if (!b.p) {
            mach_vm_address_t addr = 0;
            if (mach_vm_allocate(mach_task_self(), &addr, b.bytes, VM_FLAGS_ANYWHERE | VM_FLAGS_SUPERPAGE_SIZE_2MB) == KERN_SUCCESS) {
                b.p = reinterpret_cast<Node*>(addr); b.method = "mach_vm_allocate superpage";
            }
        }
        // 3) reserve one virtual range, then map it 2 MB superpage by 2 MB superpage (same array, same addresses)
        if (!b.p) {
            void* raw = mmap(nullptr, b.bytes + HUGE_SZ, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
            if (raw == MAP_FAILED) { why = std::string("reserve failed: ") + std::strerror(errno); return false; }
            uintptr_t base = (reinterpret_cast<uintptr_t>(raw) + HUGE_SZ - 1) & ~(HUGE_SZ - 1);
            size_t done = 0;
            for (; done < b.bytes; done += HUGE_SZ) {
                mach_vm_address_t a = base + done;
                if (mach_vm_allocate(mach_task_self(), &a, HUGE_SZ, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE | VM_FLAGS_SUPERPAGE_SIZE_2MB) != KERN_SUCCESS)
                    break;
            }
            if (done < b.bytes) {
                munmap(raw, b.bytes + HUGE_SZ);
                char msg[200];
                std::snprintf(msg, sizeof msg, "superpages ran out after %zu MB of %zu MB", done >> 20, b.bytes >> 20);
                why = msg; return false;
            }
            b.p = reinterpret_cast<Node*>(base); b.method = "superpages mapped one by one";
        }
    }
  #else
    if (large) { why = "2 MB superpages are only available on Intel Macs (Apple Silicon uses 16 KB pages)"; return false; }
    void* m = mmap(nullptr, b.bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED) { why = std::string("mmap failed: ") + std::strerror(errno); return false; }
    b.p = static_cast<Node*>(m);
  #endif
#else
    // Linux build, for testing: 4 KB = MADV_NOHUGEPAGE, large = MADV_HUGEPAGE (transparent huge pages)
    void* raw = mmap(nullptr, b.bytes + HUGE_SZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (raw == MAP_FAILED) { why = "mmap failed"; return false; }
    b.p = reinterpret_cast<Node*>((reinterpret_cast<uintptr_t>(raw) + HUGE_SZ - 1) & ~(HUGE_SZ - 1));
    madvise(b.p, b.bytes, large ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
#endif
    std::memset(b.p, 0, b.bytes);                        // touch everything: no page faults while timing
    return true;
}

static void free_buffer(Buffer& b) {
#ifdef _WIN32
    if (b.p) VirtualFree(b.p, 0, MEM_RELEASE);
#else
    // test build: keep it simple (the process exits soon); release via munmap of the aligned part
    if (b.p) munmap(b.p, b.bytes);
#endif
    b.p = nullptr;
}

// ---------------------------------------------------------------- measurement
static double measure(Node* a, size_t n, bool random_mode, uint64_t hops, uint64_t seed) {
    using clk = std::chrono::steady_clock;
    volatile uint64_t sink = 0;
    if (random_mode) {
        // one random cycle through all nodes (Sattolo's algorithm): no prefetching possible
        rng_state = 88172645463325252ull ^ (seed * 0x9E3779B97F4A7C15ull);
        std::vector<uint32_t> perm(n);
        for (size_t i = 0; i < n; i++) perm[i] = static_cast<uint32_t>(i);
        for (size_t i = n - 1; i > 0; i--) { size_t j = rng() % i; std::swap(perm[i], perm[j]); }
        for (size_t i = 0; i < n; i++) a[perm[i]].next = perm[(i + 1) % n];
        std::vector<uint32_t>().swap(perm);

        uint64_t p = 0;
        for (uint64_t i = 0; i < 1000000; i++) p = a[p].next;           // warm-up
        auto t0 = clk::now();
        for (uint64_t i = 0; i < hops; i++) p = a[p].next;              // every load depends on the last
        auto t1 = clk::now();
        sink = p;
        return std::chrono::duration<double, std::nano>(t1 - t0).count() / double(hops);
    } else {
        uint64_t passes = std::max<uint64_t>(2, hops / n), s = 0;
        for (size_t i = 0; i < n; i++) s += a[i].next;                  // warm-up pass
        auto t0 = clk::now();
        for (uint64_t r = 0; r < passes; r++)
            for (size_t i = 0; i < n; i++) s += a[i].next + r;
        auto t1 = clk::now();
        sink = s;
        return std::chrono::duration<double, std::nano>(t1 - t0).count() / double(passes * n);
    }
    (void)sink;
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    size_t m = v.size() / 2;
    return v.size() % 2 ? v[m] : (v[m - 1] + v[m]) / 2;
}

// ---------------------------------------------------------------- main
int main(int argc, char** argv) {
    size_t size_mb = 2048; int runs = 5; uint64_t hops = 50000000ull; bool sweep = false;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--size-mb" && i + 1 < argc) size_mb = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--runs" && i + 1 < argc) runs = std::atoi(argv[++i]);
        else if (a == "--hops" && i + 1 < argc) hops = std::strtoull(argv[++i], nullptr, 10);
        else if (a == "--sweep") sweep = true;
        else { std::cerr << "usage: tlb_bench [--size-mb N] [--runs N] [--hops N] [--sweep]\n"; return 2; }
    }

#ifdef _WIN32
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);
    std::string why;
    bool priv = enable_lock_memory_privilege(why);
    if (!priv) {
        std::cerr << "\nLarge pages are not available: " << why << ".\n"
                  << "Grant 'Lock pages in memory' to your account (see README: grant_lock_pages.ps1),\n"
                  << "sign out and back in, then run this from a terminal opened with 'Run as administrator'.\n\n";
        return 1;
    }
    MEMORYSTATUSEX ms{}; ms.dwLength = sizeof ms; GlobalMemoryStatusEx(&ms);
    double total_gb = ms.ullTotalPhys / 1073741824.0, avail_gb = ms.ullAvailPhys / 1073741824.0;
    std::string os = "Windows";
#else
  #ifdef __APPLE__
    uint64_t memsize = 0; size_t ml = sizeof memsize; sysctlbyname("hw.memsize", &memsize, &ml, nullptr, 0);
    double total_gb = memsize / 1073741824.0, avail_gb = 0; std::string os = "macOS (2 MB superpages)";
    setpriority(PRIO_PROCESS, 0, -5);   // ignored without root; harmless
  #else
    double total_gb = 0, avail_gb = 0; std::string os = "Linux (test build, transparent huge pages)";
  #endif
#endif

    // ---- preflight: make sure the 2 MB allocation works before spending minutes on 4 KB runs
    {
        Buffer t; std::string err;
        if (alloc_buffer(t, size_mb * 1024ull * 1024ull, true, err)) {
            std::cout << "2 MB pages OK (" << t.method << ")\n";
            free_buffer(t);
        } else {
            std::cerr << "Can't get " << size_mb << " MB of 2 MB pages: " << err << "\n";
            size_t best = 0;
            for (size_t s = 2; s < size_mb; s *= 2) {
                Buffer u; std::string e2;
                if (alloc_buffer(u, s * 1024ull * 1024ull, true, e2)) { best = s; free_buffer(u); } else break;
            }
            if (best) std::cerr << "Largest size that works right now: " << best << " MB. Run again with --size-mb " << best
                                << " (or restart the computer and run this first, to free contiguous memory).\n";
            else std::cerr << "No 2 MB pages available at all right now. Restart the computer and run this first.\n";
            return 1;
        }
    }

    MKDIR("results");
    std::ostringstream setup;
    std::time_t now = std::time(nullptr); char ts[64]; std::strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    setup << "date:    " << ts << "\n"
          << "os:      " << os << "\n"
          << "cpu:     " << cpu_brand() << "\n";
    if (total_gb > 0) { char m[96];
        if (avail_gb > 0) std::snprintf(m, sizeof m, "memory:  %.1f GB total, %.1f GB available\n", total_gb, avail_gb);
        else std::snprintf(m, sizeof m, "memory:  %.1f GB total\n", total_gb);
        setup << m; }
    setup << "array:   " << size_mb << " MB, runs: " << runs << ", hops: " << hops << "\n"
          << "TLB sizes: look up your CPU's L1 dTLB and STLB entries (e.g. on chipsandcheese.com or the vendor's optimization manual)\n";
    std::cout << setup.str() << std::endl;
    std::ofstream("results/setup.txt") << setup.str();

    const size_t bytes = size_mb * 1024ull * 1024ull;
    std::ofstream csv("results/main.csv");
    csv << "pages,mode,size_mb,run,ns_per_access,huge_pct\n";
    double med[2][2]; // [mode][pages]

    for (int mode = 0; mode < 2; mode++) {                // 0 random, 1 sequential
        for (int pg = 0; pg < 2; pg++) {                  // 0 = 4 KB, 1 = 2 MB
            std::vector<double> v;
            for (int r = 1; r <= runs; r++) {
                Buffer b; std::string err;
                if (!alloc_buffer(b, bytes, pg == 1, err)) {
                    std::cerr << "Allocation of " << size_mb << " MB with " << (pg ? "2 MB large pages" : "4 KB pages")
                              << " failed (" << err << ").\n";
                    if (pg) std::cerr << "Large pages need physically contiguous free memory. Close programs, or restart the computer and\n"
                                         "run this first; or try a smaller array: --size-mb 1024\n";
                    return 1;
                }
                double ns = measure(b.p, b.bytes / sizeof(Node), mode == 0, hops, r);
                free_buffer(b);
                v.push_back(ns);
                csv << (pg ? "thp" : "4k") << "," << (mode ? "seq" : "random") << "," << size_mb << "," << r << "," << ns << "," << (pg ? 100 : 0) << "\n";
                std::printf("  %-7s %-4s run %d: %8.2f ns/access\n", mode ? "seq" : "random", pg ? "2MB" : "4KB", r, ns);
                std::fflush(stdout);
            }
            med[mode][pg] = median(v);
        }
    }
    csv.close();

    std::ostringstream sum;
    char line[200];
    sum << "=== Result (median of " << runs << " runs, " << size_mb << " MB array) ===\n";
    for (int mode = 0; mode < 2; mode++) {
        std::snprintf(line, sizeof line, "%-7s 4 KB pages: %7.2f ns   2 MB pages: %7.2f ns   -> %.2fx faster with large pages\n",
                      mode ? "seq" : "random", med[mode][0], med[mode][1], med[mode][0] / med[mode][1]);
        sum << line;
    }
    std::cout << "\n" << sum.str();
    std::ofstream("results/summary.txt") << setup.str() << "\n" << sum.str();

    if (sweep) {
        std::cout << "\n=== Sweep: random access, array size vs page size ===\n";
        std::ofstream sw("results/sweep.csv");
        sw << "size_mb,pages,ns_per_access\n";
        for (size_t s = 1; s <= size_mb && s <= 8192; s *= 2) {
            for (int pg = 0; pg < 2; pg++) {
                std::vector<double> v;
                for (int r = 1; r <= 3; r++) {
                    Buffer b; std::string err;
                    if (!alloc_buffer(b, s * 1024ull * 1024ull, pg == 1, err)) { std::cerr << "sweep allocation failed: " << err << "\n"; return 1; }
                    v.push_back(measure(b.p, b.bytes / sizeof(Node), true, 20000000ull, r));
                    free_buffer(b);
                }
                double m = median(v);
                sw << s << "," << (pg ? "thp" : "4k") << "," << m << "\n";
                std::printf("  %5zu MB  %-4s %8.2f ns/access\n", s, pg ? "2MB" : "4KB", m);
                std::fflush(stdout);
            }
        }
    }
    std::cout << "\nDone. Results in the results folder. Charts: python plot.py\n";
    return 0;
}
