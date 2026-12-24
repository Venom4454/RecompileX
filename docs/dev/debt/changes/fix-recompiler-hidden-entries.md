# recompiler

## add Functional

- [DiscoverEntries](../../../core/recompiler/src/Translator.cpp) (recompiler) - Recovers direct transfer targets and code pointers the function table lacks, but skips an address inside a function with an unwind entry when only a pointer names it (a computed goto or a function under a wrong unwind range), does not follow jumps into the middle of an instruction, and cannot see addresses the guest computes; those still stop in `UnknownTarget`. Recovered entries dispatch through `HostLookup`, which takes a shared lock per call. Closes when: a title needs one of these, or the function table is built from all entry kinds and may change cached objects.
