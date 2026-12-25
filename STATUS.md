# llvm816 — Current Status

LLVM/Clang backend for the WDC 65816 (Apple IIgs), forked from
llvm-mos as a separate `W65816` target.

## What works

End-to-end C-to-binary toolchain that produces 65816 machine code
which runs correctly under MAME (apple2gs).

**Language coverage at -O2 (no extra flags):**

- All scalar arithmetic: i8 / i16 / i32 / i64 add, sub, mul, div, mod
  (signed and unsigned). Carry-chained multi-word ops via ADC/SBC pseudos
  + ASLA16 / shift libcalls.
- Comparisons and signed/unsigned widening (sext, zext, trunc) for all
  the above sizes.  Signed compare near INT_MIN handled via EOR-with-
  sign-bit transform.
- Pointer arithmetic, array indexing, struct field access, struct
  return-by-value (up to 8 bytes — Pair, Vec4, double).
- Pointer dereference (`*p`) lowers via `LDAptr / STAptr / STBptr`
  to `[$E0],Y` indirect-LONG with the bank byte at `$E2` forced to 0
  — DBR-independent, so `pha;plb` bank-switched callers don't corrupt
  data through callee local-pointer writes.  Const-int pointers
  (`*(volatile uint16 *)0x5000 = v` MMIO idiom) lower to `STAabs`
  (DBR-relative) so bank-2 writes still work.
- Bitfields, switch statements (verified up to ~12 cases + default),
  function pointers, function-pointer tables, indirect calls via
  `__jsl_indir` trampoline.
- Recursion: factorial, Fibonacci, depth-3 binary-tree
  insert/sum/min/max, simple recursive quicksort.
- Loops with goto / break / continue, nested loops, state machines.
- `<stdarg.h>` varargs with int / long / unsigned long long mixed args.
- Heap: `malloc` / `free` (libc.c first-fit allocator) — linked-list
  reverse with `cons` works; free-list coalesce verified.  Under GS/OS
  and GNO the heap is locked Memory Manager handles (`__heapInitMM`),
  another each time one fills up, and one to itself for a block over 32 KB;
  bare metal uses link816's window above BSS, stopped at the $C000 I/O
  page in banks $00/$01/$E0/$E1.  Running the heap out returns NULL
  (smoke: bare-metal exhaustion, GS/OS 26 KB BSS + 100 KB heap + NewHandle).
- `memcpy` / `memmove` / `memset` (libgcc.s): MVN / MVP block moves at
  7 cycles a byte (the old C byte loops were ~70 / ~100 / ~55), a 16-bit
  `[dp],y` loop below 34 bytes, runs split at every 64 KB bank boundary
  of source and destination, a per-call stub on the stack (interrupt- and
  thread-safe, any code bank), DBR and D preserved.  memset is a 16-bit
  store loop (5.9 cycles a byte).  Smoke: byte-exact model over every
  length class / bank crossing / overlap direction, DBR+D probe, and
  injected mid-MVN interrupts whose handler moves memory.
- Strings: hand-rolled `strlen`, `strcmp`, `strcpy`, `strchr`, atoi/itoa
  roundtrip.
- Soft-float (single): all four ops + comparisons, MAME-verified.
- Soft-double: add, sub, mul, div all return correct bit patterns
  bit-for-bit against gcc with round-to-nearest-even rounding,
  subnormals included (float too).  Compiles at -O2 throughout.  Long-
  running iterations may hit MAME's 1-second sim-time budget (test
  config issue, not a compiler bug).
- Inline assembly with `"a"`, `"x"`, `"y"`, `"r"` and `"m"` constraints and
  arbitrary opcode bytes (used for the `pha;plb` bank-switch idiom).
- C++ minimal: clang++ compiles a class with virtual + non-trivial
  ctor (vtable + RTTI omitted; no exceptions).
- printf with the same conversions as sprintf, below.
- sprintf / snprintf / vsprintf / vsnprintf with the same format
  coverage as printf (`%d %u %x %o %ld %lu %s %c %f %F %e %E %g %G
  %a %A %p %n %%` + flags `- + (space) # 0` + width + precision +
  length modifiers `hh h l ll j z t L`).  C99 truncation semantics
  for snprintf.  `%f %e %g` are exact at any precision, rounded half to
  even.  Hex-float `%a` / `%A` decodes IEEE-754 bits via
  4 u16 words (no i64 shifts), emits `0x1.{hex}p{signed-dec}` with
  glibc-style trailing-zero stripping when precision is unspecified;
  subnormals canonicalize as `0x0.{hex}p-1022`.  Inf/NaN parity
  across all FP conversions (`%f %F %g %G %e %E %a %A`).
- scanf family: `sscanf` / `vsscanf` parse a C string; `fscanf` /
  `vfscanf` read a FILE with the same code, one character at a time,
  and leave what they do not use for the next read.  `scanf` does so
  with stdin: the GNO console, the keyboard, or a file from `freopen`.
  Format directives: `%d %i %u %x %X %o %p %f %e %g %a %s %c %[...] %n
  %%`, with `*`, a field width and `hh h l z t j L`; not `ll`.  The
  floating ones use `strtod`, which takes 10 KB; `<stdio.h>` calls a
  version without them when the format is a literal with none of the
  letters `a e f g` in either case (C only, not C++).
- qsort + bsearch over arbitrary element size with a user `cmp`
  callback.
- Standard string/stdlib glue: strcat, strncat, strpbrk, strspn,
  strcspn, atol, llabs (kept in their own translation unit so
  vprintf's branch layout doesn't shift).
- `<math.h>`: fabs, floor, ceil, fmod, copysign, sqrt, pow,
  sin, cos, tan, exp, log, atan, atan2, asin, acos, sinh, cosh,
  tanh (and float variants).  Bit-twiddling for fabs/floor/ceil/
  copysign; sqrt bit by bit, exactly rounded; range-reduction + Taylor
  for sin/cos/exp/log/atan; identities for asin/acos/atan2/sinh/
  cosh/tanh.  Accuracy is in the ~1e-6 range — good enough for
  typical numeric work, far short of glibc-quality.  These are
  slow (each call is dozens to hundreds of soft-double libcalls)
  — pre-compute or cache when possible.  Exact on the bits (C99
  Annex F special values throughout): fmod and remainder (long
  division, any quotient), modf / modff, frexp / ldexp (subnormals,
  rounded subnormal results, no 16-bit exponent wrap), fpclassify /
  isnormal in the argument's own width (subnormals included).  hypot
  scales instead of overflowing; atan2 has every signed-zero /
  infinity case.  Smoke: tests/fpNan/genFpTables.py tables (special,
  Annex F, edge) compared bit for bit on MAME.
- `setjmp` / `longjmp` from libgcc.s.
- Static constructors via crt0's init_array walk.
- `<stdio.h>` file I/O with two backends:
  - **mfs** — `mfsRegister(path, buf, size, cap, writable)` stages a
    memory buffer as a named file.  Used by smoke tests that don't
    have a real disk.  Fully validated end-to-end.
  - **GS/OS** — `fopen` falls through to `gsosOpen` for any path not
    in the mfs table.  Routes through the GS/OS class-1 dispatcher
    via wrappers in `runtime/src/iigsGsos.s` (Open/Read/Write/Close/
    Flush/SetMark/GetMark/SetEOF/GetEOF).  stdio reads ahead 256 bytes in a
    file open only for reading, and keeps no buffer of writes;
    `fflush` (and `fflush(NULL)`) issues GS/OS Flush, so
    written data and the file's EOF reach the volume without fclose
    (smoke: write, fflush, stop MAME, read the file off the image;
    without fflush the file is empty).  The full stdio surface
    (`fread/fwrite/fseek/ftell/fclose/fgetc/fputc/fputs/fgets/ungetc/
    feof/ferror/clearerr/rewind/fprintf/vfprintf`) dispatches on
    backend.  link816 honors weak symbols so programs that don't use
    the GS/OS backend don't have to link `iigsGsos.o`.
  - **Validation status:** end to end under real GS/OS 6.0.2 via
    `runViaFinder.sh`: fopen / fread of an injected file (smoke "GS/OS
    fopen/fread", green since 2026-06-02 -- the old hang was crt0Gsos
    re-zeroing BSS over GS/OS state), fwrite + fflush onto the disk
    image (smoke "GS/OS fflush"), and a 26 KB-BSS program's file round
    trip.  `runViaFinder.sh --data /PATH=local_file` injects data files;
    `--save-data <file>` hands back the data disk after the run.
  - stdin/stdout/stderr route through `putchar` as before.
- `<wchar.h>`: wcslen / wcscmp / wcsncmp / wcscpy / wcsncpy /
  wcscat / wcschr / wcsrchr; mbtowc / wctomb / mbstowcs /
  wcstombs / mblen with the trivial 1:1 byte<->wide mapping
  (Latin-1).  wchar_t is 16-bit on this target.  Extended set:
  wmemcpy / wmemmove / wmemset / wmemcmp / wmemchr;
  wcstol / wcstoul / wcstoll / wcstoull / wcstod / wcstof;
  swprintf / vswprintf; wcsftime.  All delegate to the byte
  equivalents under the Latin-1 model.
- `<signal.h>`: in-process signal table.  signal() registers a
  handler; raise() invokes it.  Default actions: SIGABRT calls
  abort(), SIGINT/SIGTERM call exit(128+sig), others ignored.
- `<locale.h>`: setlocale always returns "C"; localeconv returns
  a fixed C-locale lconv struct.
- `<fenv.h>`: rounding mode + exception flag word tracked but
  no-op (softFloat / softDouble are fixed RNE; exceptions never
  raised).  Surface compiles cleanly for portable code.
- `<tgmath.h>`: C11 type-generic math via `_Generic`; selects
  `sqrtf` vs `sqrt` etc. based on argument type.
- `<stdatomic.h>`: C11 atomic surface, all ops lower to plain
  ops (single-core uniprocessor — no real synchronization
  needed).  `_Atomic T` is treated as plain `T`.
- `<threads.h>`: stubs.  `thrd_create` returns `thrd_error`;
  mutex/cond ops are no-ops; `call_once` and `tss_*` work since
  they're degenerate on a single-core target.
- `aligned_alloc` / `posix_memalign` / `aligned_free`: wrap
  malloc with an over-allocation + pointer-stash trick.  Match
  C11 contract — `aligned_alloc(N, M)` returns N-aligned, free
  with `aligned_free`.
- `<iso646.h>`: alternative operator spellings (`and`, `or`,
  `not`, etc.) — C95 compat header.
- `<stdalign.h>`: aliases `_Alignas` / `_Alignof` to `alignas` /
  `alignof`.
- `<stdnoreturn.h>`: aliases `_Noreturn` to `noreturn`.
- `<uchar.h>`: `char16_t` / `char32_t` typedefs + `mbrtoc16` /
  `c16rtomb` / `mbrtoc32` / `c32rtomb` conversion helpers.  In
  our Latin-1 model these are 1:1 byte copies (no UTF-8 decode).
- `<wctype.h>`: wide-char classification + case folding.
  Delegates to `<ctype.h>` for code-points 0..255; anything
  outside Latin-1 returns false / unchanged.
- `<complex.h>`: C99 complex-number surface — clang built-in
  `_Complex` lowers to soft-double under the hood.  Macros
  `complex` / `_Complex_I` / `I` / `CMPLX` / `CMPLXF` / `CMPLXL`
  plus inline `creal` / `cimag` / `conj` / `cproj` / `cabs` /
  `carg` and their `f` / `l` variants.  Transcendental complex
  routines (csin/ccos/cexp/etc.) intentionally not provided —
  they would each need a polynomial-expansion implementation
  with limited IIgs value.
- `<iigs/sound.h>`: thin convenience wrappers around the SoundManager
  toolset (`iigsBeep`, `iigsLoadDocSample`, `iigsPlayDocSample`,
  `iigsSoundStop`, `iigsSoundWait`, plus `iigsSoundProbeInit` /
  `iigsSoundProbeShutdown` for CLI-style demos that don't want the
  full `startdesk()` tool chain).  As of Phase 1.6 (2026-06-01) the
  `IigsSoundParmT` layout matches ORCA's authoritative
  `SoundParamBlock` exactly (18 bytes); the prior 6-byte struct was
  silently wrong.  Channel/genNum is now `FFStartSound`'s arg0, not a
  struct field.  Phase 2.4 (2026-06-01) landed `iigsLoadDocSample`
  (wraps `WriteRamBlock` for caller-RAM-to-DOC-RAM staging) - see
  `demos/helloSample.c` for an end-to-end sine-wave probe.
- `<iigs/eventLoop.h>`: callback-based TaskMaster event loop
  (`iigsEventLoop(callbacks)` + `iigsEventLoopQuit()`).  Dispatches
  close-box clicks, menu picks, key events, mouse clicks, idle.
  Saves the typical 30-line dispatch switch every desktop app
  otherwise carries.
- `<iigs/resource.h>`: typed-C facade over the IIgs Resource
  Manager — `resourceProbeInit()`, `iigsLoadResource(type, id)`,
  `iigsGetResourceSize(type, id)`, `resourceRuntimeEnabled()`.
  **Phase 3.4 STUB-ONLY landing:** the toolset surface compiles
  and links cleanly into any demo, but all three runtime entry
  points return `RES_ERR_BLOCKED` today because the live path
  (MMStartUp + TLStartUp + ResourceStartUp + OpenResourceFile-on-
  own-pathname) reaches the same blocking code as `fopen` on
  GS/OS 6.0.2 — that is Phase 1.1 of the gap-closure plan, still
  open.  Flip `IIGS_RESOURCE_RUNTIME_ENABLED=1` after Phase 1.1
  lands and the existing typed wrappers route through to the real
  toolbox.
  - **Bundler:** `tools/rsrcBundle/rsrcBundle.py` reads a flat dir
    of `TYPECODE_ID.bin` files (e.g. `8014_0001.bin` = rText id 1),
    builds `rResourceMap` + `rIndex` per Apple IIgs Toolbox Reference
    Vol 3, stitches with the OMF data fork, emits an AppleSingle
    blob (Phase 0.7 decision) plus an optional `--sidecar`
    `_ResourceFork.bin` for cadius ingestion (cadius v1.4.6's
    AppleSingle parser drops resource_fork entries; the sidecar is
    what `ADDFILE` actually picks up).
  - **Inspector:** `tools/rsrcBundle/dumpFork.py` decodes the
    rResourceMap header + rIndex table for diff/debug.  Supports
    both raw forks and AppleSingle blobs (`--applesingle`).
  - **Integration:** `demos/build.sh` runs `rsrcBundle` as a
    post-step when `demos/<name>.rsrc/` exists; output goes to
    `demos/<name>.apl` + `demos/<name>.apl_ResourceFork.bin`.
  - **Demo:** `demos/rsrcProbe.c` exercises the stub surface end
    to end + verifies the bundler post-step under MAME (markers at
    `$70..$73`).
- `<assert.h>`: adds C11 `static_assert` as a macro alias for
  the `_Static_assert` keyword.
- `<errno.h>`: full C standard error codes (EDOM, ERANGE,
  EILSEQ) plus common POSIX codes (EPERM..EPIPE, ENAMETOOLONG,
  ENOSYS, ENOTEMPTY, ELOOP).  `strerror` maps every defined
  code to a human-readable string.
- `<stdio.h>`: adds C standard buffer-control surface
  (`setvbuf` / `setbuf` as no-ops, `_IOFBF` / `_IOLBF` / `_IONBF`
  / `BUFSIZ`); `fgetpos` / `fsetpos` wrap `ftell` / `fseek`;
  `remove` and `rename` work on memory files and, for a path with
  a `/` or `:`, on disk; `tmpfile` / `tmpnam` use `/RAM5`;
  `freopen` works on files.
- C++ subset: classes, single inheritance, multiple inheritance
  (Drawable+Movable through one Sprite), virtual base diamond
  (A and B virtually derive Base; Diamond inherits from both
  with one shared Base subobject), virtual functions,
  polymorphism via base-class pointer arrays, virtual dtors,
  this-pointer adjustment for non-leftmost bases, vbase offset
  tables.  RTTI / `dynamic_cast` works (downcast, MI cross-cast,
  virtual-base sibling cast) via a minimal libcxxabi shim
  (`runtime/src/libcxxabi.c`) that provides `__dynamic_cast` +
  the three typeinfo class vtables (`__class_type_info`,
  `__si_class_type_info`, `__vmi_class_type_info`) + sized
  `operator delete` + `__cxa_pure_virtual`.
- C++ ABI: `operator new` / `operator new[]` / `operator delete[]`
  (sized + unsized variants, both `j` and `m` size-type manglings),
  `__cxa_atexit` + `__run_cxa_atexit` (each crt0 walks the registered
  dtor table in LIFO order after `main()` returns — global / static-
  local non-trivial dtors actually run before halt/QUIT),
  `__cxa_guard_acquire` / `__cxa_guard_release` / `__cxa_guard_abort`
  (Meyers-singleton gates), `__dso_handle` (single-DSO cookie).
  All in `runtime/src/libcxxabi.c`; libgcc.s carries a weak no-op
  `__run_cxa_atexit` so pure-C programs that don't link libcxxabi
  still resolve.  Global ctors with non-trivial bodies are picked up
  by `crt0Gno` / `crt0Gsos` / `crt0` walking `.init_array` via the
  bank-0-anchored `__indirTarget` slot at DP `$B8`.
- C++ containers via **vendored ETL** (MIT, header-only at
  `runtime/include/c++/etl/`): `etl::vector<T,N>`, `etl::string<N>`,
  `etl::map<K,V,N>`, `etl::optional`, `etl::array`, etc.  Fixed-capacity
  (no malloc).  Target profile at `runtime/include/c++/etl_profile.h`
  disables `ETL_NO_STL`, exceptions, atomics, `std::ostream`.
  `demos/etlProbe.cpp` is the worked example (vector + string in 6.3 KB
  text).
- C++ exceptions via `clang++ -fsjlj-exceptions`: throw, catch,
  catch-by-value, multiple catch handlers, exception destruction.
  `W65816SjLjFinalize` IR pass inserts the call-site dispatch and
  per-function catch table; `runtime/src/libcxxabiSjlj.c` provides
  the Itanium SJLJ surface (`_Unwind_SjLj_*`, `__cxa_throw`,
  `__cxa_begin_catch`, etc.) plus a no-op personality.

**Toolchain:**

- `clang` / `llc` produce W65816 assembly + ELF object files.
- `tools/link816` resolves cross-translation-unit refs, lays out
  text/rodata/bss, emits a flat binary the IIgs ROM can load.
  Auto-relocates bss above text+rodata when the default
  `--bss-base 0x2000` would overlap text, and skips past the
  IIgs IO window ($C000-$CFFF) if needed.  `--gc-sections`
  (default ON) drops unreachable functions: a minimal program
  with full runtime linked shrinks from ~43KB to ~1.5KB.
- `link816 --segment-cap N` packs `.text` greedily into multiple
  bank-aligned segments, capped at N bytes per segment.  Segment 1
  stays at `--text-base` in bank 0 (alongside rodata + bss + init);
  segments 2..M start at `--segment-bank-base` (default $040000)
  in successive banks.  `--manifest path.json` writes a JSON file
  listing each segment's image, base, and entry offset.
  Cross-bank `JSL` (IMM24 reloc) just works — patched at link
  time with the full 24-bit address.  Cross-bank IMM16 is
  permitted (uses DBR for bank — caller pins DBR to data's bank);
  cross-bank PCREL is rejected with a clear diagnostic.
  `scripts/runMultiSeg.sh` is a mini in-Lua loader for MAME that
  reads the manifest, places each segment's bytes, and runs from
  segment 1's entry — used by smoke to verify cross-bank JSL
  end-to-end (helper3 chain across 3 bank-aligned segments).
- `tools/omfEmit` produces OMF v2.1 files in three modes:
  (a) single-segment — `--input flat.bin --map flat.map --base
  ADDR --entry SYM`, KIND=0x0000 (CODE, dynamic), ORG=0 (loader
  picks bank); (b) multi-segment — `--manifest path.json` reads
  link816's manifest and emits one OMF segment per entry with
  KIND=0x8800 (STATIC|ABSBANK|CODE) + ORG=segment-base, asking
  the GS/OS Loader to place each at its declared bank-aligned
  address.  All intra-segment relocations were already patched by
  the linker, so no INTERSEG/RELOC opcodes are needed for v1
  static placement.  (c) `--stack-size N` (auto-enables
  `--expressload`) appends a `~Direct` DP/Stack segment
  (KIND=0x1012) of N bytes so apps can request a custom DP+stack
  allocation from GS/OS instead of the Loader's 4KB default.
  Validated end-to-end via `runViaFinder.sh` under real GS/OS
  6.0.2 — the slow Loader path silently rejects multi-segment
  OMFs, so `--stack-size` is gated behind ExpressLoad emission.
- `link816 --debug-out FILE` writes a DWARF sidecar with text/
  rodata/bss/init_array relocations applied to every `.debug_*`
  section, so `.debug_addr` / `.debug_line` PC values are final-
  image addresses.
- `llvm-mc --disassemble` / `llvm-objdump -d` decode W65816 object
  code, tracking the M (accumulator/memory) and X (index) width
  flags across a linear sweep: state is seeded to the C ABI default
  (M=16/X=16), updated as REP/SEP immediates are decoded, and used to
  pick the 1-byte vs 2-byte immediate form of the mode-sensitive
  LDA/LDX/.../CPY opcodes.  Best-effort linear heuristic only (it
  cannot see mode set across branches, by a caller's ABI convention,
  or through data-in-code, and there is no per-section reset), but it
  decodes clang codegen (M=16/X=16 invariant) and straight-line
  hand-written 8-bit-mode asm correctly — crt0.o and libc.o (23k
  insns) disassemble fully coherent.
- `runtime/build.sh` builds crt0, libc, soft-float, soft-double,
  libgcc into linkable objects.
- `scripts/smokeTest.sh` runs ~175 end-to-end checks at -O2:
  scalar ops, control flow, calling conventions, MAME execution
  regressions, link816 bss-base safety + weak-symbol resolution +
  heap_end-vs-heap_start sanity, iigs/toolbox.h compile + link,
  iigs/gsos.h compile + link, standalone runtime headers,
  AsmPrinter peepholes (STZ / PEA / PEI — single-STA, shared-
  LDA-multi-STA, DPF0-forwarding), malloc/free coalesce ordering,
  plus real-world coverage: Conway's Game of Life blinker
  (2D loop + neighbour bounds), binary search tree (recursive
  struct + malloc), function-pointer dispatch table (indirect
  JSL via `__jsl_indir`), memory-backed file I/O (mfsRegister +
  fopen/fread/fwrite/fseek/fprintf), C++ polymorphism (single
  inheritance), C++ multiple inheritance (Drawable+Movable),
  C++ virtual base diamond, C++ dynamic_cast (SI + MI cross-cast +
  virtual-base sibling cast through libcxxabi shim), SJLJ exception
  runtime end-to-end (libcxxabiSjlj.c throw/catch round-trip via
  setjmp/longjmp + catch-table walk), C++ -fsjlj-exceptions
  compile + link (the C++ frontend → backend path is execution-
  verified manually but skipped from MAME smoke due to a
  MAME-side flakiness — see "What's next"), GS/OS wrapper
  round-trip via stub dispatcher pre-loaded at $E100A8 (validates
  PHA + PEA 0 + JSL + post-call SP-fixup contract end-to-end),
  wchar / signal core APIs, hex dumper writing through fprintf,
  JSON tokenizer state machine, hash-table command shell (parser
  + dispatch + chained collisions over fprintf-to-mfs),
  scripts/bench.sh size-vs-Calypsi harness.  100% pass.

- **Speed and size against Calypsi**, measured 2026-12-24 with Calypsi 5.19 by
  `tests/quality/bench/calypsi.py` (`speed`, `coremark`, `size`).  Cycles are
  MAME's emulated time from the write of one marker to the next at 1.023 MHz,
  and repeat exactly from run to run.  They include the loop around the call,
  the same for both; the script checks that both
  compilers' programs give the same answers.  "24-bit" is our default against
  Calypsi's large code and data models; "16-bit" is
  `-mllvm -w65816-dbr-safe-ptrs` against its small ones.  Ratios are ours over
  Calypsi's; below 1 is faster.

| Benchmark | Ours, 24-bit | Calypsi, 24-bit | Ratio | Ours, 16-bit | Calypsi, 16-bit | Ratio | Published in May |
|---|---:|---:|---:|---:|---:|---:|---:|
| **CoreMark**, one iteration | 6,353,511 | 26,878,330 | **0.24×** | 6,699,392 | 22,424,706 | **0.30×** | – |
| dotProduct | 1,154 | 6,013 | **0.19×** | 1,094 | 5,672 | **0.19×** | 0.27× |
| bsearch | 428 | 2,616 | **0.16×** | 428 | 2,352 | **0.18×** | 0.29× |
| sumOfSquares | 6,474 | 16,376 | **0.40×** | 6,474 | 16,268 | **0.40×** | 0.42× |
| bubbleSort | 10,178 | 26,729 | **0.38×** | 9,938 | 11,582 | **0.86×** | 0.68× |
| strLen | 922 | 1,098 | **0.84×** | 814 | 893 | **0.91×** | 0.75× |
| djb2Hash | 1,672 | 2,409 | **0.69×** | 1,723 | 2,499 | **0.69×** | 0.77× |
| popcount | 1,163 | 1,762 | **0.66×** | 1,163 | 1,754 | **0.66×** | 0.78× |
| strcpy | 616 | 1,003 | **0.61×** | 1,039 | 1,201 | **0.86×** | 0.93× |
| memcmp | 663 | 464 | 1.43× | 663 | 663 | 1.00× | 0.95× |
| fib | 11,516 | 11,402 | 1.01× | 11,516 | 11,041 | 1.04× | 1.06× |
| **Geometric mean of these ten** | | | **0.53×** | | | **0.58×** | 0.62× |
| crc32 | 4,308 | 7,349 | **0.59×** | 4,156 | 7,736 | **0.54×** | – |
| globalArrSum | 2,669 | 3,431 | **0.78×** | 2,669 | 3,372 | **0.79×** | – |
| globalArrFill | 2,373 | 2,567 | **0.92×** | 2,373 | 2,561 | **0.93×** | – |
| globalArr8Sum | 2,129 | 3,130 | **0.68×** | 2,129 | 3,071 | **0.69×** | – |
| particles | 4,763 | 7,435 | **0.64×** | 4,763 | 9,728 | **0.49×** | – |
| dadd | 2,551 | 22,727 | **0.11×** | 2,551 | 21,902 | **0.12×** | – |
| dmul | 13,425 | 36,225 | **0.37×** | 13,425 | 35,183 | **0.38×** | – |
| ddiv | 45,104 | 59,642 | **0.76×** | 45,104 | 58,622 | **0.77×** | – |

  - **Published in May** is the earlier table (Calypsi 5.16, 16-bit pointers,
    `scripts/benchCyclesPrecise.sh` and `benchCyclesCalypsi.sh`).  Those
    scripts look at the clock once a video frame, 17,050 cycles, so a figure
    was a multiple of 17,050 over the number of calls: 85 for `strcpy`,
    called 200 times, and 1,705 for `bubbleSort` on Calypsi, called 10.
    Run again with 5.19 they give Calypsi the same figures for fib,
    dotProduct, bsearch, sumOfSquares and strcpy; memcmp, djb2Hash, popcount
    and strLen differ by up to 17%, and bubbleSort is 11,935 where
    17,050 was published.
  - `memcmp` with 24-bit pointers and `fib` are where Calypsi is level or
    ahead.  `strLen` had gone from May's 767 cycles to 2,182 with 16-bit
    pointers; see "string loops" under "What's next".
  - `bubbleSort` sorts an array that the first call already sorted, in both.
  - `mandelbrot` is not in the table: Calypsi 5.19 returns 125 where the right
    answer, ours and the host's, is 86.  It shifts a negative `long long`
    right by 16 wrongly: `-0xC0000000LL >> 16` gives `-0x6000`.  It took
    2,215,259 cycles here and 3,296,973 there.
  - Calypsi 5.19 never leaves `core_init_matrix` in CoreMark as it is
    distributed: a loop counter is kept in the direct-page word its 32-bit
    multiply destroys.  The counter is made `volatile` for both compilers; the
    loop is setup and not timed.  All of CoreMark's CRCs are right in both.

| Code and constants, bytes | Ours, 24-bit | Calypsi, 24-bit | Ratio | Ours, 16-bit | Calypsi, 16-bit | Ratio |
|---|---:|---:|---:|---:|---:|---:|
| CoreMark, 5 files, `-O2` | 19,859 | 13,326 | 1.49× | 19,816 | 10,626 | 1.86× |
| CoreMark, 5 files, `-Os` | 17,291 | 13,215 | 1.31× | 17,281 | 10,602 | 1.63× |
| Lua 5.1.5, 23 files, `-O2` | 184,904 | 123,870 | 1.49× | 186,678 | 92,500 | 2.02× |
| Lua 5.1.5, 23 files, `-Os` | 182,895 | 121,768 | 1.50× | 184,678 | 91,524 | 2.02× |
| `benchmarks/`, 19 files, `-O2` | 6,273 | 2,390 | 2.62× | 6,201 | 2,216 | 2.80× |
| `benchmarks/`, 19 files, `-Os` | 2,294 | 2,381 | 0.96× | 2,219 | 2,204 | 1.01× |

  - These are bytes of code and constants, with Calypsi's large code model
    throughout, since Lua is over a bank.  The figures given before, 0.93× for
    Lua and 0.73× for CoreMark, were for object files on disk; by that measure
    they are 0.77× and 0.60× now, but what they compare is mostly relocations
    and symbol tables.
  - Without `ldo.c`, on which Calypsi 5.19 stops with an internal error.

- **The entry `REP`.**  Every function starts with `REP #$30`, which Calypsi
  does without by keeping M and X at 16 bits everywhere.  Eliding it safely by
  default needs the per-region REP/SEP scheduling pass (design §3.3); a naive
  global elision risks the silent i16-immediate-in-M=1 miscompile documented
  in W65816FrameLowering.cpp.

  An opt-in `-mllvm -w65816-omit-entry-rep` flag (default off, hidden)
  drops the per-function entry `REP #$30` for whole-program builds that
  are known to maintain the M=16/X=16 invariant everywhere (crt0, all
  compiled code, and every hand-written asm / interrupt entry point --
  our runtime does; libgcc's `__mulhi3`/`__umulhisi3`/etc. already rely
  on it and carry no entry REP).  It has NO per-function safety net -- it
  trusts the invariant globally, so it is unsound if any linked code
  (including an interrupt handler) can enter a function in 8-bit mode.
  Use only for deliberate whole-program builds; the safe-by-default
  version remains the §3.3 dataflow pass above.

  It does not pay at present.  Whole programs, runtime and demo both built
  with the flag, linked `.bin` (2026-12-24):

  | demo        | base   | omit-rep | change |
  |-------------|-------:|---------:|-------:|
  | helloBeep   |  4,964 |    4,964 |     0  |
  | helloWindow |  6,836 |    6,876 |   +40  |
  | frame       |  9,898 |   10,086 |  +188  |
  | minicad     | 14,472 |   14,684 |  +212  |
  | reversi     | 17,318 |   17,562 |  +244  |
  | printfProbe | 21,250 |   22,678 | +1,428 |
  | **9 demos** | 94,366 |   96,510 | **+2.3%** |

  In May it saved 0.17%.  Why it now costs space has not been looked into.
  (The other three: helloText, orcaFrame, qdProbe.)

- `compare/` holds four side-by-side C tests with our asm and
  Calypsi's listing for static-size comparison: `sumSquares` (30
  instructions against 31), `evalAt` (345 against 254), `fib` (32
  against 19) and `mul16to32` (1 against 4).  `bash compare/regen.sh`
  recompiles each under both `clang --target=w65816 -O2 -S` and
  `cc65816 --speed -O 2 --64bit-doubles` and prints an
  ours/Calypsi instruction-count ratio.  See `compare/README.md`.

**Backend register allocation:**

- Greedy regalloc as default at -O1+; fast at -O0/optnone.  Greedy
  was previously blocked by an upstream LLVM `LiveRangeEdit::elimina-
  teDeadDef` assertion firing on KILL pseudos with non-dead implicit-
  def $a.  Fix landed in `tools/llvm-mos/llvm/lib/CodeGen/InlineSpil-
  ler.cpp`: when InlineSpiller converts a redundant STAfi to a KILL
  pseudo, mark BOTH explicit and implicit defs dead (the original loop
  only iterated `MI.defs()` = explicit-only, leaving the inherited
  implicit-def $a live).  Bench impact: popcount −19.4%, strcpy
  −18.9%, memcmp −8.6%, bsearch −9.2%.

- Pre-RA passes: `WidenAcc16` (Acc16→Wide16 promotion, lets
  greedy spread i16 pressure across A and 16 IMG slots);
  `TiedDefSpill` (handles tied-def-multi-use hazard);
  `ABridgeViaX` (bridges via X/Y when free).
- Post-RA passes: `SpillToX` (STA/LDA pairs → TAX/TXA bridges
  when X dead); `StackSlotCleanup` (deletes redundant adjacent
  spills); `NegYIndY` (rewrites negative-Y indirect-Y stack-rel
  ops to avoid the 24-bit-add bank-cross).
- Pre-emit: `BranchCleanup` (Bxx next ; BRA other → INV_Bxx other,
  dead conditionals, branches to the next block; branch LENGTHS are
  the assembler's relaxation: BRA → BRL, Bxx → INV_Bxx +3 ; BRL);
  `SepRepCleanup` (coalesces adjacent SEP/REP toggles, plus a
  cross-mode-neutral coalesce that drops REP/SEP pairs sandwiching
  X-flag-only ops, branches, transfers — saves 4B / 12cyc per
  collapse).  AsmPrinter LDAi8imm peephole walks past mode-neutral
  MIs to fuse the closing REP into a following SEP.
- Imaginary registers IMG0..IMG15 backed by DP $C0..$CE +
  $D0..$DE — gives greedy 17 effective i16 carriers (A + 16 IMG)
  before stack spills kick in.

**ABI:**

- arg0 in A; arg1 in X for i32-first-arg signatures; rest pushed RTL
  on the system stack with PHA.  Caller deallocates via `tsc;clc;adc
  #N;tcs` or `PLY*N/2`.
- Return: i8/i16 in A; i32 in A:X; i64 in A:X:Y plus DP[$F0..$F1] for
  the highest 16 bits.
- Frame is empty-descending (S points to next-free); offsets account
  for the +1 skew vs LLVM's full-descending model.

**IIgs toolbox:**

- `iigs/toolbox.h` — autogenerated wrappers for all ~1300 IIgs
  toolbox routines across 35 tool sets (Tool Locator, Memory
  Manager, Misc Tools, QuickDraw II / Aux, Event Manager,
  Sound Manager, Apple Desktop Bus, SANE, Integer Math, Text
  Tools, Window Manager, Menu Manager, Control Manager,
  LineEdit, Dialog Manager, Scrap Manager, Standard File,
  Note Synth/Sequencer, Font Manager, List Manager, ACE,
  Resource Manager, MIDI, Video Overlay, TextEdit, Media
  Control, Print Manager, Scheduler, Desk Manager, …).  Names
  match Apple's IIgs Toolbox Reference exactly (TLStartUp,
  MMStartUp, NewWindow, SysBeep, …).  495 simple wrappers
  (zero/single-arg, i16-or-void return) inline in the header;
  896 multi-arg ones live in `runtime/src/iigsToolbox.s`.
  Generated by `scripts/genToolbox.py` from Dave Lyons'
  NiftyList database (`tools/nlist/NList.Data.txt`,
  re-runnable when the catalogue updates).

## What's next

Work is now optimization-focused; the toolchain is feature-complete
for the common-case C / minimal-C++ workload.  Priority is speed
(cycle counts), not size.

**Recently landed (2026-12-24, string loops):**

strLen 1624 -> 922 cycles, strcpy 930 -> 616 (Calypsi 5.19: 1098, 1003); with
16-bit pointers strLen 2182 -> 814.  CoreMark -0.3%, the string benchmark
21039 -> 17974; quicksort and the rest of the 20 benchmarks as before, to
within 0.1%.  Fuzzer: tests/quality/walkfuzz.py.

- **Walks step Y** (W65816FarPtrStageReuse::indexWalk; kill switch
  W65816_DISABLE_INDEX_WALKS).  A one-block loop that steps the pointers it
  reads and writes through leaves them still and steps their common offset:
  `lda [p],y ; iny ; bne + ; inc p+2 ; + and #255 ; bne`.  [dp],Y carries into
  the bank, so p's bank steps when Y comes round to 0 and a walk may have any
  length.  A pointer read after the loop gets Y added there.  Tests
  walk-index.ll, repro 42.
- **No counter beside a walking pointer** (UnLSR::dropCounters;
  W65816_DISABLE_DROP_COUNTERS).  LSR turns `p - s` after the loop into a
  counter in it; it is a subtraction again.
- The same late pass now names a value it cannot place when a transfer copies
  it, so `tax ; ... ; txa` around code that leaves A alone goes.

**Recently landed (2026-12-23, quicksort):**

Quicksort 619386 -> 474394 cycles at -O2 (ORCA/C 481259), sieve and bubble
sort -7%, CoreMark 6486866 -> 6369562, none of the 20 benchmarks slower.
Fuzzer for the shape: tests/quality/scanfuzz.py.

- **Carried pointers** (W65816CarryPointer, before LSR; kill switch
  W65816_DISABLE_CARRY_POINTER).  LSR walks a pointer in `while (v[i] < p)
  i++;` but starts it afresh from i each time round the outer loop.  When i
  goes round both loops through PHIs and non-wrapping constant steps only,
  &v[i] gets PHIs of its own beside i's.  Test carry-pointer.ll.
- **Homes for loop nests** (promoteLoopLocal; W65816_DISABLE_NEST_HOMES).  A
  call-free loop around other loops takes IMG0..7 homes too, before the loops
  in it, by block frequency.  Test loop-nest-homes.ll.
- **Late I32IncFold**: `lda hi ; adc #0 / #-1 ; sta hi` after any 16-bit step
  of the low word is a bcc / bcs over an inc / dec.  Test
  pointer-step-carry.ll.
- **FarPtrStageReuse** drops `cmp #0` after EORVS and the bounce through X of
  a value that is compared and also kept.
- The high half of `sext(i16) << n` is the sign fill shifted, with nothing
  ORed in from the low half.  Test sext-shift-high.ll.

**Recently landed (2026-12-23, array loops):**

Sieve 1193580 -> 512578 cycles, masked blit 132635 -> 102729, 24 array-loop
shapes (tests/quality/bench/loops.c) -11% on average, none of the 20
benchmarks slower, CoreMark -0.05%, Lua's code size level.  The fuzzing done for it found two
older miscompiles, both fixed: NarrowI32Mul left the loop test CounterFold
puts on a stepped i32 counter undef (narrow-iv-stepped-use.ll), and the
IMG8..15 homes were swapped back after the frame was gone in functions that
return in Y too, i64 and double (callee-saved-homes.ll, walk64).

A compare of vectors has one result per element (getSetCCResultType; the
default is for scalars only).  Signed vector division by powers of two that
include 1 returned the dividend (vector-setcc-type.ll).

link816 honors section alignment (sh_addralign) for text, data, bss and far
data; .init_array stays packed because crt0 calls every word of it.  Sections
are written at the offset the layout gave them: with pinned and ordinary text
in one segment the old object-order write disagreed with the symbols.

- **16-bit array offsets for LSR** (W65816ShortIndex, SHORT_INDEX).  An
  address is 32 bits to LSR, so `flags[k]` became a far-pointer IV beside
  the loop's own i16 counter; no cost weighting helps, as the formula with
  the i16 register does not exist.  Ahead of LSR the address of an access to
  a sized global under 64 KB is rewritten to `gep @g, ext(i16 offset)`, the
  i16 hidden behind an llvm.expect that SCEV does not see through; the
  llvm.expects go right after LSR.  Offsets a constant apart share the least
  one, and those of 2x/4x elements share it shifted.  Test short-index.ll.
- **UnLSR**: outer-loop IVs LSR adds for an inner loop's start and step go
  where the body computes the same SCEV (REUSE_VALUES); pointer IVs of one
  step share a Y index (SHARE_INDEX), only if their starts are not arguments
  or the loop has calls: see "Y-indexed pointer loops" below for why;
  `n == i` exit tests are put the other way round, where CounterFold and
  selection expect them.
- **CounterFold** takes a bound on the turns from the size of a global
  that every turn accesses, so an i32 counter ends on 16 bits.

**Recently landed (2026-10-06, what round 5 left):**

CoreMark 20583 -> 20449 ticks (-0.65%, CRCs validated); Space Taxi's
synced attract segment 753 -> 757 presents (+0.5%; 753 re-measured on
the old compiler, round 5 had 751); corpus .text 753388 -> 747351 bytes
(-0.80%, 201 TUs, sources frozen for the A/B); UBER 51/51 hashes, no
row slower (jlDrawCircle r=16 +7%, jlDrawPixel +1.4%, jlSamplePixel
+1.2%; jlStagePresent full read 849 -> 846 with the same 226 iterations
in 16 frames, i.e. the millisecond window).  FileCheck 71/71, smoke
217/217, Lua OK, every JoeyLib IIgs gate (golden, iigs-verify, visual,
tilebank, input, audio, serial, save, loss, disk).

- **Branch lengths are the assembler's.**  Branch fixups are now
  PC-relative (`MCFixup` PCRel), so the assembler resolves a branch to
  a label in its own section itself -- before, EVERY branch went to
  link816 as an R_PCREL8/16 relocation, and BRA's relaxation compared
  the target's offset in the section (not the displacement) with 127:
  any BRA past a function's first 128 bytes became a BRL (46 of
  joeyDraw.s's 59 source BRAs were BRLs).  W65816AsmBackend now
  relaxes a BRA to BRL and a conditional Bxx to `INV_Bxx +3 ; BRL`
  (BEQ_Long .. BVC_Long, isCodeGenOnly, 5 bytes) only when the final
  displacement needs it, layout iterating to a fixed point.  The pre-
  emit BranchExpand pass, which lengthened conditionals from size
  estimates taken before StackRelToImg / FarPtrStageReuse still moved
  code (90-byte margin), is now W65816BranchCleanup (its fall-through
  inversion, dead-conditional and branch-to-next steps); in the old
  output 2649 of 8250 BRLs and 1380 of 5621 `Bxx +3 ; BRL` pairs could
  have been short.  Hand asm keeps every byte except the bogus BRLs
  (now BRA) and PER/branches it resolved through link816 (now in the
  assembler, same targets: checked branch by branch over JoeyLib's and
  the runtime's .s).  An unresolved target (another section, a global
  symbol) stays short; link816 range-checks it as before.  Test
  branch-relax.ll (120-byte Bxx stays short, 130-byte relaxes, a late
  BRA stays BRA; fails on the old compiler).
- **promoteLoopLocal's address-taken test deleted.**  It looked for
  ADDframe, which PEI has expanded by then, so it never fired -- and it
  is unnecessary: a stack-relative access only names an i16 frame
  index (spill slot, named stack argument, backend slot; addr_fi),
  while an alloca, the va_list area and anything IR can point at is an
  i32 frame index reached through [$E0],y, so no pointer reaches a
  loop home.  Checked over the corpus: 243 loops take homes, 116 of
  them in functions that take a stack address; all 1449 LEAs in those
  functions land in an alloca or the va_list area, no home in either.
  Matching the real shape (takesStackAddr) and forcing copy-outs would
  have dropped 34 of the 243 promotions.  FarPtrStageReuse's ADDframe
  checks were dead the same way and went too.  Test
  loop-homes-addr-taken.ll.
- **Y-indexed pointer loops: measured, rejected.**  A post-LSR IR pass
  rewrote a loop's same-stride pointer walks onto one 16-bit offset
  (`base + zext(off + K)`, peelPtr32Index's Y form) when SCEV bounded
  the trip count: CoreMark 20449 -> 20416 (-0.16%), corpus +754
  instructions.  The bases lose the DP pairs LSR's pointer PHIs got
  (a loop-invariant argument is rematerialized from its stack slot and
  staged into $E0/$E2 per access), and the offset lives in a DP word
  (`lda off ; tay` per access, `lda off ; clc ; adc #K ; tay` per
  constant offset), so unrolled bodies got worse.  It would pay with
  the offset kept in Y across the loop (an Idx16 class + INY for the
  step, no other Y use in the body) and loop-local homes for argument
  pairs in call-free functions; versioning was not attempted.

**Recently landed (2026-10-05, speed pass 2):**

CoreMark 21800 -> 20583 ticks (-5.6%, CRCs match); Space Taxi's synced
attract segment 699 -> 751 presents (+7.4%, stRenderFrame -21% of its
cycles); UBER 51/51 hashes, input and sample-pixel rows +21..27%,
sprite draw/save +5..7%, no row slower (two readings 0.3-0.4% lower are
window quantization: traced, their per-iteration cycles went down);
corpus .text 765695 -> 741321 bytes (-3.2%).  Each item below has a
W65816_DISABLE_* switch.

- **Global arrays are `lda G+K,x` / `sta G+K,x`** (DBR-relative abs,X;
  i32 halves off one X) when the access is based on a sized global:
  the index is lowered to 16 bits, K stays in the operand only for an
  index known non-negative (GLOBAL_INDEX; global-index-abs.ll;
  globalArrFill/Sum 6308/6479 -> 2387 cycles).
- **Multiplies**: a product known to fit 16 bits is a 16-bit multiply
  (`sim->spr[idx]`'s u8 x 6-byte record no longer calls __umulhisi3),
  and an i32 times a two-signed-digit constant (6, 10, 12, 24, ...) is
  shifts and an add (MUL_SHIFT_ADD); NarrowI32Mul does the same for
  products it proves narrow across blocks (NARROW_PRODUCT; CoreMark's
  bitextract -> __mulhi3, -0.34% cycles).
- **Light calls**: libgcc.s helpers and memcpy/memmove/memset are
  JSLlight (clobber A, X, Y, $F0 only), so values stay in IMG0..7
  across them; loop homes take loops that call them, and run in
  functions with more than 16 hot slots too (LIGHT_CALLS,
  LOOP_HOMES_HOT).
- **isLegalAddressingMode**: no negative or scaled offsets, so LSR
  stops building `adc #0xff..` pointer math (ADDR_MODES).
- **i8 constants** load as a 16-bit `lda #imm` (I8_IMM16).
- **IMG8..15 homes for far pointers across calls** (StackRelToImg,
  after the loop homes): the entry swaps each slot with a free $C0..$CE
  word, every return swaps back, FarPtrStageReuse addresses the
  pointer in place.  Taken only where it pays on every path (cheapest
  path, loops once) or twice over by block frequency and a quarter on
  every path (CALLEE_SAVED_HOMES).
- **Miscompiles fixed**: a spill's STAfi kept the opcode's implicit
  def of A, so MachineCopyPropagation deleted a live `$a = COPY` before
  it (spill-stafi-no-a-def.mir); a longjmp skips the returns that give
  callers their IMG8..15 words back -- a returns-twice call now
  clobbers IMG8..15, so the setjmp function keeps all eight for its
  caller (setjmp-img-clobber.ll, tests/regress/setjmpImgSave.c in smoke).
- Rejected: coalescing heuristics (+5.9K..+16.8K instructions, CoreMark
  +2.5..3.2%), region split off for single-register classes (+293
  instructions), SimplifyCFG sink-common off (a new greedy fallback),
  a wider addressing mode (sprite restore -1.1%), IMG8..15 homes
  unconditionally (12 UBER rows down, audio tick -18%) or by expected
  saving alone (spriteMasks, hookPerTickHigh, computeCollisions
  +11..102%), per-loop swaps (+3.2K instructions, +1 present).
  Left: Y-indexed versioned pointer loops; short branches where BRL
  pairs sit today (~0.3% of Space Taxi, ~0.5% of CoreMark; link816
  would have to relax them); CoreMark spends ~14% in multiply helpers.

**Recently landed (2026-10-04, speed pass):**

CoreMark 29450 -> 21800 ticks (-26% time, CRCs match); Space Taxi's
synced attract segment 575 -> 697 presents (+21%); every timed JoeyLib
UBER op at or above the old compiler (51/51 hashes, sprite draws +19..25%,
input +7..14%); corpus .text 935424 -> 764879 bytes (-18%).

- **Far pointer offsets and indexes ride in Y**: an i32 load/store's
  second half peels its constant offset into `ldy #` like the first
  (constants already lowered to REG_SEQUENCE included); a zero-extended
  16-bit index whose known bits keep it in the bank goes into Y for
  `[dp],y` instead of a 32-bit add (LD/ST/STB_PTR_IDX).
- **Frame slots ordered by access density** (orderFrameObjects, loop
  depth weighted): hot slots sit near SP, so frames past 200 bytes
  reach them `,s` instead of through $F6 (big-frame probe -3.2%).
- **StackSlotCleanup**: a slot that only forwards an IMG value is read
  from the IMG (LDAimg); stores to slots nothing reads are erased and
  the slots leave the frame (the AGI interpreter's vmStepCore frame
  940 -> 216 bytes, agiVm .text -51%).
- **Spills and reloads**: a virtual Wide32 spills/reloads both halves
  by sub-register (it moved the low half only); reloads keep A when it
  is read after them (aLiveFrom, which follows successors and reads a
  return's uses); the far ($F6) IMG reload stored its value; the wrap
  walk counts non-A STAfi as N/Z corrupters.
- **Miscompile fixed: StackRelToImg's `inc dp` fold** took a tied op
  after the store (`and #0x1ff` reading the incremented A) for a write
  of A, so `head = (head + 1) & 511` masked the byte just copied instead:
  JoeyLib's IIgs serial read never caught up with the ring's tail
  (verify-iigs-serial-loss hung).  Latent; this pass's new code shape
  exposed it.  Phase 11's STZ peephole had the same scan order
  (dp-inc-fold-tied-use.ll).
- **W65816SplitLoopExits** (IR): a critical loop exit into PHIs gets its
  own block unless the value leaving is the one the loop carries
  (core_list_find -27%).
- **SinkLoopInc** sees through a short single-predecessor chain;
  **NarrowI32Mul** sends sext16 x sext16 to the new `__mulhisi3`.
- **libgcc multiplies and 16-bit divides**: 8x8 quarter squares (table
  indexed by Y and X), eight shift-right steps when one operand is below
  256, sixteen otherwise (a 16-bit multiplier was ~730 cycles, now ~255);
  one 16-bit divide core keeps the remainder in A and starts a dividend
  below 256 eight steps in.  `tests/regress/genMulDiv.py` (smoke) checks
  every helper across operand size classes.
- **Stack releases by cost** (W65816Helpers::emitStackRelease, a cycle
  worth two bytes): call cleanups and epilogues pick N/2 PLY,
  TSC/CLC/ADC/TCS (A free: void calls, void returns) or TAY ... TYA; the
  prologue drops TAY/TYA when no argument comes in A.  It pulled up to
  seven PLYs (35 cycles) after a call.
- **W65816ReturnPopMerge** (pre-emit): the releases on a path into a
  return (last call's cleanup, epilogue, often behind a BRA to a shared
  return block) become one, with a return of its own (jlDrawPixel's call
  path 28 -> 9 cycles of release).
- **W65816CommuteReload** (pre-emit, last): `sta s ; lda x ; ora s`
  (ORA/AND/EOR/ADC) is `sta s ; ora x` -- every far pointer null test.
- Rejected: Sched::Source (greedy allocation fails in 7 corpus TUs,
  +982 instructions where it succeeds).  Left: DP homes for loops that
  call (Space Taxi's render loops call pasteCell per cell; `,s`
  accesses are 24% of its cycles), Y-indexed versioned pointer loops.

**Recently landed (2026-10-04):**

- **Float/double compares against constants are integer tests** --
  `combineFPSetCCConst` (W65816ISelLowering) rewrites what InstCombine
  makes of sign-bit and magnitude tests (`x ==/!= 0.0`, `x </> 0.0`,
  `fabs(x) < c`, `isnan`, `x == x`) into exact integer compares,
  NaN / signed-zero / subnormal correct; each used to be a soft-float
  libcall (float `== 0` 1347 -> 716 cycles, double `fabs(x) < 2.5`
  1833 -> 835).  i64 SETCC/BR_CC/SELECT_CC lower as one four-word
  CMP/SBC chain (the old lowering got 63 i64 predicates wrong).
- **W65816SinkLoopInc** (pre-RA): a loop's pointer/counter step moves
  below the last use of the old value, so the pointer is bumped in place
  and the back-edge copy goes (sumPtr -31%, copy16 -20.5%, strcpy -20%).
  Loop-local far-pointer DP homes now also cover loops whose exits are
  shared or carry live A / flags (copy-then-call loops -26..-34%).
- **SpillToX bridges merged spill slots** dead after the reload
  (two-loop probe -14.8%); X live-out and a PHP inside the window are
  now checked.
- **Address of a weak function** takes the program bank ($BE) when the
  function is linked and null when not (it was bank 0, so a call
  through it crashed under GS/OS).
- **Four older miscompiles fixed**: StackRelToImg promoted incoming
  stack arguments of small PHA-frame functions (libc `ungetc`, so scanf
  pushback), and its `lda n,s ; pha ; lda n,s` elision deleted callee-
  save restores (wmemcpy, rename, fminf, 11 Lua functions returned with
  $C0 clobbered); StackSlotCleanup's wrap walk took byte stores as flag
  definers (5th miss of that class); LowerWide32's never-reached
  LDAptr32S rewrite was removed.
- Runtime: exact `math.c` edge cases, MVN `memcpy`/`memmove`/`memset`,
  `fflush` -> GS/OS Flush, bare-metal heap stops at the I/O page (see
  "What works").  CoreMark +2.3% over 2026-09-29, .text -1.0% across
  the corpus.  Left: Y-indexed versioned pointer loops, DP homes for
  non-innermost loops and $F6 frames (the largest remaining staging
  pools: snprintf, Space Taxi's render and sim), homes across calls
  (measured break-even).

**Recently landed (2026-07-03):**

- **StackSlotCleanup flag-wrap correctness fix** — a conditional branch
  reads its flags from a real `CMP` (`Defs=[P]`); the pure-logic ops
  `AND`/`ORA`/`EOR` set N/Z but are not modeled `Defs=[P]`.  When the
  scheduler placed one (a loop-invariant `x ^ 0x8000` signed-compare
  bias) between a loop-guard `CMP` and its branch, `W65816StackSlotClean`
  `up`'s PHP/PLP flag-preservation wrap failed to bracket it — its
  corruptor set omitted those opcodes — so the branch saw the `eor`'s Z
  instead of the `CMP`'s.  A zero-trip loop's guard then *entered* the
  loop and spun ~65536 iterations reading out of bounds (a hang / garbage
  return).  Reported by the external SNES user as a follow-up to the
  `caeb78e` SepRepCleanup fix — same *class* (a flag-affecting op the
  wrap missed) but a different, sibling pass.  Fix: add `AND`/`ORA`/`EOR`
  (immediate + absolute forms) to the corruptor set; the `*fi`/`ADC`/
  `SBC` forms do model `Defs=[P]` and are correctly excluded.  Scheduling-
  independent regression `tests/regress/flagWrapLoopGuard.mir` (a
  `-run-pass=w65816-stack-slot-cleanup` unit test) in the smoke suite;
  full suite green.  A separate `-Oz`-only greedy register-allocator
  crash on the same function (1-register `Acc16` recoloring deadlock) was
  a known limitation; patches 0010 and 0011 cured the known causes of that
  error.  See `feedback_stackslotcleanup_flagwrap.md`.

- **`-O0` i8-store-through-pointer wrap made atomic** — an `unsigned
  char` value carried across a call and packed via `<< 16` returned
  garbage at `-O0` only (same external SNES reporter).  Root cause: the
  byte store's `SEP #$20 ; sta [dp],y ; REP #$20` wrap was emitted as
  three separate pre-RA instructions, so the `-O0` fast register
  allocator (which reloads before every use) could insert a 16-bit
  reload *inside* the `M=8` window — loading only the low byte of a
  16-bit pointer and corrupting the deref.  Fix: emit a single atomic
  pseudo (`STB_DPIndLongY` for `[dp],Y`; `STA8fi_indY` for the Layer-2
  `(d,S),Y` form) that stays opaque to register allocation and expands
  to real `SEP/STA/REP` MIs post-RA (via `expandPostRAPseudo` /
  `eliminateFrameIndex`), mirroring the already-safe frame-index
  `STA8fi`.  New `-O0` regression `tests/regress/byteStoreO0.c` in the
  smoke suite; full suite green.  See `feedback_o0_byte_store_wrap.md`.

**Recently landed (2026-07-02):**

- **SepRepCleanup PHI-copy-hoist correctness fix** — the hoist's
  gap conflict check treated only `LDA_StackRel` as a slot read, so
  it could sink a `STA slot` above an `AND/ORA/EOR/ADC/SBC/CMP_
  StackRel` read of that slot.  This silently miscompiled a
  shared-condition select at every optimized -O level (`best`
  clobbered with the select's true value), reported by an external
  user building this toolchain to target the **SNES** (the 5A22 is a
  WDC 65816).  One-site fix in `W65816SepRepCleanup.cpp`; new
  regression test `tests/regress/boolSelectHoist.c` in the smoke
  suite; full suite green.  A separate `-O0`-only miscompile of a
  `char` value carried across a call + `<<16` pack was found to be
  pre-existing (fixed the next day — see the 2026-07-03 entry above).
  See `feedback_boolselect_ssc_miscompile.md`.

**Recently landed (2026-05-25):**

- **Layer 1 ptr32 deref-fold (always on)** — Constant offset on a
  ptr32 deref folds into the `[dp],Y` Y register instead of a CLC/ADC
  carry-chain pre-add, for both stores (ST_PTR_OFF / STB_PTR_OFF) and
  loads (LD_PTR_OFF).  Plus consecutive-deref CSE that shares the
  `$E0/$E2` staging across `s->a`, `s->b`, ... accesses with the same
  base.  Always on; saves ~3 instructions per struct-field access.
  See `feedback_ptr32_deref_fold_layer1_landed.md`.

- **Layer 2 ptr32 deref via `(d,S),Y` (opt-in)** —
  `-mllvm -w65816-dbr-safe-ptrs` switches ptr32 derefs to the
  one-instruction `lda (d,S),Y` (opcode 0xB3) at the cost of reading
  only 16 bits of pointer.  Bank byte is implicit DBR.  Correct only
  for code that touches memory inside DBR's bank — typical for
  malloc/globals/BSS-only programs (Lua, Picol).  When it landed Lua
  5.1.5 shrank 20.6%.  Default 24-bit pointers have caught up since:
  with the flag Lua is now 1% larger and CoreMark 5% slower.  Default
  off; per-TU opt-in.  See `feedback_ptr32_layer2_landed.md` and
  `docs/USAGE.md` for the safety rules.

- **Inline-threshold lowered target-wide to 50** (was LLVM default
  225).  LLVM's default is tuned for desktop ISAs where call overhead
  is high relative to inlined-body byte cost.  On W65816, `jsl` is
  cheap (4 bytes / ~8 cycles) but inlined ptr32 derefs are expensive
  even with Layer 2 — the tradeoff inverts.  At 225, Lua's
  `index2adr` (41 callers in lapi.c) and CoreMark's `matrix_test`
  helpers got copied everywhere.  At 50, neither does, and the cycle
  benchmark suite is unchanged.  (The size ratios against Calypsi first given
  here were for object files, not code; see the table above.)  The
  STA_DP / LDA_DP form pickup landed (W65816AsmPrinter now emits
  the 2-byte DP form for constant addresses in `$00..$FF`, saving
  ~1 byte per applicable op).  Override per-TU with
  `-mllvm -inline-threshold=N`.  See
  `feedback_lapi_inline_threshold.md` and
  `feedback_coremark_matrix_test_regression.md`.

- **CoreMark 1.0 ported** (`tests/coremark/`).  EEMBC's standard
  embedded benchmark, ~2K LOC.  Exercises linked-list traversal,
  matrix multiply, formal state machine, CRC — patterns Lua doesn't
  hit.  See
  `tests/coremark/README.md` and `feedback_coremark_landed.md`.

**Speed work, May 2026** (dated notes; the figures are those of the day):

- **ptr32 pointer-increment overhead** (partially addressed).  The
  `i32 += 1` post-PEI peephole (`W65816I32IncFold`) detects the
  6-instruction LDA/ADCi16imm 1/STA/LDA/ADCEi16imm 0/STA pattern and
  rewrites to LDA/INA/STA/INC_HI_IF_CARRY (with private-label BNE
  expansion in AsmPrinter).  Saves ~13 cyc per increment on the
  no-carry common path.  memcmp 1330 → 1194 (−10.2%), strcpy 3325 →
  3154 (−5.1%).  Now also tolerates intervening TAX/TXA pseudo-saves
  in the matcher (regalloc inserts them around STAfi's conservative
  `Defs=[A]`); LSR-introduced i32 PHIs like `lsr.iv9 += 1` now match.
  LSR's `*p++ → base+offset` rewrite: tried `-disable-lsr` and an
  `isLSRCostLess` override, both regressed dotProduct; for global arrays
  see W65816ShortIndex (2026-12-23).

- **W65816StackSlotMerge — value-equivalent stack slot coalesce**
  (2026-05-13).  Pre-emit pass that merges PHI src/dst stack-slot
  pairs which LLVM's StackSlotColoring can't see (they're
  simultaneously live but hold the same value).  Detects the
  canonical loop-body `LDA X ; STA Y` PHI-copy in a self-looped
  MBB, verifies value equivalence via bidirectional twin-pairing
  (Case 1: same A in same MBB / Case 2: PHI-copy reload pattern /
  Case 3: matching `LDA #const` init in different MBBs), and
  renames slot X→Y function-wide.  Runs AFTER SepRepCleanup so the
  PHI copies are out of their PHP/PLP wraps and offsets are stable.
  **A-define detection is opcode-based, not operand-based** —
  LDA_DP / LDA_Abs / LDA_Long etc. omit the `implicit-def $a`
  annotation in tablegen but semantically write A; the
  `semanticallyDefsA` helper falls back to an opcode whitelist.
  sumSquares static: 65 → 61 inst (1.97x — under 2x Calypsi for
  the first time).  sumOfSquares cyc/call: 18755 → 17391
  (**−7.3%**).  strcpy: 2558 → 2387 (−6.7%).  See
  W65816StackSlotMerge.cpp.

- **LSR-widened i32 IV narrowing** (`W65816NarrowI32Mul` Phase 2,
  2026-05-13).  After rewriting `mul i32 X, Y` to a `__umulhisi3`
  call, scan for i32 PHIs whose only uses are (a) the truncs the
  rewrite emitted and (b) a single self-feeding `add %P, const`.
  When SCEV bounds the PHI to u16, build an i16 PHI + i16 add in
  place, replace truncs, and erase the i32 chain.  Care needed
  to break the PN ↔ Incr use-cycle before erasing.  sumSquares
  frame: 14B → 12B; loop-internal `i++` shrinks from 7→3 inst.

- **PHI-hoist accepts LDA_Imm16 / LDAi16imm** (2026-05-13).
  Init blocks contain `lda #const ; sta slot,s` pairs wrapped in
  PHP/PLP around the pre-loop CMP — same shape as a PHI-copy
  wrap but with an immediate load instead of a memory load.
  Matcher extended to accept both the MC opcode (`LDA_Imm16`) and
  the surviving pseudo (`LDAi16imm`), with an added **$a-live-out
  guard**: if any successor MBB has $a in its live-in set, bail —
  the LDA's A-value is a fall-through register-PHI consumed by
  the successor's first STA, and hoisting clobbers it.  Caught
  by `sumTable` where `lda #0 ; sta 0x9,s` (wrap+trailing) ALSO
  supplied A=0 to `bb.2`'s `sta 0x1,s`.

- **16x16→32 multiply via `__umulhisi3` + `W65816NarrowI32Mul` IR
  pass** (2026-05-13).  Added `__umulhisi3` (unsigned 16x16→32) to
  `runtime/src/libgcc.s`.  New IR pass in `addISelPrepare` walks
  `mul i32 X, Y` and uses IR-level `computeKnownBits` plus a SCEV
  unsigned-range fallback (`getUnsignedRange().getActiveBits() <=
  16`) to detect operands with provably-zero high 16 bits — fires
  on the canonical loop-internal `(u32)i*i` pattern after LSR
  widens the i16 IV to i32.  Rewrites to a call to `__umulhisi3`.
  sumOfSquares 20801 → 19096 cyc/call by itself (-8.2% from
  baseline).

- **Dead TAX/TXA peephole** (2026-05-13).  STAfi's conservative
  `Defs=[A]` (for the IMG-source PHA-bracketed expansion path)
  causes regalloc to insert spurious TAX/TXA save/restore brackets
  even when STAfi's source is A directly.  `W65816SepRepCleanup`
  now elides TXA/TYA whose next non-debug inst defines `$a`, and
  TAX/TAY whose target reg is dead before its next redefinition.
  Cross-MBB liveness via `Succ->isLiveIn(...)`; bails on
  return-terminated MBBs (RTL doesn't model the i32-return
  convention).  Tracks `pRedef` so `TAX ; CLC ; ADC` chains
  don't bail on ADC's $p-read (CLC freshens the carry flag).

- **i32 += i32 store-bypass** (2026-05-13).  Regalloc materializes
  the call-result `A:X` i32 pair into spill slots before the add,
  then reloads — emitting a 10-instruction `STA-TXA-STA-LDA-CLC-
  ADC-STA-LDA-ADC-STA` sequence.  `W65816SepRepCleanup` matcher
  rewrites to 6-instruction `CLC-ADC-STA-TXA-ADC-STA` (TXA preserves
  carry; hi-half consumes it directly from X).  Saves 4 inst / ~13
  cyc per call-result-add site.  sumOfSquares 20460 → 19096 (-6.7%).

- **PHI-copy hoist out of PHP/PLP wrap** (2026-05-13).
  `W65816SepRepCleanup` detects the back-edge `CMP ; PHP ; (LDA/STA
  pairs) ; PLP ; (trailing STA) ; Bxx ; BRA loop` pattern and
  hoists the LDA/STA pairs + trailing above the CMP's $a-producer
  chain, dropping PHP/PLP.  Two safety guards: (1) **bump undo** —
  in-wrap stack-rel offsets were pre-adjusted by +1 (PHP decrements
  S; `W65816StackSlotCleanup`'s wrap pass compensates inside the
  wrap), so the hoist subtracts 1 from each `LDA_StackRel` /
  `STA_StackRel` offset; trailing STAs (already outside the wrap)
  are untouched.  (2) **pair-count check** — require
  `#LDAs(Block) == #STAs(Block) + #STAs(Trailing)`; an extra LDA
  is a memory-to-register PHI value live-out at the back-edge
  (consumed by the loop top's first STA), and hoisting would
  clobber A.  (3) **gap conflict check** — walking back to the
  insertion point, bail if any in-gap op reads a slot the hoist
  writes or writes a slot the hoist reads (using post-unbump
  effective offsets).  **Correctness fix 2026-07-02:** the "reads a
  slot we write" arm originally recognized only `LDA_StackRel` as a
  slot read; `AND/ORA/EOR/ADC/SBC/CMP_StackRel` all read op0 as a
  slot too, so a `STA slot` could be hoisted above an `AND_StackRel
  slot` — silently feeding the AND the just-hoisted value.  This
  miscompiled a shared-condition select (`best` clobbered with the
  select's true value `y`) at all optimized -O levels; reported by
  an external user targeting the SNES.  Regression test:
  `tests/regress/boolSelectHoist.c`.  Saves 2 inst / 8 cyc per
  occurrence.  sumOfSquares 19096 → 18755 (-1.8%), popcount 3683 →
  3478 (-5.6%).

- **More peephole / libcall opportunities.**  __mulsi3 just gained
  early-exit when the multiplier shifts to 0; dotProduct dropped
  4007→2472 (−38.3%), sumOfSquares 40920→23870 (−41.6%).  Next
  candidates: shift-by-N inlining for shifts 5+ that currently
  go through __ashlsi3; a `u32 += zext i16` SDAG combine to skip
  the hi-half carry chain when one operand has known-zero high
  16 bits.

- **W65816StackRelToImg peephole pipeline** (2026-05-20).  Eight
  always-on peepholes plus an extended phase 4 in the pre-emit
  StackRelToImg pass: (1) `elidePhaBracket` with case-a single-store
  bracket + case-b ImgCalleeSave multi-store with STA-hoist +
  case-c STA_DP-only multi-pair + forward-walk liveness through
  conditional branches; (2) `elideCallResultSaveSPReload` drops
  STA/LDA $E0 round-trip in ADJCALLSTACKUP's Y-live i64-return
  path; (3) `elideDeadStaCarry` drops first STA in i32-carry
  STA/ADCE/STA pattern; (4) `elideRedundantLdaAfterPha`; (4b)
  `elidePlaPhaPair` collapses consecutive PLA;PHA; (5)
  `elideStoreForwarding` (gated to bail path + end-of-pass to
  avoid IMG-slot reallocation cascade).  Phase 4 extended to walk
  past STX_DP/STY_DP between TYA and STA_DP with safety check
  (post-STA op must redefine A) and to handle STA_StackRel
  destination with offset compensation.  Result: evalAt 498→472
  inst (1.96×→1.86× vs Calypsi), fib -35% cyc/iter (149→97),
  popcount -11% (104→93), 35 libc functions get TAY/TYA bracket
  elided.  Case (b) hoists the body's first STA before the
  ImgCalleeSave bracket, enabling the existing phase 4 to remove
  PEI's TAY/TYA round-trip in a synergistic chain.

- **__muldi3 32-bit short-circuit** (2026-05-20).  When `a`'s high
  32 bits ($E4/$E6) are zero, use a 32-iter shift-and-add loop
  instead of 64 iters.  Fires on every `mulhi64Aligned` call from
  softDouble.c (4× per `__muldf3`), which always passes zero-
  extended u32 operands.  Result: **dmul 1605→1033 cyc/iter
  (-36%)**.  Single-side check (just `a`) is correct since `b`'s
  high half being non-zero doesn't affect correctness — iters 32-63
  would just shift b without adding.

- **Lua 5.1.5 compiles cleanly** (2026-05-20).  Reference C
  implementation (17K lines, 24 source files) builds + links into a
  multi-segment binary.  Loads in MAME.  Lives under `tests/lua/`.
  Every file compiles with greedy regalloc since patch 0010; `build.sh`
  keeps the automatic retry with `-mllvm -regalloc=basic` in
  `scripts/ccRegallocFallback.sh`.  Largest "real-world C" test
  in the project.

**Open limitations:**

- **Multi-bank BSS** — full support up to 4 banks (256KB).  link816
  splits BSS into up to 4 contiguous segments at link time; each
  segment fits within a single bank.  Linker emits
  `__bss_seg{0..3}_lo16 / _bank / _size` symbols.  crt0 walks the
  table, setting DBR per segment.  Per-segment size capped at
  0xFF00 so the 16-bit `cpx #__bss_segN_size` loop comparison
  doesn't wrap to 0 on a full-bank segment (a single full bank is
  split into a 0xFF00-byte primary + 0x100-byte tail in the same
  bank).  Smoke validates BSS spanning bank 3 + bank 4
  (100KB) is zeroed end-to-end.  Note: program access to non-DBR
  bank globals still requires DBR management — the compiler emits
  DBR-relative absolute for global accesses, so accessing BSS in
  bank N needs the program to set DBR=N or use `sta long` via
  inline asm.

- **C++ exceptions now run in CI smoke** (2026-06-30).  Both the
  pure-C SJLJ runtime round-trip AND the full clang++
  `-fsjlj-exceptions` → backend → MAME execution path are in smoke:
  the latter throws an int across a recursive call boundary and
  verifies the catch fired and the value propagated (407/0x0197).
  The earlier -O2 call_site-store isel mis-route and the
  "intermittent MAME crash" that previously kept this compile+link
  only are resolved (verified 20/20 across -O0/-O2).

- **GS/OS validated against BOTH a stub and a real bootable
  volume.**  The wrapper contract (PHA + PEA 0 + LDX + JSL $E100A8 +
  post-call SP fixup) is verified in MAME two ways: a fast isolated
  stub round-trip (`scripts/runInMameWithGsosStub.sh`), and -- since
  the `runViaFinder` path landed -- end-to-end against a real booted
  GS/OS.  `scripts/runViaFinder.sh` boots real GS/OS 6.0.2
  (`tools/gsos/sys602.po`) with live Tool Locator init and mounts a
  cadius-built smartport data volume; the smoke check "GS/OS
  fopen/fread reads /DATA/TESTFILE" drives `fopen`/`fread`/`fclose`
  through the wrapper to real GS/OS on that volume and verifies the
  content round-trips.  ~15 further smoke checks run real GS/OS
  6.0.2/6.0.4 (Resource Manager, StandardFile, Cursor Mgr, the
  Loader's cINTERSEG + indirect dispatch, etc.).

- **VLAs work end-to-end** (2026-05-09).  Backend Custom-lowers
  `ISD::DYNAMIC_STACKALLOC` for both i16 and i32 result types.
  Loop patterns now produce correct results: `sum_n(3)→6`
  verified in MAME smoke.  Fix: in VLA functions PEI expands
  STAfi/STA8fi/STAfi_indY to a 4-MC sequence ending in `LDY $F8`
  which clobbers N/Z; the StackSlotCleanup PHP/PLP wrap pass
  treats those pseudos as flag-corrupting so PLP wraps the entire
  expansion.  `expandFarFI` uses `STY $F8`/`LDY $F8` to a DP
  scratch slot rather than PHY/PLY (PHY/PLY between PHP/PLP would
  pollute the saved P).

- **dpack and dclass now both inline** (2026-05-10).  dpack uses
  a volatile-output array rewrite to defeat the backend stack-slot
  coalesce bug that previously caused dadd(1.5, 2.5) →
  0x4010_4010_0000_0000.  dclass's pointer-arg stores lower to
  STBptr/STAptr (indirect-long, DBR-independent) and inline
  cleanly.  All softDouble routines compile at -O2.

- **IMG8..IMG15 callee-save via W65816ImgCalleeSave** (2026-05-13).
  New post-RA, pre-PEI pass detects use of IMG8..IMG15 ($C0..$CE)
  in a function and emits prologue save + epilogue restore so those
  slots behave as callee-saved AT THE ASM LEVEL — without going
  through LLVM's CSR mechanism (which would shift regalloc decisions
  and break unrelated tests).  Save shape per used slot: `PHA; LDA
  $C?; STAfi A,slot,2; PLA`; restore mirrors it.  The `+2` ImmOffset
  compensates for PHA's SP shift so the lowered `sta d,s` lands on
  the same byte that subsequent normal-SP reads see.  Cost: ~16
  cycles + 6 bytes per used slot, applied only to functions that
  actually use those slots (most don't).  Fixed picol `expr 1+2 == 4`
  (now `3`) and a class of recursive double-fn miscompiles with
  compound `||` conditions — see `feedback_picol_expr_compound_or.md`.
  Smoke green including a new orBug regression test guarding
  the fix.
