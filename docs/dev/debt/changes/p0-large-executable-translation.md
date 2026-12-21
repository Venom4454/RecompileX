# recompiler

## add large-function and guest-image memory

- [FunctionEmitter](../../../core/recompiler/src/Translator.cpp) - translation now streams completed functions to disk, but the decoded instruction vector for one function is still retained through analysis and emission. `ReadGuestImage` also materializes the full virtual span between load segments after translation. Large-function and large-image peak memory have not been validated on iPhone; a caught allocation failure does not guarantee recovery from iOS memory-pressure termination. Closes when representative large-function and large-image synthetic workloads complete with measured bounded peak memory on iPhone without losing function or instruction coverage.
