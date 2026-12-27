# libSceAgcDriver

## add Functional

- [Very large compute programs](../../../core/libs/prx/libSceAgcDriver/Execution/src/VulkanDevice.cpp) (libSceAgcDriver): the first dispatch of a program waits until its pipeline is built. On an iPhone a program of 480,000 SPIR-V words takes about 23 seconds and one of 1.3 million is expected to take minutes. The title stands still meanwhile, and the iOS player only shows how long it has waited. `APS5_ASYNC_DRAW_COMPILE` would skip the dispatch instead, which leaves its results out of the picture. Closes when: programs of this size are translated into much less code or built before the title needs them.
