# The static recompiler (rx)

`rx` turns x86-64 machine code into C++ that any C++ compiler can build for ARM64. The same C++ translator is used by the desktop/Linux reference and, through `tools/ios/convert/Convert.*`, inside RxProbe on iPhone; nothing is JIT-compiled while a game runs. The code is in `core/recompiler`.

## PRAGMATA startup blocker: a function hidden by a guessed extent

The December 23 physical run stopped at source `0x580c7fd` with target
`0x400010`, both relative to the module base. The relinker places a title at
`0x400000`, so the target is 16 bytes into the title's first code page. The
reported entry `0x580c7d0` is the title's own `_start`, not the relinker's
launcher stub. In Dreaming Sarah and Mortal Kombat, the same `_start` code
makes a direct `call 0x400010` at the same offset, `0x2d`; the target is the C
runtime function that runs the static constructors. The registers agree:
`rax` is 0 from the exit-handler registration just before, and `rdi` still
holds that handler. The address and the transfer were right, and the function
had no translation.

That function has no unwind entry, so `DiscoverFunctions` can only find it from
that call. A found target without an unwind entry was given everything up to
the next known function, and any other target inside that range was dropped as
covered. A call to the image base does this: a linker resolves a call to an
absent weak function to address 0, which relinking turns into `0x400000`, and
the invented function at `0x400000` covers `0x400010`. Redirecting one call in
a copy of Dreaming Sarah to `0x400000` loses `0x400010` in the same way, and
the `rx_entries` test stops the old translator with the same message. An unwind
entry left at the image base for a discarded function would have the same
effect; PRAGMATA's file has not been inspected to tell which one it has.

`DiscoverEntries` recovers them after discovery, without changing the function
list. It collects direct call and jump targets that are not in the table, and
code addresses from relative relocations and RIP-relative `lea` outside every
unwind range, follows each to the end of its own control flow, and repeats
until it finds no more. `TranslateEntriesToDirectory` writes them to
`Entries<NNNN>.cpp`, each with its own lookup registered through
`RegisterGuestModule`, so `rx::Dispatch` finds them through `HostLookup` in the
runtime that titles already ship with. `Module.hpp`, `Module.cpp` and every
`Part<NNNN>.cpp` stay byte-identical, so the object cache keeps every object;
adding the functions to the table instead would change `Module.hpp`, which is
part of every object's cache key.

Dreaming Sarah had one hidden entry too: the exit handler that `_start`
registers, which only a `lea` names.

## Address limit on iPhone

A console application may map memory up to `0xfc00000000`. Translated code uses
guest addresses as host addresses, and an iPhone process ends near
`0x7fc7d68000`, so memory a game places just below that limit cannot exist there.
PRAGMATA does this: it takes the limit, subtracts 64 GiB and maps its pool from
the result upwards.

`TranslationTarget::applicationAreaEnd` gives the translation another limit. When
it differs from the console's, a 64-bit `mov` of exactly `0xfc00000000` into a
register loads it instead. No other constant changes. `rx` takes it as
`--application-area-end`, and the iPhone converters pass `0x8400000000`. The log
line `console address limit ... moved to ... in N instructions` lists where.

`0x8400000000` puts a 64 GiB pool at `0x7400000000`. The guest arena on the phone
ran from `0x7047d68000` to `0x7807d68000`, so ordinary allocations keep about 15
GiB below the pool, and the pool can use about 16 GiB. The value itself is above
the end of the host's space; only its use as a limit is meant to work. Both
limits have the same number of digits, so source sizes and the split into parts
stay, and only objects that contain the constant are compiled again.

## Large executable translation and current limits

The user reports a PRAGMATA `eboot.bin` of about 220 MB. An earlier physical
translation run completed a 224,287,088-byte relinked ELF: 328,655 functions
and 32,036,061 instructions in 56.6 seconds, generating 5,902,707,992 bytes of
C++ (about 26.3 times the relinked file size). The largest generated function
was 56,690,713 bytes and the largest source unit 67,108,432 bytes. That
attempt then stopped during compilation after 12 of 93 jobs. This is historical
and was superseded by later reports that native compilation and linking
completed. It is not evidence of the final successful conversion's full
source-size inventory.

The initial completed compilation report recorded 839 jobs over 84,258.5
seconds and 1,298,573,720 bytes of compiled objects, then linking in 1.2
seconds before an earlier package-size bound rejected the output. A later
recovery report recorded 838 verified cached objects, one expected assembly
miss, zero uncached C++ bytes, and a 21.1-second compilation stage. A separate
intermediate attempt force-closed while preserving linked output; a focused
correction resolved that observed failure in a later physical run. The
December 23 report confirms conversion, linking, packaging, automatic
LiveContainer installation, game-library loading and reaching the guest entry
point. Startup then stopped at an unresolved branch target. No graphics or
gameplay acceptance is established. These timings span different attempts and
must not be combined into one benchmark.

The existing 5,902,707,992-byte source measurement remains associated with its
earlier run. A distinct later user report also gives 6,091,219,363 generated
source bytes, but its detailed conversion report is not available here; do not
substitute or combine the two counts. The December 23 runtime blocker is an
untranslated guest branch target after entry-point execution. The player log
also reports 16 duplicate SDL Objective-C class warnings from the AGC and
AudioOut PRXs, but their relation to the branch is unknown. The exact cause of
the earlier preserve-output force close also remains unconfirmed. The
reported PLT replacement messages do not justify title-specific changes.

The large-file path now avoids two unnecessary allocations before translation.
`ElfImage::Load` maps the ELF file read-only and serves file-backed load
segments on demand, instead of copying the complete file and allocating a
zero-filled array spanning every virtual gap. `ReadJumpImports` scans dynamic
tags, symbol names and relocation records with bounded file reads, without
constructing a second full `GuestImageLayout` before translation. Function
discovery uses compact sorted address vectors and batch merges.

The directory-emission API first translates functions to a counting stream to
measure each function's generated source size. A second pass re-decodes each
function and writes directly to disk-backed `Part*.cpp` files. It therefore
does not retain every generated function string and every output-part buffer
at once. The in-memory `TranslateSplit` API remains for existing callers, but
the integrated iOS conversion calls `TranslateSplitToDirectory`. The second
pass checks that function, instruction, unsupported-instruction and trap
counts match the first pass. The iOS source target is now 8 MiB. Part weights
also include 128 bytes per decoded instruction and 256 bytes per label, capped
per function at the target. These are deterministic estimates and never split
a guest function. For at least 4,096 functions, each part includes only runtime
headers and hidden declarations at direct-call sites. This avoids
duplicating a 328,655-function `Module.hpp` in every compiler input. Fixed
`--parts` translation retains its existing output behavior.

Compiler policy marks parts as exceptional at 8 MiB source, 2 MiB largest
function, 49,152 instructions or 8,192 labels. Exceptional parts and image
assembly run alone. First admission is serialized. After any successful first
job, including an exclusive large-unit warm-up, current available process memory below 5 GiB permits one worker,
5–7 GiB permits two, and at least 7 GiB permits up to the requested count,
capped at three. These initial thresholds are not measured iPhone limits.
Units with at least 8 MiB source, an 8 MiB function, 65,536 instructions or
16,384 labels use `-O0` and non-inlined arithmetic helpers. Other parts retain
`-O1`. The source-size criterion also covers a large generated dispatch table
whose complexity is not function metadata.
The compile arguments enter object-cache identity, so alternate objects cannot
be mistaken for existing `-O1` cache entries.

The cache now exposes one deterministic object-key encoder with tests for
source, compiler and flag changes, and ignores the work-directory prefix.
Verified cached objects are hard-linked into the active work tree where
possible. After an iOS object and digest sidecar verify, its generated C++ is
removed. Failed jobs retain source. A free-space check estimates each pending
object at twice its source size and keeps a 1 GiB reserve before admission or
link. It is an input-size heuristic, not an output-size or process-memory
guarantee.

`core/recompiler/tests/CompilerScalability.py` creates synthetic x86-64 code
and measures compiler wall time, child peak RSS, object bytes and native
execution of an independent arithmetic check. A 460,646-byte, 3,278-instruction
branch fixture at `-O0` used 1.009 s, 172,589,056 compiler-child peak RSS bytes, a 795,328-byte
object and 19.9 ms native execution. `-O1` used 0.703 s, 95,014,912 peak RSS bytes, a
15,016-byte object and 1.21 ms. Compact `-O0` used 0.193 s, 86,659,072 peak RSS bytes,
a 121,096-byte object and 22.9 ms. A dense 65,542-instruction function at
9,207,710 source bytes used 454,590,464 compiler-child peak RSS bytes and 14.0 s at `-O1`, or
443,916,288 bytes and 5.29 s with compact `-O0`. Its object grew from 262,704
to 2,094,184 bytes. These host Clang 19 results motivate limiting compact mode
to exceptional parts. They are not iPhone or pinned LLVM 18 measurements. A
separate 58,009,399-byte generated single function (412,878 instructions)
compiled for ARM64 with compact `-O0` in 37.987 s at compiler-child peak
RSS 2,300,387,328 bytes and emitted a 13,555,176-byte object. It gives one
large-function data point, not a PRAGMATA function estimate.
Clang time-trace data is collected by the optional benchmark and reports
frontend, optimizer and codegen aggregates. The embedded Clang API exposes no
reliable pass-by-pass callback, so conversion diagnostics record observable
boundaries and explicitly leave internal phase duration unavailable.

On one deterministic 320-function, 131,840-instruction workload compiled for
ARM64, 4, 8 and 16 MiB source targets used respectively 170,856,448,
243,539,968 and 410,513,408 compiler-child peak RSS bytes, with 19.8, 16.6 and 17.5 s
compile time. This supports the initial 8 MiB target for this fixture. It is
not a universal optimum. A 4,096-function cross-part test confirmed repeatable
output and native guest stack/return-address behavior at `-O1` and compact
`-O0`.

The portable compiler harness can be run on a Mac after the native `rx`
executable is built. A quick cross-part/ARM64-object check is:

```sh
python3 core/recompiler/tests/CompilerScalability.py \
  --rx "$HOME/RecompileX-Builds/host-<revision>/recompiler/rx" \
  --cxx "$(xcrun --find clang++)" --kib 8 --functions 1 \
  --budgets 8 --configs O1 --cross-unit --arm64-object
```

Use the full `--dense` matrix only when the Mac has adequate temporary storage;
it deliberately generates large source and object workloads. The current
workspace quick run used a one-function/3,278-instruction synthetic fixture,
460,646 generated bytes, 0.426 seconds compile time and 94,502,912 bytes of
compiler-child peak RSS at `-O1`; the ARM64 object was 13,680 bytes. The
cross-unit guest stack/return-address and deterministic-output checks passed.
This host Clang 19/Linux measurement is not a prediction for AppleClang or
embedded LLVM 18 on iPhone.

Measured on this Linux workspace with GCC 14.2 and an equivalent deterministic
synthetic 16 MiB ELF, 64 KiB executable segment, 512 functions, 63,486 decoded
instructions and 8 output parts, the previous translator sampled 74,788,864
bytes maximum RSS in 0.135 s. The mapped/streamed revision sampled 3,293,184
bytes in 0.072 s. Both generated 971,310 bytes with byte-identical file
inventories and hashes. RSS was sampled every 5 ms from `/proc`; it is a
sampled peak, not a kernel-reported peak. A separate fixture with a 220 MiB
payload setting produced a 230,863,232-byte ELF (about 220.17 MiB) with a 1 MiB
executable segment and 4,096 small functions; it translated 1,032,190
instructions into 14,009,110 source bytes in 1.287 s at 5,414,912 sampled
peak RSS bytes. A 64 KiB-code/512-function matrix used payload settings of 16,
32, 64, 128, 220 and 256 MiB, giving ELF files from 16,799,616 to
268,457,856 bytes. Each translated 63,486 instructions into 971,310 source
bytes in 0.072–0.092 s at 3,252,224–3,391,488 sampled peak RSS bytes. These
host fixtures
contain no game data and do not establish physical iPhone scalability or
PRAGMATA compatibility.

The dense executable tests now cover synthetic executable segments of 1, 4,
16, 32, 64, 128 and 220 MiB. The 32 MiB case used a 67,813,760-byte ELF, 16,384
functions and 33,488,894 instructions; it emitted 408,407,846 source bytes in
22.148 seconds with 41,414,656 sampled peak RSS bytes. The 64 MiB case used a
135,627,136-byte ELF, 32,768 functions and 66,977,790 instructions; it emitted
816,697,878 source bytes in 43.847 seconds with 79,343,616 sampled peak RSS
bytes. The 128 MiB case used a 271,253,888-byte ELF, 65,536 functions and
133,955,582 instructions; it emitted 1,633,277,942 source bytes in 87.185
seconds with 153,358,336 sampled peak RSS bytes. The 220 MiB case used a
466,217,344-byte ELF, 112,640 functions and 230,236,158 instructions; it
emitted 2,807,112,630 source bytes in 157.304 seconds with 270,786,560 sampled
peak RSS bytes. The 32/64/128 MiB cases had a largest 25,454,897-byte unit;
the 220 MiB case's largest unit was 21,878,801 bytes. All dense cases reported
zero unsupported instructions and traps. The 1/4/16 MiB results are listed in
[Development status](DEVELOPMENT_STATUS.md#current-development-objectives).
These synthetic instructions are mostly NOPs with calls/branches/indirect
jumps; they are not representative title code. The measurements include
translation-time source output generation but not subsequent Clang/LLD work or
compiled objects. The separate 220 MiB-file test held only 1 MiB of executable
bytes and remains a large-file mapping test, not dense code.

A second 4 MiB executable fixture varied function sizes, with a largest
113,452-byte generated function, cross-function direct calls, conditional
branches, indirect calls and indirect jumps. It translated 4,176,486
instructions into 65,930,364 source bytes in 3.109 seconds, sampled 8,024,064
RSS bytes, and repeated output was byte-identical. The 220 MiB dense fixture
was separately streamed through guest-image generation: its 466,217,344-byte
ELF had a 461,508,608-byte virtual span and wrote 461,370,616 output bytes in
0.535 seconds at 3,063,808 sampled RSS bytes on the latest repeated Linux run.
A repeated image inventory was
byte-identical. The materialized-reference object comparison remains on the
bounded dense relocation fixture; the 220 MiB image test does not assemble its
large result.

The per-function decoder now retains only an instruction count and direct
branch label candidates. It re-decodes mapped bytes for analysis and source
emission, checks that direct branch labels land on instruction boundaries, and
streams indirect-dispatch cases instead of retaining an address per
instruction. On a deterministic 64 KiB single-function fixture (65,530
instructions), the retained-`Decoded` baseline sampled 77,877,248 RSS bytes in
0.205 seconds. The latest counter/redecode run sampled 2,916,352 bytes in
0.113 seconds; both generated 4,523,453 source bytes. The earlier direct
baseline/current hash inventory comparison was byte-identical. The process RSS sampler polls `/proc` every 10 ms and can miss
short peaks. Branch-label candidates, function-discovery and relocation
metadata still grow with their respective counts. Large indirect jump tables
can also generate very large source. A generated source unit is never split
through a guest function because doing so could change control flow.

At the 220 MiB synthetic scale, generated source was 12.17 times the
executable-segment size; sampled translation RSS was 1.17 times that segment
size, or 1.18 sampled bytes per translated instruction. These ratios describe
this deterministic fixture and host only. The fixture contains a large number
of NOPs plus direct calls and a small set of branch/indirect-dispatch patterns;
it is not a proxy for the user's executable. The stress harness now uses a
separate 64 KiB ELF for stale-output cleanup checks, so requesting a large
workload does not translate that same large file two extra times.

The iOS image path now calls `WriteGuestImageFromFile`, not the materialized
`ReadGuestImage`/`WriteGuestImage` pair. It parses the ELF metadata and
relocations, then reads file-backed PT_LOAD ranges in 1 MiB chunks, overlays
segments in program-header order, emits virtual gaps/BSS as `.zero`, and writes
relocation words, TLS, process-parameter and entry metadata in their original
order. It no longer allocates the entire low-to-high virtual image just to
write assembly and binary pieces. The materialized API remains for reference
callers and differential tests. Original fixtures cover dense backing, a large
sparse virtual gap, BSS/TLS, relocation data across the 1 MiB boundary, a
truncated load range, an unterminated dynamic table and undersized program
headers. Assembled streamed and materialized object files are byte-identical
for the bounded dense fixture, and streamed source inventories are deterministic.
The CMake differential target declares the actual `Image.s` and `Image.cpp`
outputs; the prior target named a nonexistent `Image.bin`. Tests verify every
emitted `.incbin` sidecar, and the host harness selects Mach-O assembly on
Apple hosts. This workspace lacks CMake and an Apple toolchain, so the
generated CMake graph and Darwin assembler path remain unexecuted here.

RxProbe journals preserve identity/configuration, rotating recent progress,
stage transitions, the latest checkpoint and resources, and a separate atomic
terminal state. Progress, checkpoints, resource samples and UI updates are
throttled; the independent records remain bounded, no-follow, descriptor-based
and recoverable after launch. Host tests exercise rotation/saturation, terminal
states, malformed markers, orphaned interrupted-write temporaries, symlink
rejection and concurrent writers. This does not make an OS termination
catchable or guarantee a write after storage failure. `task_vm_info` reads now
check the returned structure count before reporting physical-footprint fields.
The Objective-C++ and Apple API changes have not been built in this Linux
workspace.

### Native compiler admission, diagnostics and cache state

`CompileAll` remains in-process Clang/assembler work and keeps the pinned LLVM
version. It records cache miss source/object names and sizes, admission, job
start/finish, duration, output size and success. The pinned API exposes no
pass-by-pass callback. Observable boundaries include entering the Clang
frontend/IR invocation, registering the optimizer pipeline callback and
successful release of the compiler instance. These events do not measure
individual optimizer or machine-code pass durations. A 15-second sampler
records active job IDs and their latest boundary. RxProbe attaches current
process footprint, kernel lifetime physical-footprint peak, reported available
memory and free storage when those measurements succeed.
Stage and per-job start events are persisted immediately through the bounded
conversion journal.

Workers are admitted dynamically. The requested count is capped at three.
The first unit runs alone, and parallel admission starts after a successful
ordinary unit. A source or function at the stated large-unit thresholds,
high instruction/label count, and image assembly run alone. For other units,
available memory below 5 GiB permits one worker, 5–7 GiB two, and at least
7 GiB up to the requested count. This is an initial heuristic without iPhone
calibration. Host tests without a memory callback exercise the policy with
synthetic values. The free-space estimate counts twice pending source bytes
plus a 1 GiB reserve for large workloads. It cannot predict LLVM allocator
behavior, object compression, cache output or linker demand.

New object-cache entries use a temporary ARM64 `MH_OBJECT` and a SHA-256
sidecar. A hit requires a non-symlink regular object, a valid bounded Mach-O
header/load-command area and a matching digest. The cache key continues to
bind generated source, compiler version, arguments, headers and image inputs.
Interrupted publication or a missing/changed sidecar is a miss. Older
digest-less `.o` objects are preserved but are not reused; this can cause a
one-time recompile. Automatic pruning remains absent so one title's conversion
does not delete unrelated cache data. Objects are still retained through the
complete link. LLVM header copies, large-object Clang RSS, object storage and
LLD memory have not been measured here because this workspace has no CMake or
pinned LLVM checkout.

On a Linux host, the deterministic 4 MiB executable-segment fixture with 4,096
varied functions and direct/conditional/indirect control flow produced
4,176,486 translated instructions and 65,930,364 source bytes: fixed 8-way
partitioning had an 8,228,380-byte largest unit in 2.913 s at 8,146,944
sampled RSS bytes; the 64 KiB target used 1,145 complete-function units, a
185,105-byte largest unit, 3.119 s and 8,015,872 sampled RSS bytes. A repeated
target run was byte-identical (3.221 s/8,302,592 sampled RSS bytes). Source
increased by 53,439 bytes from per-unit scaffolding. A 16 MiB executable
segment/4,096 varied functions translated 16,759,398 instructions into
259,027,161 source bytes. Fixed 8-way partitioning produced a 32,444,676-byte
largest unit in 11.663 s at 20,787,200 sampled RSS bytes. Targeted output used
3,193 complete-function units with a 452,703-byte largest unit in 12.456 s at
20,660,224 sampled RSS bytes; the repeated output inventory was byte-identical.
The largest unit fell about 71.7-fold; source grew by 149,695 bytes and this
run took 0.793 s longer. A separate one-function 64 KiB executable fixture
still produced one indivisible 4,522,388-byte unit (65,530 instructions).
The stripped synthetic unwind fixture found 256/256 functions. These are
translator-only host results, not Clang/LLD or phone results. RSS polling was
at 100 ms and can miss brief peaks. No function is split at a text boundary.

The next physical test requires the full `rxprobe-toolchain-ipa` application.
Rerun local PRAGMATA conversion, confirm translation again, and capture
compiler job-start/checkpoint/resource records through any interruption.
Compiler success, linking, package creation, LiveContainer import, launch and
gameplay remain separate acceptance gates. No build or physical retest was
started by this work.

## How it works

```
x86-64 image ──► decode (Zydis) ──► one C++ function per guest function ──► clang for arm64 ──► part of the iOS app
```

1. **Find the functions.** `rx` reads them from the ELF symbol table. A shipped PS5 executable has none, so when there is no symbol table `rx` reads the function table that `PT_GNU_EH_FRAME` points to (`.eh_frame_hdr` and the FDE of each entry) and names each function `sub_<address>`. It then adds every target of a direct call or jump that lies in executable memory outside the known functions, up to the next known function, and repeats until it finds no more; a target whose first instruction is a RIP-relative indirect `jmp` is an import stub and is left to the PLT handling. Dreaming Sarah's code that runs its initializer arrays has no unwind entry and is found this way. Targets and code pointers this step leaves out are recovered separately, as described above. A SELF taken from a title is first unwrapped with `tools/unwrap_self.py`, which only accepts decrypted containers.
2. **Decode** every instruction with [Zydis](https://github.com/zyantific/zydis) (`3rdparty/zydis`, v4.1.1).
3. **Emit C++.** Each guest function becomes `static void F_<address>(rx::GuestContext* ctx)`. Each instruction becomes a few lines of C++ that do exactly what the instruction does.
4. **Compile** the C++ with Clang. The current in-process iOS target uses `-O1`; this change does not alter compiler optimization or claim runtime-performance effects.

`rx <input> -o <file.cpp>` writes one file. For a title, `rx <input> --output-dir <directory> --parts <count>` writes fixed-count `Part*.cpp` files. Adding `--target-part-bytes <bytes>` selects deterministic whole-function-aware source units near that target; the iOS converter uses 64 MiB by default. `Module.hpp` declares each function and `Module.cpp` writes `rx_module_base`, the lookup table and registration. Functions have hidden visibility, so they link across parts without being exported; a guest module is one library.

### Compiling without system headers

The generated files include only the `rx` headers, and with `RX_FREESTANDING` defined `rx/Std.hpp` supplies the few standard names they use (fixed-width integers, `numeric_limits`, `bit_cast`, `std::array`, `memcpy` and the float math functions) from compiler builtins. Build them with `-nostdinc -nostdinc++ -DRX_FREESTANDING -I core/recompiler/include` and no other include paths: no SDK, libc++ or clang resource headers are needed, which is what lets the phone compile them. `memcpy`, `memmove`, `memset` and the `double` math functions are declared as the C library functions, as the system headers declare them, so the compiler optimizes them the same way: Dreaming Sarah's 32 parts, `Module.cpp` and `Image.cpp` compile at `-O1` for `arm64-apple-ios18.0` to the same bytes as with the Linux C and C++ headers. Without `RX_FREESTANDING`, `rx/Std.hpp` includes the standard headers instead. `rx/Bridge.hpp` is for native host code and still needs them. Configure with `-DRX_TEST_FREESTANDING=ON` to build the differential tests' generated code this way.

### The guest image

The translated code reads and writes the guest's memory at `rx_module_base` plus the guest address, so a title's data has to be laid out as its executable describes it. `rx_image <relinked.elf> -o <directory> [--macho] [--entry <address>]` does that from the relinker's Linux output, which turns the console's dynamic tables into standard ones. It writes:

- the image: every `PT_LOAD` segment at its offset from the lowest load address rounded down to 16 KiB, with `.bss` and the gaps zeroed. Between relocated words, runs of at least 16 KiB of zeros become `.zero`, pieces of at most 256 bytes become `.byte` lines, and each larger piece goes in its own `Image.<n>.bin`. LLVM's assembler maps the whole file named by every `.incbin` and keeps it mapped until it finishes, so one shared file would cost its size once per directive: Dreaming Sarah's 849 pieces mapped 9.2 GB of a 10.9 MB file, which grows past what the iPhone gives an app for a larger title. Its 86 files now hold 9.7 MB, and the object is byte-identical;
- `Image.s`, which places the image in a data section aligned to 16 KiB as `rx_guest_image` and replaces every relocated word with a `.quad`: `rx_guest_image` plus an offset for `R_X86_64_RELATIVE` and for symbols the file defines, and the imported symbol (plus its addend for `R_X86_64_64`) for `R_X86_64_GLOB_DAT`, `R_X86_64_JUMP_SLOT` and `R_X86_64_64`, so the system's dynamic linker (`dyld` on iOS) binds the imports to AnyPS5's libraries by NID when the title's library is loaded; it is assembled with `-I <directory>` so `.incbin` finds the image's files;
- `Image.cpp`, which sets `rx_module_base` from where `rx_guest_image` was loaded and records the guest entry point and the `PT_TLS` template for the launcher.

TLS, copy and `IRELATIVE` relocations stop the tool with an error. For the relinker's output the entry point is the relinker's x86 start stub, so `--entry` takes the guest's: the relinker's base (`0x400000` on Linux) plus the original `e_entry`. The stub calls libkernel's `EnterGuestMainStack(arguments, entry)`, which maps the console's main stack and calls the entry through `rx::CallGuest` on hosts other than x86-64.

Dreaming Sarah's image is 10.4 MiB with 119,961 internal pointers, none outside the image, and 816 import slots naming 485 symbols.

On x86-64 Linux, built with `ANYPS5_RX_GUEST` against the 24 libraries it needs and started by the launcher, the recompiled Dreaming Sarah runs its initializers and static constructors, starts a thread, searches for and mounts its save data, writes its parameters and unmounts it, then stops when it cannot open `/app0/save_data_icon.png`, because its data was not there. When a guest call reaches host code with no bridge, `rx::UnknownTarget` names the library, offset and symbol with `dladdr`.

### Process parameters

libc and libkernel read the title's process parameters (the `PT_SCE_PROCPARAM` segment, type `0x61000001`) for the heap, locale and `sceKernelGetProcParam`. On a relinked title they find it in the program headers of the main executable; a recompiled title's program headers are the host's, so `Image.cpp` registers the segment with `rx::RegisterGuestProcessParameters` and `ApplicationProcessParameters` takes it from `rx::GuestProcessParameters` when `APS5_RX_GUEST` is defined.

### Thread-local storage

Code compiled for the console reads its thread pointer from `fs:0` and its static thread-local variables at fixed offsets below it, as on x86-64 FreeBSD. `Image.cpp` registers the image's `PT_TLS` template with `rx::RegisterGuestTls`, and every guest context `rx::CurrentContext` creates gets its own block: the template's file bytes and zeros for the rest of its memory size, ending at a thread pointer aligned to the template's alignment (at least 16), followed by 256 zero bytes whose first word holds the thread pointer itself. `fsBase` is set to the thread pointer. Modules that need `__tls_get_addr` are not covered yet.

### Starting a title

`core/recompiler/launcher/Launcher.cpp` is the host `main` of a recompiled title. It builds the argument block the Linux entry stub passes (`argc`, the `argv` pointers, a null, the environment pointers, a null) and calls libkernel's `EnterGuestMainStack` with `rx_module_base` plus `rx_guest_entry`. libkernel maps the console's main stack and enters the guest through `rx::CallGuest` with MXCSR `0x9fc0`, as the stub sets it.

### Libraries for a recompiled title

`ANYPS5_RX_GUEST` builds the libraries for a recompiled title. It is on for iOS and for hosts other than x86-64 and off otherwise; on x86-64 Linux it builds the same library code paths as iOS, so a recompiled title can be run and debugged there. It defines `APS5_RX_GUEST` and turns on `ANYPS5_RX_BRIDGES`. Code that reads or changes the guest's state uses it: `GuestCpu.hpp` reads MXCSR, the x87 control word and the flags from the rx guest context; `setjmp`, `sigsetjmp`, user contexts and fiber switching report `NotImplemented`; exception contexts come from the guest context; guest threads and the main stack start through `rx::CallGuest`; and `lrint` rounds with the guest's MXCSR. Code that only needs a host without x86-64 assembly keeps testing `__x86_64__`.

### The guest context

`include/rx/GuestContext.hpp` holds the guest CPU's state per thread: the 16 general registers, `rip`, `rflags`, the `fs` and `gs` bases (thread-local storage), MXCSR, the x87 state and the 16 vector registers (32 bytes each, for AVX). The recompiled code and, later, the system libraries share this one definition, so a library can read a thread's registers or set its `fs` base without knowing how the code was produced.

### Registers live in local variables

A recompiled function copies the registers it touches from the context into local variables (`r0` for `rax` … `r15`, `v0` … `v15` for the vector registers) and writes back only the ones it changed, when it returns or calls out. Inside the function clang keeps them in ARM64 registers. The x86 flags are local `bool`s in `rx::Flags`; the helpers in `include/rx/Arithmetic.hpp` (`Add`, `Sub`, `Shl` …) set all of them, and clang deletes every flag computation nothing reads. Code without calls runs at native speed this way.

### Calls and returns

A guest `call` pushes the real return address on the guest stack, as the CPU would, then calls the target's C++ function; the guest `ret` adds 8 to `rsp` and returns from it. The guest stack therefore looks exactly as it would on the console, which matters for code that walks it.

Around a call, `rx` relies on the System V calling convention: it writes back every register the caller changed, and afterwards reloads only the registers a callee may change (`rax`, `rcx`, `rdx`, `rsi`, `rdi`, `r8`–`r11`, `rsp`, `xmm0`, `xmm1`). Code that breaks the convention needs a full reload; there is no switch for that yet.

A call or jump to a PLT stub (`jmp [rip + slot]`, with or without `endbr64`) becomes a dispatch through the GOT slot the stub reads, so imported functions are reached the way the loader bound them.

A jump to another function's start becomes a tail call. A jump or call to an address that is not known when converting goes through `rx_lookup`, a sorted table of every translated function. Inside a function with an indirect jump (a `switch` compiled to a jump table) every instruction gets a label. Each indirect jump stores its target and goes to one `switch` at the end of the function, so a function with many jump tables carries the list of its labels once.

### setjmp and longjmp

A `longjmp` must resume inside the recompiled function that called `setjmp`, with that function's host frame still live, so a library export cannot implement it on ARM64. `FindJumpImports` reads the image's relocations and returns the GOT slots bound to `setjmp`, `_setjmp` and `sigsetjmp` and to `longjmp`, `_longjmp` and `siglongjmp`, by their PS5 NIDs or by name; both converters pass them to the translator. A recompiled call through such a slot, as a PLT stub or `call [rip + slot]`, is not a call at all. For `setjmp` the translator writes back the registers, fills the guest's jump buffer as FreeBSD's `setjmp` lays it out (return address, `rbx`, `rsp` after the call, `rbp`, `r12`–`r15`, the x87 control word at 64 and MXCSR at 68, 0 at 88 for no saved mask), and calls the host's `_setjmp` in the function itself on a per-thread anchor kept for that buffer (`rx/Jumps.hpp`, compiled into each title, so the libraries need no change). It returns 0 in `rax`. A `longjmp`, including a tail jump to it, restores those registers into the context from the buffer, sets `rax` to its value (1 for 0) and calls the host's `_longjmp` to the anchor, after which the function reloads every register it uses from the context and carries on after the `setjmp`. The differential tests `rx_jump` and `rx_jump_split` compare `setjmp`, `longjmp` with 0, callee-saved values and `sigsetjmp`/`siglongjmp` against the native code. Dreaming Sarah has three such `setjmp` calls and one `longjmp`.

### Memory

Guest addresses are host addresses: the game's data is mapped at its load address in the app, and recompiled code reads and writes it directly. Addresses relative to `rip` become `rx_module_base + <offset>`. Pointers can therefore pass between the game and the native libraries unchanged, as they do on PC.

### Calls into native libraries

The game's imports are bound to native functions: on iOS, AnyPS5's libraries compiled for ARM64. A guest call to such an address cannot simply jump there, because the game passes arguments by the x86-64 System V convention (`rdi`, `rsi`, `rdx`, `rcx`, `r8`, `r9`, `xmm0`–`xmm7`, then the stack) and the library expects ARM64's AAPCS64. `rx::Dispatch` first looks the target up among the translated functions, then in a table of host functions (`rx::RegisterHost`), and calls the bridge it finds there.

A bridge is generated at compile time from the library function's own declaration: `rx::RegisterBridge<&sceAudioOutOpen>()` instantiates `rx::Bridge<&sceAudioOutOpen>` (`include/rx/Bridge.hpp`), which deduces the parameter types and reads each argument from the guest context the way System V places it:

- integers, enums, pointers and `bool` from the next integer register, then 8-byte stack slots above the return address;
- `float` and `double` from the next `xmm` register, then the stack;
- `long double` (80-bit x87 on the PS5) from a 16-byte stack slot, converted to the host's `long double` (which is `double` on Apple ARM64, the agreed precision for now);
- trivially copyable structs and unions up to 16 bytes from one or two registers by the System V class of each eightbyte. If the registers run out the whole struct goes on the stack, as System V requires;
- larger trivially copyable structs from the stack, and a large struct result through the hidden pointer in `rdi`;
- classes that are not trivial for calls (a user-defined copy constructor or destructor) by invisible reference, as the Itanium C++ ABI passes them: a pointer in the next integer register. Such a result is constructed directly in the guest's result buffer, so a class that cannot be copied or moved can still be returned;
- references as pointers.

The class of each eightbyte of a small struct comes from `rx::GuestAggregate<T>` when the code specializes it, and otherwise from a table keyed by the type's `typeid` name that the generated bridges register (`rx::RegisterAggregateClasses`). A bridge looks its types up the first time it runs. A struct that is in neither stops the program with its name instead of reading the wrong registers.

It then calls the function as an ordinary C++ call, so the ARM64 compiler applies AAPCS64 itself, writes the result to `rax`/`rdx` or `xmm0`/`xmm1`, and pops the return address like a guest `ret`. Nothing in a bridge depends on the host architecture.

A parameter of function-pointer type is a callback: the library will call it later as a native function, for example a thread entry or a sort comparator. When the value is a guest function, the bridge replaces it with a thunk compiled ahead of time (iOS allows no generated code). A callback whose parameters, at most six, are integers, enums or pointers and whose result is `void` or one of them of at least 4 bytes gets a thunk from one pool of 16,384 that `librx_runtime` shares between all libraries: a thunk that takes six 64-bit integers is called the same way as each of those signatures on x86-64 and ARM64. Any other signature gets one of 64 thunks of `rx::CallbackPool<Signature>`, which each library has its own copy of. A title registers one destructor per static object with `__cxa_atexit`, so the shared pool is what makes room for them. The thunk places its arguments by System V on the guest stack and registers of the calling thread's guest context (`rx::CallGuest`), runs the translated function and returns its result. A guest that later calls the thunk's address reaches its own function directly. A host function pointer passed by the guest stays as it is, and a host function pointer returned to the guest is called through its bridge. Callbacks stored inside structs or read from guest memory are not converted automatically; the library converts them with `rx::GuestCallable<T>`, as libc does for the allocator replacement table in the process parameters. A thread the library creates gets a guest context and a 1 MiB guest stack the first time it calls into the game.

Variadic functions take a System V `va_list` (`rx::GuestVaList`, 24 bytes, read with `rx::GuestVaReader`). `rx::RegisterVariadicBridge<&vfunction>(address of function)` binds a variadic export such as `printf` to its `va_list` counterpart: the bridge reads the fixed arguments, saves the six integer and eight vector argument registers and starts the list after the fixed ones, exactly as `va_start` in the guest would. A `va_list` the guest builds and passes itself (`vprintf`) arrives as a pointer to that same structure.

A variadic function with no `va_list` counterpart is forwarded with `rx::RegisterVariadicForward`: its fixed arguments and up to eight further integer arguments, which is exact for `open`, `fcntl`, `execl` or `curl_easy_setopt`. When the guest passed floating-point arguments (System V reports their count in `al`), the order of integer and floating-point arguments cannot be rebuilt without the format, so the bridge stops with the function's address.

### Bridges for AnyPS5's libraries

`tools/rx_bridges.py` writes the registrations for one library. It reads the library's headers (comments and string literals removed, `#if` conditions evaluated for iOS, unknown conditions kept), collects the `APS5_VABI` declarations inside `extern "C"` blocks with their namespaces, skips class bodies, and keeps the names the library's own sources define. A header that defines a type the exports take by value but the public headers only declare is included too. It then writes one source file that includes those headers and calls `rx::RegisterBridge` for each export from a static initializer, so a library registers its bridges when it loads.

A variadic export is paired with the export whose name has a `v` inserted and whose parameters are the fixed ones followed by a `VaList*`: `printf` with `vprintf`, `snprintf` with `vsnprintf`, `curl_mprintf` with `curl_mvprintf`. A short table covers the names that do not follow the pattern (`libc_printf` uses `vprintf`).

The System V class of each small struct passed by value comes from the compiler itself. The generator writes a probe that instantiates `rx_probe::Probe<T>`, a function taking and returning `T`, for every such type in the library's exports, compiles it for x86-64 to LLVM IR with the library's own include directories and definitions, and reads the classes from the IR signature: `{ double, double }` is SSE and SSE, `{ i64, float }` is INTEGER and SSE, `<2 x float>` is one SSE eightbyte. Each function also refers to its type's `typeinfo`, whose symbol gives the name the table is keyed by, so nothing has to be demangled. Clang applies the same rules it uses for real x86-64 code, so classes with private members, unions and mixed eightbytes come out right without anyone writing them down.

`cmake/RxBridges.cmake` runs the generator for every library when `ANYPS5_RX_BRIDGES` is on, which is the default for the iOS build only. It writes the probe's response file from the library target's include directories and definitions, compiles the probe with the build's compiler for `x86_64-apple-macos` against the macOS SDK (or `x86_64-unknown-linux-gnu` elsewhere), adds the generated `Bridges.cpp` to the library and links it with `rx_runtime`, built as a shared library so all libraries register into one table. The generated files live in the build directory under `rx_bridges/<library>/`, with a `report.json` that counts the bridges and lists the exports that are defined but declared in no header.

Across all 414 libraries this gives 38,686 typed bridges, 42 variadic exports paired with their `va_list` counterparts, 47 forwarded variadic exports and 97 struct types classified by the probe. Every generated file compiles against the library headers. About 1,500 exports are defined only in source files, mostly placeholders for functions not yet implemented; they get no bridge yet, and a call to one stops with its address.

### Memory ordering and atomics

x86 promises that other threads see a thread's loads and stores in program order (except that a later load may pass an earlier store). ARM does not, and code written for x86 relies on the difference: a spinlock is released with a plain `mov` store, and a flag written after some data is trusted to arrive after it. `rx` therefore emits:

- `rx::LoadShared` and `rx::StoreShared` for integer loads and stores to memory: an acquire load and a release store when the address is aligned, which ARM's `ldapr` and `stlr` provide with exactly x86's ordering, and a plain access with a fence when it is not;
- plain `rx::Load` and `rx::Store` for accesses relative to `rsp`, because a thread's stack is its own, and for vector and floating-point accesses. Those never synchronise threads by themselves, and the acquire and release accesses around them keep them in order;
- a real atomic operation for every `lock`-prefixed instruction, `xchg` with memory, `xadd`, `cmpxchg`, `cmpxchg8b` and `cmpxchg16b` (`include/rx/Atomic.hpp`), sequentially consistent like the CPU's, with the flags computed from the value the operation saw. `lock add`, `sub`, `and`, `or`, `xor`, `inc`, `dec`, `bts`, `btr` and `btc` become single fetch-and-operate instructions; `neg`, `not`, `adc` and `sbb` use a compare-and-swap loop;
- `mfence` as a full fence, `lfence` as an acquire fence and `sfence` as a release fence.

ARM's atomic instructions need aligned addresses. x86 allows a locked access that crosses a cache line (a "split lock"); `rx` performs those under one global lock instead, which is atomic against other split locks but not against an aligned atomic on overlapping memory. Games almost never do this, because split locks are very slow on x86 too.

Built with `-mcpu=apple-a12` or newer, the iOS target for iOS 18, clang turns all of this into single instructions: `ldapr`, `stlr`, `casal`, `ldaddal`, `ldsetal`, `swpal`, and `caspal` for `cmpxchg16b`. Without it the compiler falls back to exclusive-load and store loops. Defining `RX_RELAXED_MEMORY` makes shared loads and stores plain, which is faster but only safe for code that synchronises with locked instructions alone. It exists to measure the cost of ordering, not for shipping.

### What is translated so far

Integer moves (`mov`, `movzx`, `movsx`, `movsxd`, `lea`, `xchg`, `bswap`, `movbe`, `cbw` … `cqo`), arithmetic and logic with their flags (`add`, `adc`, `sub`, `sbb`, `cmp`, `and`, `or`, `xor`, `test`, `not`, `neg`, `inc`, `dec`), shifts and rotates, all multiplies and divides (a divide by zero raises the guest's divide error instead of returning ARM's 0), `shld`, `shrd`, `clc`, `stc`, `cmc`, the string instructions (`movs`, `stos`, `lods`, `cmps`, `scas` in every width, with `rep`, `repe` and `repne`; an overlapping forward copy is done element by element as on the CPU, any other copy with `memmove`), `push`, `pop`, `leave`, `call`, `ret`, `jmp`, every `jcc`, `setcc` and `cmovcc`, `bt`, `bts`, `btr`, `btc`, `bsf`, `bsr`, `tzcnt`, `lzcnt` and `popcnt`.

SSE through SSE4.2 in its legacy (non-VEX) encoding, with the helpers in `include/rx/Vector.hpp`:

- scalar and packed float and double arithmetic (`addss` … `divpd`, `sqrt*`, `min*`, `max*`, `hadd*`), compares (`cmp*` with all eight predicates, `ucomis*`, `comis*`), rounding (`round*`) and every conversion between integers, floats and doubles;
- the moves between lanes and memory (`movss`, `movsd`, `movhps` … `movlpd`, `movlhps`, `movhlps`, `movddup`, `movsldup`, `movshdup`, `lddqu`, the non-temporal stores);
- shuffles, unpacks, blends, `insertps`, `extractps`, `pinsr*`, `pextr*`, `pshufb`, `palignr`;
- integer SIMD: add and subtract (plain and saturating), compares, multiplies (`pmullw`, `pmulld`, `pmulhw`, `pmulhuw`, `pmuludq`, `pmaddwd`), `pmin*`, `pmax*`, `pavg*`, `pabs*`, `phadd*`, `psadbw`, shifts by immediate or register, byte shifts, packs with saturation, `pmovzx*`, `pmovsx*`, `pmovmskb`, `movmskps`, `movmskpd`, `ptest` and `phminposuw`;
- AMD's SSE4a bit-field instructions `insertq` and `extrq`, with immediate or register fields, which the PS5's Zen 2 has and compilers emit when they target it. They are written inline in the generated code rather than in a helper, so a translation that starts using them changes only the parts that contain them. The upper 64 bits, which AMD leaves undefined, are kept.

Where x86 and ARM disagree, the helpers do what x86 does: `minps`/`maxps` return the second operand when either is NaN or both are zero, and a float-to-integer conversion that is NaN or out of range gives the x86 "integer indefinite" (the smallest signed value) instead of ARM's saturated result. The recompiled code is built with `-ffp-contract=off`, because a compiler that fuses a multiply and an add into one ARM `fmadd` rounds once instead of twice and gives a different result from the console.

AVX, AVX2, FMA, F16C, BMI1 and BMI2, the VEX-encoded extensions the PS5's Zen 2 CPU has:

- every SSE instruction above in its VEX form, with three operands and on 256-bit `ymm` registers. The two 128-bit halves are computed separately with the same helpers, because almost every 256-bit instruction works on each half on its own;
- the instructions that cross the halves: `vperm2f128`/`vperm2i128`, `vpermq`, `vpermpd`, `vpermd`, `vpermps`, `vinsertf128`/`vinserti128`, `vextractf128`/`vextracti128`, the broadcasts, the widening conversions (`vpmovzx*`, `vpmovsx*`, `vcvtps2pd`, `vcvtdq2pd`) and the narrowing ones (`vcvtpd2ps`, `vcvtpd2dq`, `vcvttpd2dq`);
- `vpermilps`, `vpermilpd`, `vpblendd`, the variable shifts (`vpsllv*`, `vpsrlv*`, `vpsravd`), masked loads and stores (`vmaskmov*`, `vpmaskmov*`, which touch only the selected lanes, as on the CPU), `vptest`, `vtestps`, `vtestpd`, `vzeroupper` and `vzeroall`;
- all FMA forms (`vfmadd`, `vfmsub`, `vfnmadd`, `vfnmsub`, `vfmaddsub`, `vfmsubadd`, with the `132`, `213` and `231` operand orders), computed with `std::fma`, which rounds once like the CPU and compiles to ARM's `fmadd`;
- F16C (`vcvtph2ps`, `vcvtps2ph` with all four rounding modes), done in software so the result is exact on any host;
- BMI1 and BMI2 (`andn`, `bextr`, `blsi`, `blsmsk`, `blsr`, `bzhi`, `mulx`, `pdep`, `pext`, `rorx`, `sarx`, `shlx`, `shrx`) with their flags.

The upper half of each `ymm` register lives in its own local (`h0` … `h15`) next to `v0` … `v15`. A function only gets these locals when it uses VEX instructions; plain SSE code leaves the upper halves alone, exactly as the CPU does. A VEX instruction that writes an `xmm` register clears the upper half, as on the CPU.

Not translated yet: the gathers (`vgather*`, `vpgather*`), whose memory operand indexes with a vector register, `vmpsadbw`, the SSE4.2 string instructions (`pcmpestri` and relatives) and `crc32`.

Anything else becomes a call to `rx::Unimplemented`, which stops with the instruction's text, and `rx --report` counts them by mnemonic.

Not modelled yet: the MXCSR rounding mode and its flush-to-zero and denormals-are-zero bits (everything runs round-to-nearest), floating-point exception flags, and the exact results of `rcpps`, `rcpss`, `rsqrtps` and `rsqrtss`. These four are approximations whose last bits differ between CPU models; `rx` returns the exact reciprocal for now. Code that refines them with a Newton step can end one bit away from the console's result.

`ud2`, `int3` and `hlt` stop the guest with a trap (`rx::Trap`). The report counts them apart from the instructions without a translation, since a compiler emits `ud2` for code it knows is unreachable.

### Dreaming Sarah

The first title's executable is 7,538 functions and 706,897 instructions, which the unwind table covers except for 112 bytes before the entry point and the PLT at the end of the code segment. Every instruction has a translation, with 5,122 traps. It uses no x87, and like code compiled for the PS5's Zen 2 it uses the AVX (VEX) forms. Split into 32 parts it is 127 MB of C++, and every part compiles for ARM64 at `-O2`. Most parts take 17 to 40 seconds and about 300 MB; six parts with the largest functions take 1.5 to 8 minutes, and the slowest, with several functions of 200 to 800 KB of C++, takes 16 minutes and 1 GB. All 33 files take 30 minutes on two cores.

## Testing

Three sets of C functions cover the translated instructions:

- `tests/Functions.c`: arithmetic in every width, loops, signed and unsigned division, 128-bit products and sums, shifts, a `switch` compiled to a jump table and a function with two of them, recursion, calls, comparisons, bit scans, arrays, structs, strings and a linked list;
- `tests/Floats.c`: float and double arithmetic, every comparison including NaN, conversions both ways, `min` and `max` with NaN and signed zeros, square roots, polynomials and rounding;
- `tests/Vectors.c`: loops that the compiler vectorizes (`-O3 -ftree-vectorize -msse4.2`) over floats, doubles and 8-, 16- and 32-bit integers, with saturation, averages, conversions, widening sums and reversed copies;
- `tests/Bridges.c`, with the native side in `tests/BridgeHost.cpp`: the guest library calls functions of the test program through its PLT, with eight integer arguments, thirteen mixed integer and floating-point arguments, structs of every System V class by value and as results, a large struct through the hidden pointer, callbacks (an insertion sort calling a guest comparator, a callback with nine arguments, a callback that takes and returns structs), guest-to-host-to-guest-to-host nesting, host function pointers passed and returned, variadic calls with arguments in registers and on the stack, and a `va_list` built by the guest. Swapping two argument registers or dropping the return-address slot in the bridges makes the test fail;
- `tests/Atomics.c`: every atomic builtin in every width, compare-and-swap that succeeds and fails, `cmpxchg16b`, fences, and inline assembly for the locked forms compilers rarely emit (`lock inc`, `neg`, `not`, `adc`, `sbb`, `xadd`, `bts`, `cmpxchg8b`, a split lock). `rx_atomic_threads` runs on four threads at once, natively and then recompiled, incrementing shared counters with locked instructions, compare-and-swap loops and a 128-bit compare-and-swap, and updating plain data under a spinlock released with an ordinary store. The final memory must match. With the atomics replaced by plain read-modify-write, the test fails at the first counter;
- `rx_integer_split` runs the `tests/Functions.c` cases again from a translation split into three parts;
- `rx_integer_image` and `rx_bridge_image` run the integer and bridge cases on a copy of the test library placed by `rx_image` and linked into the test program, instead of on the library the harness loads. With the import slots of the bridge image set to zero, the first bridge case branches to address 0;
- `tests/UnwindFunctions.cmake`: strips the section headers from the integer test library and checks that every function its symbol table lists is found again from the unwind table;
- `tests/Sse4a.c`: `insertq` and `extrq` with immediate and register fields, written as raw bytes. Intel CPUs lack SSE4a, so the harness compares the recompiled function with a portable C reference in the same library: a case written `name=reference` runs `reference` natively and `name` recompiled;
- `tests/Avx.c`: the same kinds of loops vectorized for AVX2, plus functions written with intrinsics so that each cross-half permute, broadcast, insert, extract, variable shift, masked load and store, FMA form, F16C conversion and BMI instruction runs at least once.

The test builds each set as an x86-64 shared library, recompiles that library with `rx`, then runs each function both natively and recompiled with the same 400 inputs (random values and edge cases such as 0, -1 and the smallest signed values) and compares the results, the memory each one changed, `rsp` and the callee-saved registers. The harness takes the functions to run on its command line; a `:bytes`, `:floats` or `:pointers` suffix gives the function a buffer filled with random bytes or floats, `:threads` runs it on four threads sharing one zeroed buffer, and `--require=avx2,fma,f16c,bmi2` skips the test (exit code 77, which CTest reports as skipped) on a CPU without those features. It needs an x86-64 Linux machine, where the native run is possible:

```
cmake -S core/recompiler -B build-rx -G Ninja
cmake --build build-rx
ctest --test-dir build-rx
```

All 62 functions match in every run with the test libraries built at each of `-O0`, `-O1`, `-O2`, `-O3` and `-Os`, with `-msse2`, with `-msse4.2`, and with `-mavx2 -mfma -mf16c -mbmi2`. The last makes the compiler use the VEX forms for all the integer, float and SSE tests too, so each instruction is checked in both encodings. The generated C++ also compiles for ARM64 (`clang --target=aarch64`). (With only SSE2, `floor`, `ceil` and `nearbyint` become calls into libm, which needs the library bridges in step 3, so `rx_f_round` runs only with SSE4.1 or later.) Measured on x86-64, a loop with no calls runs at about native speed (1.0–1.1× native time), and a recursive function takes about 5× native time, because of the register writes and reloads at every call.

## Next

1. **Run Dreaming Sarah with its data on Linux**, then on iOS: fix what it reaches next, convert the guest function pointers that libraries read from guest data, and bridge the exports with no prototype.
2. **Non-local control flow and guest threads**: user contexts, fibers and C++ exceptions through recompiled frames, `__tls_get_addr` for modules, and guest stacks of the size libkernel asks for. libc and libkernel already work on the guest context ([IOS](IOS.md#where-the-port-stands)).
3. **x87**: translate the x87 instructions that `long double` code uses, as `double`.
4. **Faster calls**: pass the argument and return registers in host registers instead of through the context.
5. **The remaining vector gaps**, when a game needs them: gathers, MXCSR rounding modes and flush-to-zero, and the SSE4.2 string instructions.
