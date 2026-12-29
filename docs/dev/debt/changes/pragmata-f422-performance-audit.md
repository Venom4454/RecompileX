# libSceAgcDriver

## add Sparse BDA reuse across committed runs

- [Address-space reuse](../../../core/libs/prx/libSceAgcDriver/Graphics/src/GuestBufferMemory.cpp) only reuses a direct sparse cut when one committed range covers its exposed prefix. Multiple committed extents remain a performance miss: the address table must represent each extent and hole, then revalidate range topology and import identity. Removing the rejection without that representation could expose unmapped guest memory. Closes when: same-GPU tests cover disjoint committed runs, holes, mutations and draw output with Vulkan validation enabled.
