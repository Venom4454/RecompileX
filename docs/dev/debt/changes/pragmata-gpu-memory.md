# libSceAgcDriver

## add Functional

- [Timestamp allocation fallback visibility](../../../core/libs/prx/libSceAgcDriver/Graphics/src/Recorder.cpp) (libSceAgcDriver) - application retry observes direct vkCreateQueryPool errors only. MoltenVK may return success then fall back internally while allocating timestamp resources; the current counters cannot identify that internal cause. Correlate direct-create counts and driver diagnostics on the same device before changing query-pool policy. Closes when: a physical trace ties the fallback to an observable application or MoltenVK allocation result. Labels: gpu no-test
