# recompiler

## add Functional

- [LoadsApplicationAreaEnd](../../../core/recompiler/src/Translator.cpp) (recompiler, iPhone conversions) - Only a 64-bit `mov` of exactly `0xfc00000000` is moved to `0x8400000000`. The limit in data, in shifted or page-number form, or a fixed address below it stays, and mapping there still stops the game. The new value suits pools of 48 to 78 GiB below the limit: a smaller pool starts above the arena, and a pool filled from the top or beyond about 16 GiB runs out of address space. Closes when: the limit depends on the pool's size at run time, or guest addresses are translated.
