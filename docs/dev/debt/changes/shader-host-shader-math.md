# libSceAgcDriver

## add Functional

- [Host shader math](../../../core/libs/prx/libSceAgcDriver/Execution/src/VulkanDevice.cpp) (libSceAgcDriver) - With `APS5_HOST_SHADER_MATH` the GPU decides the sign and payload of NaN results, the order of -0 and +0 in min and max, f32 denormals, and the last bits of log2, sin, cos and unorm conversions. A program that reads NaN bits or denormals as integers gets other values than on the console. Conversions from f32 to f16 with round toward zero keep the console's rounding. The mode is off by default, and no Apple GPU has run it yet.
