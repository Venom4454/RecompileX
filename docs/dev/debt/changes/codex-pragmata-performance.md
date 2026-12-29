# libSceAgcDriver

## change Reused depth storage

- [Reused depth storage](../../../core/libs/prx/libSceAgcDriver/Graphics/src/DepthSurface.cpp) (libSceAgcDriver) - adapts upstream PR #34376: level-zero 2D storage views and one-layer 2D-array views of layer zero with matching extent and format now use one canonical depth-plane storage image, avoiding a duplicate allocation and allowing store-back through either view. Tests cover both descriptor orders and writes through both views. Other depth formats, extents, tile modes, later layers and multi-layer views retain their existing behavior; incompatible overlapping storage views can still replace one another, and device behavior is not measured on PRAGMATA.

## change Reused sparse address views

- [Sparse address draw reuse](../../../core/libs/prx/libSceAgcDriver/Graphics/src/GuestBufferMemory.cpp) (libSceAgcDriver) - adapts the immutable address-space retention direction in upstream PR #34320 and extends the local proof for a sparse view to retain and recheck its complete committed-range topology. A multi-extent view can reuse the existing address space only while every committed extent remains covered by its current import. Leading holes, missing import coverage, and any changed topology still refuse reuse. The regression changes a hole after warming a two-extent view and requires a rebuild. Lavapipe cannot validate null-address draw behavior or establish title performance.
