# 001 · TLB and huge pages: same code, only the page size changes

Benchmark from the ML Guy video **"Why Your CPU Caches Memory Addresses | TLB Explained"**: https://youtu.be/qpdWEeJHjw8

**Windows only.** Please read this whole page before running anything.

## What it does

The program follows random pointers through a large array. Each load depends on the previous one, and each node takes one 64-byte cache line. It runs the same code twice:

- with normal **4 KB pages**
- with **2 MB large pages** (`VirtualAlloc` with `MEM_LARGE_PAGES`)

Nothing else changes. A sequential pass over the same array is the control: there the page size should make little or no difference.

On Windows, a large-page allocation either succeeds completely or fails. So when the 2 MB run works, the whole array really is on large pages.

## My results

AMD Ryzen 7 9700X, Windows, 32 GB RAM, median of the runs:

| Working set | 4 KB pages | 2 MB pages | |
|---|---|---|---|
| Up to 16 MB | ~9–10 ns | ~9–10 ns | no difference: everything fits in the TLB |
| 24 MB (7 runs) | 17.9 ns | 11.8 ns | about 1.5x faster; runs vary a lot at this size |
| 2 GB, random | 112.4 ns | 98.2 ns | about 14% faster |
| 2 GB, sequential | 1.28 ns | 1.26 ns | no difference |

The 32 MB point is skipped on purpose. It sits right at the edge of this CPU's 32 MB L3 cache, so it jumps around from run to run.

## 1. Allow large pages (once)

Windows only lets a program use large pages if your account has the **"Lock pages in memory"** right. Large pages are locked in RAM and can't be moved to disk, which is why Windows asks for it.

1. Open PowerShell with **Run as administrator** in this folder and run:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\grant_lock_pages.ps1
   ```
   This works on Windows Home and Pro. It uses `secedit`; on Pro you can also use `secpol.msc` → Local Policies → User Rights Assignment → Lock pages in memory.
2. **Sign out and back in** (or restart). The right only applies to new logins.

To remove the right again when you're done:
```powershell
powershell -ExecutionPolicy Bypass -File .\grant_lock_pages.ps1 -Revoke
```

## 2. Build or download

**Building it yourself is recommended**, so you know exactly what you run:

- **Visual Studio** (x64 Native Tools Command Prompt): `cl /O2 /EHsc /std:c++17 tlb_bench.cpp`
- **MSYS2 / MinGW**: `g++ -O2 -march=native -std=c++17 -o tlb_bench.exe tlb_bench.cpp`

`tlb_bench.exe` in this folder is a prebuilt copy, cross-compiled from `tlb_bench.cpp` (Zig/Clang, x86-64, statically linked). It isn't signed, so Windows SmartScreen may warn you. SHA-256:

```
be056f86d7c4cd7c83e9acecc82507d13040b6cbfedd84d1643f39871225296e
```

Check it in PowerShell with `Get-FileHash .\tlb_bench.exe`.

## 3. Run

Open a terminal with **Run as administrator** (some systems need it to switch the right on inside the program) and go to this folder. Close heavy programs and plug in the charger on a laptop. Then run:

```bat
tlb_bench.exe --sweep
```

That's the main comparison (random and sequential, 4 KB vs 2 MB, 5 runs each, median) plus a size sweep from 1 MB to 2 GB. It takes about 5–15 minutes. Without `--sweep` it takes 2–4 minutes.

Options:
- `--size-mb 4096`: bigger array; needs about 6 GB free
- `--size-mb 1024`: if memory is tight
- `--runs 7`: more runs per point

**If the 2 MB allocation fails:** large pages need physically contiguous free memory, which gets scarce after Windows has been running for a while. Restart, run the benchmark first thing, or use `--size-mb 1024`.

## 4. Charts (optional)

```bat
pip install matplotlib
python plot.py
```

This writes `results\chart_main.png` and `results\chart_sweep.png`.

## Output (`results\`)

| File | Contents |
|---|---|
| `setup.txt` | Date, CPU, memory, array size, runs |
| `main.csv`, `summary.txt` | Every run, the medians and the speed-up for random and sequential access |
| `sweep.csv` | ns per access from 1 MB up to the array size, 4 KB vs 2 MB |

## Notes

- Results depend on the CPU's TLB sizes, cache sizes and memory. Expect a different curve on your machine, but the same shape: no difference while everything fits in the TLB, then 2 MB pages pulling ahead for random access.
- Windows has no built-in TLB-miss counter like `perf` on Linux. Intel VTune (Intel CPUs) or AMD uProf (AMD CPUs) can show DTLB misses.
- The source also contains Linux and Intel-Mac code paths, but only the Windows version is tested here.

Use at your own risk.
