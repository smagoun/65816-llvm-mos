# llvm816

LLVM/Clang C compiler for the WDC 65816 / Apple IIgs.

Compiles C (and a minimal subset of C++) to native 65816 machine code,
links to a relocatable OMF binary, and runs under MAME's apple2gs.
Tuned for speed: CoreMark runs about 4 times as fast as with Calypsi or
ORCA/C.  Its code is larger than theirs.

**This is a fork** of
[AI_Slop/65816-llvm-mos](https://forge.duensing.digital/AI_Slop/65816-llvm-mos).

## What you get

- **`clang --target=w65816`** — full C99 + parts of C11, optimized at
  `-O2` by default. Soft-float and soft-double included.
- **C standard library subset** — `stdio.h`, `stdlib.h`, `string.h`,
  `math.h`, `time.h`, `setjmp.h`, etc. See
  [`runtime/include/`](runtime/include/) for the complete list.
- **C++ via `clang++`** — single + multiple inheritance, virtual base
  diamonds, RTTI, `dynamic_cast`, `new` / `delete` / `new[]` / `delete[]`,
  Meyers singletons (`__cxa_guard_*`), global ctors via `.init_array`,
  global / static-local dtors actually run at exit (`__cxa_atexit` +
  `__run_cxa_atexit`), SJLJ exceptions.  Backed by `runtime/libcxxabi.o`
  + `libcxxabiSjlj.o`.
- **ETL** — vendored [Embedded Template Library](https://www.etlcpp.com/)
  at `runtime/include/c++/etl/` (MIT, header-only).  Fixed-capacity
  `etl::vector<T,N>`, `etl::string<N>`, `etl::map<K,V,N>`,
  `etl::optional`, `etl::delegate`, etc. — no malloc, no exceptions,
  fits the IIgs memory model.
- **`link816`** — relocating linker producing GS/OS-loadable OMF
  binaries (single- or multi-segment).
- **MAME integration scripts** — compile, link, and run a program
  under MAME's apple2gs with one command.
- **Apple IIgs Toolbox bindings** — `<iigs/toolbox_full.h>` exposes
  ~1300 toolbox routines from 35 tool sets.

## Quick start

After installation (see [docs/INSTALL.md](docs/INSTALL.md)):

```bash
# Write a tiny C program that computes 1+2+...+10 = 55 and stores it.
cat > hello.c <<'EOF'
int main(void) {
    unsigned short x = 0;
    for (int i = 1; i <= 10; i++) x += i;        // x = 55 = 0x37
    // Write to a known 24-bit absolute address.  The compiler lowers
    // this to `sta long $025000` — no bank switching needed.  The MAME
    // test harness reads this cell to verify the program ran.
    *(volatile unsigned short *)0x025000 = x;
    while (1) {}
}
EOF

# Compile, link, run under MAME, check the result.
./tools/llvm-mos-build/bin/clang --target=w65816 -O2 -c hello.c -o hello.o
./tools/link816 -o hello.bin --text-base 0x1000 \
    runtime/crt0.o runtime/libc.o runtime/libgcc.o hello.o
bash scripts/runInMame.sh hello.bin --check 0x025000=0037
```

See [docs/USAGE.md](docs/USAGE.md) for a full walkthrough including
multi-segment builds and the Apple IIgs Toolbox.

### Register-heavy code and the regalloc fallback

The 65816 has a single accumulator, which LLVM's register allocation does
not expect: register-heavy functions used to abort with `ran out of
registers during register allocation`.  `patches/0010-*` and `0011-*` cured
every cause we know of.  Should the error come back, it is not a miscompile,
and LLVM's `basic` allocator may still place the function.

The project build scripts handle this automatically via
`scripts/ccRegallocFallback.sh`, which compiles with greedy and silently
retries the affected translation unit with `-mllvm -regalloc=basic` only
when it hits that error.  `tests/lua/build.sh`, `tests/coremark/build.sh`,
and `runtime/build.sh` route their compiles through it.

If you invoke `clang` directly and hit the error on your own
register-heavy code, either compile that file through the wrapper:

```bash
./scripts/ccRegallocFallback.sh ./tools/llvm-mos-build/bin/clang \
    --target=w65816 -O2 -c heavy.c -o heavy.o
```

or just add `-mllvm -regalloc=basic` to that one compile.

## Project layout

```
runtime/         C standard library + crt0 startup
  src/           sources (C and .s)
  include/       headers
  *.o            built object files
src/             our LLVM/Clang sources (W65816 target backend)
  clang/         clang patches
  llvm/          LLVM patches + W65816 target
  link816/       relocating linker
patches/         patches against vanilla llvm-mos
scripts/         install scripts, MAME runners, benchmarks
tests/           regression tests; tests/quality/ measures accuracy and speed
tools/           installed compilers, MAME, ROMs, Calypsi (reference)
benchmarks/      small programs for cycle counts and code size
compare/         side-by-side asm vs Calypsi
docs/            this directory — INSTALL.md, USAGE.md, design notes
```

## Status

Stable enough to build real programs.  Every bug we know of that made the
compiler produce wrong results without an error is fixed; what is left is
listed, with how it was tested, in
[docs/QUALITY_REPORT.md](docs/QUALITY_REPORT.md).  The larger gaps: `log`,
`sin` and their relatives are good to 7–11 digits, and all
testing was in emulators, not on a real IIgs.

**Speed against Calypsi 5.19**, cycles per call in MAME (2026-12-24), 24-bit
pointers on both sides, `-O2` against `-O 2 --speed`; lower is better:

| Benchmark | Ours | Calypsi | Ratio |
|---|---:|---:|---:|
| **CoreMark**, one iteration | 6,353,511 | 26,878,330 | **0.24×** |
| dotProduct | 1,154 | 6,013 | **0.19×** |
| bsearch | 428 | 2,616 | **0.16×** |
| sumOfSquares | 6,474 | 16,376 | **0.40×** |
| bubbleSort | 10,178 | 26,729 | **0.38×** |
| strLen | 922 | 1,098 | **0.84×** |
| djb2Hash | 1,672 | 2,409 | **0.69×** |
| popcount | 1,163 | 1,762 | **0.66×** |
| strcpy | 616 | 1,003 | **0.61×** |
| memcmp | 663 | 464 | 1.43× |
| fib | 11,516 | 11,402 | 1.01× |
| **Geometric mean of the ten small ones** | | | **0.53×** |

Calypsi's default is 16-bit data pointers, which are faster but reach one
bank.  With those on both sides (`-mllvm -w65816-dbr-safe-ptrs` here) the mean
is 0.58× and CoreMark 0.30×.  Both compilers' programs gave the same answers,
except that Calypsi 5.19 gets `benchmarks/mandelbrot.c` wrong and needed one
line of CoreMark's setup changed.  [STATUS.md](STATUS.md) has all the figures.

**Size against Calypsi 5.19**: ours is larger, more so than this page used to
say.  With 24-bit pointers CoreMark is 1.49× at `-O2` and 1.31× at `-Os`, and Lua
5.1.5 1.49×; with 16-bit pointers CoreMark is 1.86× and Lua 2.02×.  The earlier
0.73× and 0.93× compared object files on disk, which are mostly relocations
and symbols.

To reproduce, with `cc65816` on the `PATH` and MAME (`MAME` and
`MAME_ROMPATH` say where, if not in the default place):

```bash
python3 tests/quality/bench/calypsi.py speed       # benchmarks/, about 4 minutes
python3 tests/quality/bench/calypsi.py coremark
python3 tests/quality/bench/calypsi.py size
```

**Speed against ORCA/C 2.3**: 2.17 times as fast on 17 integer benchmarks,
3.9 times on CoreMark.

On real programs:
- **Lua 5.1.5** (17K LoC, 24 source files) compiles and links clean.
- **CoreMark 1.0** compiles, runs, and passes its own checks.
- **ETL** containers (vector, string, map, optional, delegate) — full
  end-to-end probe in `demos/etlProbe.cpp`, ~20 KB total under GNO.

See [STATUS.md](STATUS.md) for full language and runtime feature
coverage, and [LLVM_65816_DESIGN.md](LLVM_65816_DESIGN.md) for
backend internals.

## Documentation

- [docs/INSTALL.md](docs/INSTALL.md) — system requirements and install
  steps
- [docs/USAGE.md](docs/USAGE.md) — compile, link, run, debug
- [STATUS.md](STATUS.md) — current language/runtime support matrix
- [LLVM_65816_DESIGN.md](LLVM_65816_DESIGN.md) — backend design notes

## License

The Apache License v2.0 with LLVM Exceptions, the license of llvm-mos and
the LLVM project (`LICENSE.TXT`, llvm-mos's own, from the commit in
`llvmMosCommit.txt`). It covers the runtime too: by the LLVM Exceptions, a
program the runtime is compiled into may be shipped without meeting the
license's notice conditions (sections 4(a), 4(b) and 4(d)).

Third-party code in this repository keeps its own license:

| Path | What | License |
|---|---|---|
| `runtime/include/c++/etl/` | The Embedded Template Library | MIT (its `LICENSE`) |
| `tests/lua/lua-5.1.5/` | Lua 5.1.5 | MIT (its `COPYRIGHT`) |
| `tests/coremark/coremark-src/` | CoreMark | Apache 2.0, plus EEMBC's acceptable use agreement for the CoreMark trademark (its `LICENSE.md`) |
| `demos/frame.c`, `demos/minicad.c`, `demos/reversi.c` | Ports of Byte Works' 1989 ORCA/C samples (Mike Westerfield, Barbara Allred) | Byte Works' copyright; license Unknown |
