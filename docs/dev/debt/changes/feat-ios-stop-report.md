# TechnicalDebt

## add Functional

- [StopReport](../../tools/ios/stop-report/StopReport.cpp) (iOS stop report tweak) - The report shows the guest registers saved at the thread's last call into a library. If translated code raised the error itself, they describe an earlier call. The code addresses on the stack can include old return addresses, and callers without a frame pointer are missing from the frame chain. A stack overflow in a thread with a library fault handler still ends without a report. Closes when: the runtime records the guest address of the failing instruction and unwinds with the game's `.eh_frame`.
