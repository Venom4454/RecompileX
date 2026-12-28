# libSceAgcDriver

## add Functional

- [PRAGMATA storage-image traffic](../../../core/libs/prx/libSceAgcDriver/Graphics/src/Texture.cpp) (libSceAgcDriver) - resident images skip refresh transfers only when epochs, write stamps, pending writes and content proofs establish unchanged guest data. Physical reports show high direct upload/partial write-back traffic but do not include cache create/hit/eviction counts or upload-reason breakdown. Do not suppress changed bytes or pending GPU results to reduce transfer totals. Close with same-scene evidence that separates guest writes/DCC changes, cache churn, image residency, GPU-idle time and rendering correctness.
