# recompiler

## add Large executable conversion scalability

- [Large-executable translation and current limits](../RECOMPILER.md#large-executable-translation-and-current-limits) (recompiler) - host synthetic fixtures show streamed decode and guest-image generation, but Apple/iPhone behavior remains unverified. Dense 16 MiB synthetic code emitted 204 MB of source and a 25.5 MB largest unit; large Clang/LLD memory and storage remain unmeasured. `CompileAll` copies embedded headers into each worker VFS. The physical PRAGMATA termination after `translate...` remains unexplained. Closes when the full toolchain build's persisted report and physical conversion establish the failing stage and advance through native link.
