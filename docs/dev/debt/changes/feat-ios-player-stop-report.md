# recompiler

## add Functional

- [DescribeGuestStop](../../../core/recompiler/player/GuestStop.hpp) (iOS player) - The report shows the guest registers saved at the thread's last call into a library. If translated code raised the error itself, they describe an earlier call, and callers without a frame pointer are missing from the chain. Closes when: the runtime records the guest address of the failing instruction and unwinds with the game's `.eh_frame`.
