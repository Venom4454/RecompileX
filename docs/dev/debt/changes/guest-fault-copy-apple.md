# libc

## add Functional

- [GuestFaultCopy on Apple arm64](../../../core/libs/prx/libc/src/specifics/macos/GuestFaultCopy.cpp) (libc, Apple arm64) - the checked copies read and write title memory directly and leave a copy that faults through a `SIGSEGV`/`SIGBUS` handler, like the Linux x86-64 version. The write watch's own handler calls `Resume` too, before it resolves a read and after it fails to resolve a write, because it may be installed on top. The routine was checked for every size up to 299 bytes by interpreting its disassembly; the handler has not run on an Apple device, and `guest_fault_copy` is only registered for Linux x86-64. Intel Macs still send a `mach_vm_read_overwrite` or `mach_vm_write` message for every copy. Closes when: the test runs on Apple arm64.
