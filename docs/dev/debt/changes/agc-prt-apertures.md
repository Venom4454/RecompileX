# libSceAgcDriver

## add Functional

- [PRT apertures](../../../core/libs/prx/libSceAgcDriver/Graphics/src/GuestBufferMemory.cpp) (libSceAgcDriver): pages without memory inside a `sceKernelSetPrtAperture` range read as zeros through buffer addresses. If the ranges hold more than 8 GiB without memory, only 64 MiB on each side of mapped memory do. A read farther away gives zeros too, but a program that needs no wave operations ends that thread. Stores are dropped. Images and buffers bound with a descriptor follow their own rules. Closes when: every address in an aperture is served.
- [Memory mapped while the GPU works](../../../core/libs/prx/libSceAgcDriver/Graphics/src/BdaResources.cpp) (libSceAgcDriver): the console's GPU sees a new mapping at once. Here work uses the address table from when it was recorded, so it reads zeros in pages mapped later, and the log says so. On macOS and iOS reads of title memory without a mapping are accepted outside the apertures as well (`APS5_UNMAPPED_READS_ZERO`); the console's behaviour there is not measured. Closes when: work that has not started takes new mappings into its table.
