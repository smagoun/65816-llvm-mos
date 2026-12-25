# C compiler quality and speed report

First measured 2026-12-22 on branch `civ1-fixes` at `e7ce90a`, then again on
2026-12-23 after fixing every bug in section A, plus B2, B3
and B1. The fixes are in the
compiler backend, the runtime and, for B1, LLVM itself. Repros, harness and benchmarks are in
[`tests/quality/`](../tests/quality/).

## Summary

- **Accuracy: the known silent wrong results in compiled C are fixed**,
  nineteen causes in all, and so are the one in inline asm (B5) and two in the
  linker (B9). So are the library's:
  `printf`, `strtol`, `strtod`, `sqrt`, subnormal numbers and others (section C).
  What is left open is in sections B and C below; the largest item is that
  `log`, `sin` and their relatives are good to only 7–11 digits (C9).
- **Speed: good.** On 17 integer benchmarks `-O2` code is 2.17× as fast as
  ORCA/C (geometric mean), and CoreMark is 3.9× as fast. Loops over arrays got
  faster after the first measurement, the sieve by 2.5×. ORCA/C is about level
  on quicksort and on a `switch`-based VM, and slower on the rest. Software floating point is
  slow. The bug fixes cost speed in two places: about 3.5% in the `float`
  Mandelbrot benchmark, which now rounds correctly, and 11% in the bitwise
  CRC-16 at `-O2` (B1). Subnormals cost another 3% in both floating-point
  benchmarks (C4).
- **Against Calypsi 5.19:** CoreMark takes 0.24× its time and ten small programs
  0.53× (geometric mean, 24-bit pointers), but the code is 1.5× as large.
- **Reliability: random programs all compile.** "Ran out of registers" stopped
  about 2.5% of them at first; its three known causes are fixed (B1).

## Bugs, in suggested order of fixing

"Repro" numbers are files in `tests/quality/repro/`. Run them all with
`python3 tests/quality/runRepros.py`.

### A. Silent wrong results (all fixed)

Backend files are in `src/llvm/lib/Target/W65816/`, tests in
`src/llvm/test/CodeGen/W65816/`.

| # | Repro | Levels | Problem | Cause and fix | Test |
|---|---|---|---|---|---|
| A1 | 02 | all | Signed `long long` `/` and `%` were wrong (`100/7` gave `-14`) | `__divdi3`/`__moddi3` kept the sign in `$FA`, which the division overwrites. It is now on the stack (`runtime/src/libgcc.s`) | repro |
| A2 | 01 | all | A struct passed by value was not copied, so the callee's writes changed the caller's object | The caller now makes the copy (`LowerCall`). Such calls cost more than before, because the copy was missing | `byval-copy.ll` |
| A3 | 06 | all | `float` `*` was wrong for about 1% of operands, far beyond rounding | Carry terms reworked (`runtime/src/softFloat.c`) | repro |
| A4 | 03, 04 | O1+ | A branch tested stale flags | `ORAfi`, `ANDfi`, `EORfi` were missing from the pass that saves flags around such instructions, and dropping a `cmp #0` did not mark the load before it as the test (`W65816StackSlotCleanup.cpp`) | `orafi-flag-wrap.mir` |
| A5 | 05 | O1, O2, Os | A `switch` in a loop compared a stale X | A reused register was not added to the live-in lists of the blocks it crossed (`W65816FarPtrStageReuse.cpp`) | `far-ptr-stage-reuse.mir` |
| A6 | 10 | all | Functions with a variable-length array or `alloca` used the wrong locals | Addresses of fixed locals now come from the frame pointer. Leaving a VLA's scope also never gave its stack back; it does now | `vla-frame-address.ll` |
| A7 | 11 | all | Computed `goto` jumped to the wrong place unless the direct page was 0 | The jump is now `pei`/`rts`, which works for any direct page. `&&label` as a value no longer crashes the compiler | `brind-*.ll` |
| A8 | 12 | O0 | Inline asm with `"a"` and `"y"` inputs got a wrong `"a"`; it did not compile at O1+ | X↔Y copies use `txy`/`tyx`, and A is loaded last | `copy-xy.mir`, `inline-asm-a-last.ll` |
| A9 | 19 | O0 | Wrong values after a call in functions with large frames | A reload was placed between the call and the code that restores the frame pointer | `far-frame-reload-after-call.ll` |
| A10 | 07 | all | `float` `+ - /`, integer→`float` and `double`→`float` truncated | They now round to nearest, ties to even | repro |
| A11 | 17 | all | `_Alignas` above 2 on a local was ignored | New pass `W65816AlignAllocas.cpp` | `overaligned-alloca.ll` |
| A12 | – | O0 | Storing a `char` in a large frame overwrote the byte after it | The far store was always 16 bits wide (`W65816RegisterInfo.cpp`) | `far-byte-slot-store.mir` |
| A13 | 20 | O0 | `return 0` from a `long` function could leave garbage in the low half | `lda #0; tax` became `ldx #0` although A was still needed | `lda-tax-a-live.mir` |
| A14 | 21 | O0 | A value was read from a stale A, for example the sign when widening `int` to `long long` | Three rewrites that forward a copied stack slot dropped the load without checking that A was unused | `slot-copy-a-live.mir` |
| A15 | 22 | O2, Os | A `switch` in a loop took the wrong case | As A4, for 8-bit add and subtract. The pass now treats any arithmetic pseudo that does not declare flags this way, instead of relying on its list | `orafi-flag-wrap.mir` |
| A16 | 25 | O1+ | A loop could end after one turn, for example a nested loop that sums its outer counter | When `W65816NarrowI32Mul.cpp` made a 32-bit counter 16 bits wide, a loop test on the stepped counter became undefined | `narrow-iv-stepped-use.ll` |
| A17 | 26 | O1+ | A function returning `long long` or `double` could change its caller's variables | It restored the caller's `$C0`–`$CE` words from the stack after freeing the frame they were in (`W65816StackRelToImg.cpp`) | `callee-saved-homes.ll` |
| A18 | 41 | O0 | An inline asm with one value for an `"x"` and an `"r"` operand and another for `"y"` got the `"y"` value in the `"r"` one | A copy from A to the direct page did not say that it reads A, so the instruction loading A was deleted (`copyPhysReg`) | `copy-to-dp-reads-a.mir` |

A12–A15 were not in the first report. They turned up in the GCC tests and in
random programs run at `-O0`, which the first round of random testing left out.

### B. Hangs, crashes and code that does not build

| # | Repro | Levels | Problem |
|---|---|---|---|
| B1 | 18, 34 | O1+ | **Fixed** by `patches/0010-regalloc-spill-two-address-chains.patch` and `0011-regalloc-single-register-class.patch`: "ran out of registers during register allocation". See below. No failure is known; `scripts/ccRegallocFallback.sh`, which retries with `-mllvm -regalloc=basic`, stays as a safety net. Tests: `regalloc-two-address-chain.ll`, `regalloc-two-address-move.ll`, `regalloc-spill-fragments.ll` |
| B2 | 09 | O1+ | **Fixed.** Compiler crash on `((u64)hi << 32) \| lo`, 64-bit `x << 32`, `x << 48` and `* 2^32`: `copyPhysReg` could copy the high word of an `i64` return value only from and to A. It now takes any register. Tests: `i64-return-high-word.ll`, `copy-dpf0.mir` |
| B3 | 08 | all | **Fixed.** `(float)LONG_MIN` never returned: `__floatsisf` negated it as a signed long |
| B4 | 13 | all | **Mostly fixed.** `long long` ↔ `float`/`double` did not link (`__floatdidf`, `__fixdfdi` and relatives); all eight are there now. Still missing: complex `*` and `/`, `__powi*`, `__mulodi4`, `__atomic_*` |
| B5 | 23, 40 | all | **Fixed.** Two `"r"` operands of an inline asm silently shared A, and `%0` was rejected. Each is now in the direct page and prints as its address; two values for one `"a"`, `"x"` or `"y"` are an error. Tests: `inline-asm-r.ll`, `inline-asm-same-reg.ll`. `"m"` operands crashed the compiler; one now prints as `[0xd0]`, its address being in the direct page. Test: `inline-asm-m.ll` |
| B6 | – | all | The compiler runs for more than 40 s on large inline `memcpy`/`memset` tests (GCC `memclr`, `memcpy-a1`, `-a2`, `-a4`, `-a8`) |
| B7 | – | – | Single-segment programs must fit bank 0. CoreMark at `-O2` missed by 292 bytes until `printf` shrank by 7 KB; moving data to another bank links, but the program then fails to load. Separately, `demos/buildGno.sh:90` fixes `--bss-base 0xA000`, which stops a program with an 8 KB static array from linking; without that option it links |
| B8 | 27 | O1+ | **Fixed.** Dividing a GCC vector of signed elements by differing powers of two that include 1, `v / (SV){1,4,2,8,16,64,32,128}`, returned `v`; `%` was wrong too. The backend had no `getSetCCResultType` for vectors, so "is the divisor 1?" was asked once for all elements. Test: `vector-setcc-type.ll` |
| B9 | 28 | all | **Fixed.** `link816` ignored the alignment of globals: `__attribute__((aligned(16))) int x` could land on any address, and GCC's `pr91597` and `alloca-1` passed or failed by luck of layout. It now aligns every section except `.init_array`. A program the GS/OS Loader places can count on 256 bytes at most, the most the Loader is known to honor. Also fixed: with pinned (`.text.segN`) and ordinary code in one segment, symbols could point into the wrong function. Test: `tests/quality/linkfuzz.py` |

**B1 in detail.** There were three causes, all in generic LLVM code that does not
expect a register class with one register.

1. LLVM marks a live range as impossible to spill when each of its segments is
   tiny (`CalcSpillWeights.cpp`). Every two-address instruction starts a new
   segment, so a chain like `copy ; asl ; sta` looked tiny piece by piece,
   although spilling inside it would free A. Adjoining segments now count as
   one. The basic allocator then has to be told not to spill its own spill code
   again, or it never ends.
2. The two-address pass moves an instruction up to save a copy
   (`TwoAddressInstructionPass.cpp`). It moved "copy the call's argument to A"
   above an instruction that needs A too, which no allocator can solve. It now
   leaves the instruction where it is if one it would cross has no register
   left. This hit 32-bit multiplications above all.
3. Spilling one live range can break up another. The greedy allocator took the
   pieces for spill code and never spilled them, however long they were
   (`RegAllocGreedy.cpp`). They now go through allocation like any other range,
   in both allocators.

The first fix cured 36 of 38 collected failures, `pr72824-2`, the masked-blit
benchmark at `-Os`, and Lua's `lvm.c` and `ltablib.c`. It made the bitwise CRC-16
benchmark 11% slower at O2. After it, 1 of 835 builds of small random programs
still failed, 2 of 345 of large ones, 2 of GCC's 3,908 torture sources and 3% of
the vector operations. The other two fixes cured all of these. Since then none of
about 1,850 builds of new random programs at O1, O2, O3, Os and Oz has failed, and
none of the 3,908 sources at O2 or Os. Lua, the runtime and `bench.c` compile to
the same code as before them.

### C. Library

| # | Repro | Problem |
|---|---|---|
| C1 | 14, 24 | **Fixed.** `printf` formatted `%e` and `%g` as `%f`, ignored the width for all three, printed any value ≥ 2³¹ as `2147483648` and stopped at 9 decimals. The digits are now exact. `%llo` of a large value also wrote past the digit buffer. Nor do `printf` and `fprintf` cut a call off at 255 characters any more (repro 29) |
| C2 | 15 | **Fixed.** `strtol` and its relatives wrapped on overflow; they now return the limit and set `errno`. They also accepted `+-5`, and gave the wrong end for `"0"` in base 0. `strtod` and `strtof` are now exact, rounded to nearest even, and read hexadecimal, `inf` and `nan`; an ordinary number takes a sixth of the time it did (repro 30) |
| C3 | 16 | **Fixed.** `ptrdiff_t` was 16-bit `int` in `stddef.h`; it is `long` now, like the compiler's own type, and so are `PTRDIFF_MAX`, `PRIdPTR` and `%td` |
| C4 | 30, 32 | **Fixed.** `float` and `double` flushed subnormals to zero, and `1/subnormal` gave a NaN pattern. `+ - * /`, the conversions and the functions of `math.h` that have to scale now handle them. The common path costs up to 3% more (`+` and `*` of `float`) |
| C7 | 31 | **Fixed.** `alloca` results could be odd, and `__attribute__((aligned))` with no number meant 16 although no type needs more than 2. It means 2 now, the results are even, and GCC's `alloca-1` passes. Test: `overaligned-alloca.ll` |
| C5 | 29, 38, 39 | Missing: `ilogb`. **Fixed:** `scanf` had no `%f`, `%e`, `%g` or `%a`; it rounds exactly, as `strtod` does. `freopen`, `putc` and the function `getc` were missing. (`difftime` was listed here by mistake: it is in `timeExt.o`, which the harness did not link.) **Fixed:** `rand()` without `srand()` was seeded from the clock, and C requires a fixed sequence. A program that relied on that has to call `srand(time(0))`. `tmpnam` and `mkstemp` keep their own clock-seeded generator |
| C6 | 29, 33 | **Fixed for GS/OS and GNO programs.** `malloc` ended at 48 KB in total and 32 KB at once. It now asks the Memory Manager for more, and a block over 32 KB gets a handle of its own, which `free` gives back. Heap windows are kept until the program ends. Bare-metal programs still have one window |
| C8 | 32 | **Fixed.** `sqrt` returned the negative root of every number below 1: `sqrt(0.25)` was `-0.5`. It showed only when the compiler could not work the result out itself. `asin`, `acos`, `hypot` and others use it. It is now exact, rounded to nearest, and takes a tenth of the time. `cbrt` of very small numbers was infinite |
| C9 | – | **Open.** Several `double` functions are not accurate to `double`. `sin`, `cos` and `tan` are right to 7–8 digits, `log`, `log2`, `log10` and `pow` to 8–11, fewer for `log` near 1. `sinh`, `tanh`, `asinh`, `atanh`, `log1p` and `expm1` lose digits as the argument nears 0 and return 0 for tiny ones. `sin`, `cos` and `tan` of huge arguments (1e60) are wrong or NaN. `fma` rounds twice. C sets no accuracy for most of these |
| C10 | 35 | **Fixed.** `fscanf` took a whole line, or 255 characters, and dropped what the format did not use, so reading numbers one at a time got only the first of each line. It now stops just past what it used |
| C11 | 36 | **Fixed.** `printf` printed the value 0 with precision 0 (`%.0d`, `%5.d`) as `0`; C asks for no digits |
| C12 | 37 | **Fixed.** Memory files (`mfsRegister`) came back empty after writing and closing them. `fprintf` to one also put a NUL after its text, and lost the last character of a text that just fitted |
| C13 | – | **Open.** Text files keep LF line ends, where Apple IIGS files have CR: `fgets` reads such a file as one line. Not tried on real GS/OS. GoldenGate converts LF to CR, which is why three ORCA tests fail |
| C14 | – | **Open.** `remove` and `rename` only take a disk file whose name contains `/` or `:`; `fopen` creates one without. A plain name returns -1 |

## Speed

Cycles come from `iix --cycles` and exclude printing. MAME agrees: in slow mode
all 20 benchmarks take the time `iix`'s count predicts, to within 0.6%, with the
same answers. In fast mode (2.8 MHz) MAME runs most at 2.6–2.9 cycles per µs;
block copies drop to 2.0 (cause not investigated).
Lower is better. "ORCA" is ORCA/C 2.3.0 B1 with `optimize -1`.
Every program printed the same answer from both compilers.

| Benchmark | `-O2` | `-Os` | ORCA | ORCA ÷ `-O2` |
|---|---:|---:|---:|---:|
| CoreMark, one iteration | 6,369,562 | 6,665,000 | 24,694,457 | 3.88 |
| 32-bit xorshift | 58,486 | 58,558 | 376,187 | 6.43 |
| 32-bit multiply/divide | 209,110 | 209,182 | 716,149 | 3.42 |
| linked list | 73,332 | 94,556 | 245,712 | 3.35 |
| CRC-32, table | 205,138 | 215,058 | 684,780 | 3.34 |
| 32-bit popcount | 52,167 | 52,240 | 163,684 | 3.14 |
| CRC-16, bitwise | 74,722 | 136,536 | 208,807 | 2.79 |
| masked blit | 102,217 | 102,182 | 269,884 | 2.64 |
| particles (structs) | 111,641 | 113,858 | 224,829 | 2.01 |
| bubble sort | 189,308 | 188,388 | 353,986 | 1.87 |
| matrix multiply | 792,313 | 1,072,144 | 1,479,812 | 1.87 |
| string loops | 17,974 | 18,046 | 38,720 | 2.15 |
| 16-bit multiply/divide | 223,211 | 223,286 | 379,038 | 1.70 |
| memcpy/memset/memcmp | 24,232 | 24,304 | 38,762 | 1.60 |
| sieve | 474,798 | 477,770 | 729,267 | 1.54 |
| recursive Fibonacci | 153,972 | 154,044 | 229,483 | 1.49 |
| quicksort | 474,394 | 470,128 | 481,259 | 1.01 |
| switch-based VM | 124,766 | 124,530 | 123,466 | **0.99** |

Floating point cannot be compared this way: iix runs ORCA's SANE calls natively
(`+`, `*` and `/` all cost exactly 336 cycles). ORCA's `sprintf` may benefit in
the same way.

**Options.** `-O3` equals `-O2`. `-Os` is 7% slower on average and compiles to
about 15% less code. `-regalloc=basic` is as fast as the default. The opt-in
`-w65816-dbr-safe-ptrs` made 6 of 16 benchmarks slower and 1 faster, so it is
not a general win. Counting code only, `-Os` output is roughly 10% larger than
ORCA's and `-O2` roughly 35% larger (approximate: ORCA's object sizes include
strings and `main`).

### Against Calypsi

Calypsi 5.19, `-O 2 --speed`, by `tests/quality/bench/calypsi.py`: cycles per call
in MAME at 1.023 MHz. The full tables, with 16-bit pointers and code sizes, are in
[`STATUS.md`](../STATUS.md). 24-bit pointers on both sides:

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

The published 0.62× is reproduced in substance: the same scripts give Calypsi the
same figures for half of the programs and close ones for four. Our side came to
0.65× with 16-bit pointers at first, since `strLen` had become slower, and to 0.58×
now that it is fixed. The published *size* ratios are not: they compared object
files. In code and constants CoreMark is 1.49× Calypsi's and Lua 1.49×.

Three faults of Calypsi 5.19 came up: `>> 16` of a negative `long long` is wrong (so
`mandelbrot` is left out), a loop counter is lost across a 32-bit multiply (CoreMark
hangs without a change to its setup), and Lua's `ldo.c` stops it with an internal
error in the large data model.

### What to improve

1. **Done: array loops.** Loop strength reduction turned `flags[k]` into a
   32-bit far pointer kept on the stack, because an address is a 32-bit value to
   it. It now gets 16-bit offsets for global arrays under 64 KB
   (`W65816ShortIndex.cpp`), and the loop keeps `sta flags,x`. Counters that
   repeat a value the loop works out anyway are dropped, far pointers that move
   together in an inner loop share one index, and an array's size now bounds a
   loop's turns, so `for (long i...)` ends on a 16-bit test. The sieve takes 43%
   of the time it did, the blit 77%, and no benchmark got slower. Over 24 further
   loop shapes (`bench/loops.c`) time falls by 14% on average, item 2 included:
   from 45% less for a `long` index to 2% more for summing a `long` array. Loops
   over arrays passed as pointers mostly stay as they were, and so do arrays of
   64 KB or more.
2. **Done: far-pointer updates.** Quicksort took 619,386 cycles at `-O2` and
   takes 474,394. Advancing a pointer now touches its bank word only when the low
   word carries. An `int` index that goes round nested loops takes the address of
   its element along (`W65816CarryPointer.cpp`) instead of extending and scaling
   the index each time the inner loop starts. A loop around other loops can keep
   its variables in the direct page, as inner loops already could, if it makes no
   calls. The sieve gained 7%, the bubble sort 7% and CoreMark 2%, and no
   benchmark got slower. What is left in quicksort: `&v[(l + r) / 2]`, saving
   registers around the recursion, and copies between pointer slots.
3. **Done: `sprintf("%d")`** took 56,600 cycles for 12345 and takes 9,200, and
   `%f` of 3.14159 went from 111,600 to 20,700. Digits come four at a time from
   a multiplication instead of a 64-bit division each. A `double` near `1e300`
   takes about 2 million cycles, because all its digits are exact. A program that
   uses `printf` is 7 KB smaller, or 2.7 KB if it computes with `double` too.
4. **`double` is slow**: `+` 2,600 cycles, `*` 15,500, `/` 49,000, `sqrt`
   40,000 (it was 375,000). `float`: `+` 1,300, `*` 2,500, `/` 5,100 (before the rounding fix
   1,100, 2,700 and 4,200).
5. **Locals whose address is taken** are reached through `[dp]` with
   `tsc; clc; adc; sta` before each access. A stack-relative access would do.
6. **Done: string loops.** `while (*p) p++` over 44 characters took 1,624 cycles, or
   2,182 with `-w65816-dbr-safe-ptrs`, and takes 922 and 814; Calypsi takes 1,098 and
   893. The loop steps an index in Y instead of the pointer and no longer counts
   beside it. `strcpy` went from 930 to 616. Only loops without branches in them
   get this: `memcmp` and `strcmp` do not.
7. **Code size**: 1.5× Calypsi's on CoreMark and Lua with 24-bit pointers, 1.9–2.0×
   with 16-bit ones.
8. **`-w65816-omit-entry-rep`** makes the demos 2.3% larger; it once saved 0.17%.
9. **Small waste**: `rep #0x30` on entry to every function, adjacent
   `rep`/`sep` pairs, `pha` … `pla` around register saves in prologues,
   `lda #0; sta` instead of `stz` in 8-bit code, and `>> 28` as a shift loop.

## How it was tested

| Suite | Before | After the fixes |
|---|---|---|
| GCC C torture, 1,684 tests: O0 / O1 / O2 | 1,477 / 1,487 / 1,491 pass | 1,518 / 1,523 / 1,522 (one passes in 21 s at O0, over the limit of 20) |
| Same: O3 / Os / O2 with the basic allocator | 1,492 / 1,486 / 1,495 | 1,512 / 1,512 / 1,512 |
| GCC IEEE, 69 tests: O0 / O1 / O2 / Os | 62 / 65 / 64 / 65 | 65 / 66 / 66 / 66 |
| ORCA/C conformance, 272 tests: O0 / O1 / O2 / Os | 165 / 170 / 171 / 170 | 193 / 201 / 201 / 201 |
| Every operator × every pair of integer types at O2, 20,155 functions | Wrong for A1 | All correct, no crashes |
| Random UB-free programs checked against a host model | 0 wrong of about 850 at O1–O3, Os, Oz, once A1 was patched | 0 wrong of 540 builds at O0–O3 and Os before the B1 fix (13 hit B1, 11 were too big to link at O0), and 0 of 480 at O1–O3 and Os after it (3 hit B1). With 14 functions a program instead of 3, the array-loop work turned up A17; since then 0 of 192 at O2 and Os (4 hit B1) |
| 300 random `double` operations each for `+ - * /` and compare | – | All correct |
| `printf`, `strto*` and `long long` ↔ floating conversions against the host, 6,480 random checks a seed (`lib.py`), and since then 576 of floating `scanf` | – | All correct |
| Same tool: `float` and `double` `+ - * /`, compares and conversions with many subnormals, `strtod` and `strtof`, and the exact functions of `math.h`, 3,276 checks a seed | 48 of 48 programs wrong for the first two | All correct |
| Random array loops, optimized builds against `-O0` (`loopfuzz.py`) | – | 0 wrong of 600 builds at O1, O2 and Os, once A16 was patched |
| Random inline asm mixing `"a"`, `"x"`, `"y"`, `"r"` and `"m"` operands, against values worked out in Python (`asmfuzz.py`) | – | 0 wrong of 800 builds at O0, O1, O2, Os and O2 with the basic allocator, 3 functions each |
| Random loops that walk pointers to an end mark, across bank boundaries, optimized builds against `-O0` (`walkfuzz.py`) | – | 0 wrong of 500 builds at O1, O2, Os, O2 with the basic allocator and O2 with 16-bit pointers |
| Random quicksort-like nests of scan loops, optimized builds against `-O0` (`scanfuzz.py`) | – | 0 wrong of 507 builds at O1, O2 and Os |
| Random operations on GCC vectors against the host compiler (`vecfuzz.py`) | – | 0 wrong in 300 programs of 12 operations, half at O0 and O1, half at O2 and Os. About 3% of the operations hit B1 at O1 and above and were left out; since its last fixes none does, and 480 more operations are right |
| Random links, every symbol's alignment, address and bytes (`linkfuzz.py`) | 0 of 60 right | 300 of 300 right |
| The 42 repros | – | All pass at O0, O1, O2, Os and O2 with the basic allocator |
| The repo's FileCheck tests | 86 of 86 pass | 113 of 113 pass (27 are new) |

No test that passed before now fails.

Most torture failures are not bugs. They use GCC-only features or assume a
32-bit `int`. Each O2 failure that ran and gave a wrong result or timed out was
reviewed; the genuine ones are listed above. So were the ORCA tests that build
and fail. They assume ORCA's types and extensions, have undefined behaviour, or
meet GoldenGate's line ends (C13). Four `scanf` tests, three of them only at O0,
are just too big to link since `scanf` reads floating numbers.

**Undefined behaviour** was consistent between O0 and O2 in every probe, with no
hangs. Oversized shifts give 0 (or the sign), `INT_MIN / -1` gives `INT_MIN`,
integer division by zero returns a value, unaligned access works, and `-fwrapv`
is honoured.

## Limits of this report

- The large suites ran only under GoldenGate's `iix`. The repros and 20
  benchmarks also ran in MAME 0.285 as bare-metal programs on ROM 03, before and
  after the fixes, with the same results as `iix` except for A7, which needs the
  Loader to show. A smaller check passed on
  ROM 01. Nothing was tried on a real IIgs.
- `scripts/smokeTest.sh` was not run. The repo's MAME scripts need GNU tools that
  macOS lacks (`timeout`, `mapfile`, `mktemp --suffix`).
- The growing heap (C6) was tested with `iix`'s Memory Manager only, not under
  GS/OS itself. The smoke test for it was updated but has not been run.
- C++ was not tested, nor were GS/OS desktop programs or multi-segment builds.
- Of the README's comparison with Calypsi, version 5.16 itself was not run, only
  5.19.
- The random programs contain no floating point or variable-length arrays, and
  inline asm only of its own (`asmfuzz.py`). Those are the areas where hand-written tests found most bugs, so
  expect more there. The A14 and A15 bugs were found late, so more of that kind
  at a lower rate would not be surprising.

## Reproducing

```bash
python3 tests/quality/runRepros.py
```

Other tools in the same folder: `suite.py torture|ieee|orca CONFIG WORKERS`,
`ops.py`, `lib.py SEED WORKERS`, `fuzz.py SEED COUNT CONFIGS WORKERS SIZE`,
`loopfuzz.py SEED COUNT CONFIGS WORKERS`, `scanfuzz.py` and `walkfuzz.py` (same arguments),
`asmfuzz.py SEED COUNT CONFIGS WORKERS`,
`reduce.py`,
`bench/bench.py CONFIGS WORKERS` (with `W65_BENCH=loops.c` and `W65_BSS=` for the
array loops), `bench/ops.py`, `bench/calypsi.py speed|coremark|size`
(needs Calypsi), and
`mame/compare.py rep|bench`, which repeats the repros or benchmarks in MAME.
CoreMark was built from `tests/coremark/coremark-src` with floating point off,
one file at a time; that script is not included. They need `iix` on the
path, and write to `/private/tmp/w65quality`. `suite.py` looks for the GCC and
ORCA tests in `~/src`; set `GCC_TORTURE` or `ORCA_TESTS` to override.
