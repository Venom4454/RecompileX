# libSceAgcDriver

## add Functional

- [AGC graphics memory-pressure and cache retirement](../../../core/libs/prx/libSceAgcDriver/Graphics/src/WorkingSetRoom.cpp) (libSceAgcDriver) - cooldown override samples process-available memory every 50 ms at most and requests existing safe release when the 768 MiB reserve is crossed. A host policy test does not establish iOS GPU behavior; deferred resources stay referenced until queue-safe completion. Superseded clean storage arrays are retired eagerly, while dirty and in-flight resources are preserved. Same-device Vulkan validation and player measurements remain required.
