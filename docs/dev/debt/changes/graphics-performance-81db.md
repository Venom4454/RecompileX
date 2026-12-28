# libSceAgcDriver

## add Multi-record indirect mesh draws

- [Draw.cpp](../../../core/libs/prx/libSceAgcDriver/Graphics/src/Draw.cpp) (libSceAgcDriver) - mesh indirect draws stay on the CPU path except for the supported single-record case; current mesh argument generation and `MeshArguments.comp` produce one argument record/address. Do not change only the Vulkan draw count. A GPU path needs per-record guest argument addresses, restart data and layer limits with matching shader ABI. Closes when count, count-buffer, base-instance/base-vertex, draw-index and restart cases pass same-GPU Vulkan validation without new errors.
