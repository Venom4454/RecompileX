cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(RecompileX C CXX)
    set(rxRoot ${CMAKE_CURRENT_SOURCE_DIR}/../..)
    set(rxStandalone ON)
else()
    set(rxRoot ${CMAKE_SOURCE_DIR})
    set(rxStandalone OFF)
endif()

if(NOT CMAKE_CROSSCOMPILING AND NOT TARGET Zydis)
    set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
    set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
    set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
    set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
    set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "" FORCE)
    add_subdirectory(${rxRoot}/3rdparty/zydis ${CMAKE_BINARY_DIR}/3rdparty/zydis EXCLUDE_FROM_ALL)
endif()

option(RX_RUNTIME_SHARED "Build rx_runtime as a shared library, so every library registers its bridges in one table" OFF)
option(RX_TEST_FREESTANDING "Compile recompiled test code with no system or standard library headers, as on a device without an SDK" OFF)
if(RX_RUNTIME_SHARED)
    add_library(rx_runtime SHARED src/RuntimeSupport.cpp src/Bridge.cpp src/Cpu.cpp)
else()
    add_library(rx_runtime STATIC src/RuntimeSupport.cpp src/Bridge.cpp src/Cpu.cpp)
endif()
target_include_directories(rx_runtime PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(rx_runtime PRIVATE ${CMAKE_DL_LIBS})
target_compile_features(rx_runtime PUBLIC cxx_std_20)
target_compile_options(rx_runtime INTERFACE $<$<COMPILE_LANGUAGE:CXX>:-ffp-contract=off>)
set_target_properties(rx_runtime PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    add_executable(rx_player MACOSX_BUNDLE player/Player.mm)
    set_source_files_properties(player/Player.mm PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "-xobjective-c++;-fobjc-arc")
    set_target_properties(rx_player PROPERTIES
        OUTPUT_NAME RxPlayer
        LINKER_LANGUAGE CXX
        MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/player/Info.plist)
    file(GLOB rx_player_icon_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/player/AppIcons/*.png")
    set_property(TARGET rx_player APPEND PROPERTY LINK_DEPENDS ${rx_player_icon_files})
    add_custom_command(TARGET rx_player POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_CURRENT_SOURCE_DIR}/player/AppIcons
            $<TARGET_BUNDLE_DIR:rx_player>
        COMMAND ${CMAKE_COMMAND} -E copy
            ${CMAKE_CURRENT_SOURCE_DIR}/player/RecompileXLibrary.json
            $<TARGET_BUNDLE_DIR:rx_player>/RecompileXLibrary.json
        VERBATIM)
    target_compile_features(rx_player PRIVATE cxx_std_20)
    target_link_libraries(rx_player PRIVATE "-framework UIKit" "-framework CoreGraphics" "-framework Foundation" "-framework QuartzCore")
    target_link_options(rx_player PRIVATE "LINKER:-rpath,@loader_path/Frameworks")
endif()

if(NOT CMAKE_CROSSCOMPILING)
    add_executable(rx src/main.cpp src/ElfImage.cpp src/Translator.cpp src/GuestImage.cpp src/MemoryPlan.cpp)
    target_compile_features(rx PRIVATE cxx_std_20)
    target_link_libraries(rx PRIVATE Zydis)
    add_executable(rx_image src/image_main.cpp src/GuestImage.cpp)
    target_compile_features(rx_image PRIVATE cxx_std_20)
endif()

if(rxStandalone)
    include(CTest)
endif()

function(rx_differential_test name source)
    cmake_parse_arguments(PARSE_ARGV 2 test "IMAGE;ENTRIES" "HOST;PARTS" "OPTIONS;CASES")
    add_library(rx_${name}_functions SHARED tests/${source})
    target_compile_options(rx_${name}_functions PRIVATE -fno-inline -fno-semantic-interposition -fno-tree-loop-distribute-patterns -fno-builtin
        -fno-stack-protector -fcf-protection=none -fno-omit-frame-pointer ${test_OPTIONS})
    if(test_PARTS)
        set(directory ${CMAKE_CURRENT_BINARY_DIR}/Recompiled_${name})
        set(generated ${directory}/Module.cpp)
        math(EXPR last "${test_PARTS} - 1")
        foreach(index RANGE ${last})
            string(LENGTH "${index}" digits)
            math(EXPR padding "4 - ${digits}")
            string(REPEAT "0" ${padding} zeros)
            list(APPEND generated ${directory}/Part${zeros}${index}.cpp)
        endforeach()
        if(test_ENTRIES)
            list(APPEND generated ${directory}/Entries0000.cpp)
        endif()
        add_custom_command(
            OUTPUT ${generated} ${directory}/Module.hpp
            COMMAND rx $<TARGET_FILE:rx_${name}_functions> --output-dir ${directory} --parts ${test_PARTS} --report
            DEPENDS rx rx_${name}_functions
            COMMENT "Recompiling the x86-64 ${name} test functions into ${test_PARTS} parts"
            VERBATIM)
    else()
        set(generated ${CMAKE_CURRENT_BINARY_DIR}/Recompiled_${name}.cpp)
        add_custom_command(
            OUTPUT ${generated}
            COMMAND rx $<TARGET_FILE:rx_${name}_functions> -o ${generated} --report
            DEPENDS rx rx_${name}_functions
            COMMENT "Recompiling the x86-64 ${name} test functions"
            VERBATIM)
    endif()
    add_executable(rx_${name}_differential tests/Differential.cpp ${generated})
    if(test_HOST)
        target_sources(rx_${name}_differential PRIVATE tests/${test_HOST})
        set_target_properties(rx_${name}_differential PROPERTIES ENABLE_EXPORTS ON)
    endif()
    if(test_IMAGE)
        set(image ${CMAKE_CURRENT_BINARY_DIR}/Image_${name})
        add_custom_command(
            OUTPUT ${image}/Image.s ${image}/Image.cpp
            COMMAND rx_image $<TARGET_FILE:rx_${name}_functions> -o ${image}
            DEPENDS rx_image rx_${name}_functions
            COMMENT "Writing the guest image of the x86-64 ${name} test functions"
            VERBATIM)
        target_sources(rx_${name}_differential PRIVATE ${image}/Image.s ${image}/Image.cpp)
        set_source_files_properties(${image}/Image.s PROPERTIES COMPILE_OPTIONS "-I${image}")
    endif()
    target_link_libraries(rx_${name}_differential PRIVATE rx_runtime Threads::Threads ${CMAKE_DL_LIBS})
    set(generatedOptions -O2 -w -mcx16)
    if(RX_TEST_FREESTANDING)
        list(APPEND generatedOptions -nostdinc -nostdinc++ -DRX_FREESTANDING)
        if(test_IMAGE)
            set_source_files_properties(${image}/Image.cpp PROPERTIES COMPILE_OPTIONS "-nostdinc;-nostdinc++;-DRX_FREESTANDING")
        endif()
    endif()
    set_source_files_properties(${generated} PROPERTIES COMPILE_OPTIONS "${generatedOptions}")
    add_dependencies(rx_${name}_differential rx_${name}_functions)
    add_test(NAME rx_${name} COMMAND rx_${name}_differential $<TARGET_FILE:rx_${name}_functions> ${test_CASES})
    set_tests_properties(rx_${name} PROPERTIES SKIP_RETURN_CODE 77)
endfunction()

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_package(Threads REQUIRED)
    add_executable(rx_checked_size_test tests/CheckedSize.cpp)
    target_compile_features(rx_checked_size_test PRIVATE cxx_std_20)
    add_test(NAME rx_checked_size COMMAND rx_checked_size_test)
    add_executable(rx_translation_partition_test tests/TranslationPartitionTests.cpp)
    target_include_directories(rx_translation_partition_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(rx_translation_partition_test PRIVATE cxx_std_20)
    add_test(NAME rx_translation_partition COMMAND rx_translation_partition_test)
    add_executable(rx_compilation_policy_test "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/ios/convert/tests/CompilationPolicyTests.cpp")
    target_link_libraries(rx_compilation_policy_test PRIVATE Threads::Threads)
    target_compile_features(rx_compilation_policy_test PRIVATE cxx_std_20)
    add_test(NAME rx_compilation_policy COMMAND rx_compilation_policy_test)
    add_executable(rx_native_object_test "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/ios/convert/tests/NativeObjectTests.cpp")
    target_compile_features(rx_native_object_test PRIVATE cxx_std_20)
    add_test(NAME rx_native_object COMMAND rx_native_object_test "${CMAKE_CURRENT_BINARY_DIR}/native-object-fixtures")
    add_executable(rx_compilation_cache_test "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/ios/convert/tests/CompilationCacheTests.cpp")
    target_compile_features(rx_compilation_cache_test PRIVATE cxx_std_20)
    add_test(NAME rx_compilation_cache COMMAND rx_compilation_cache_test "${CMAKE_CURRENT_BINARY_DIR}/compilation-cache-fixtures")
    add_executable(rx_task_memory_metrics_test player/tests/TaskMemoryMetrics.cpp)
    target_compile_features(rx_task_memory_metrics_test PRIVATE cxx_std_20)
    add_test(NAME rx_task_memory_metrics COMMAND rx_task_memory_metrics_test)
    add_executable(rx_thread_use_test player/tests/ThreadUse.cpp)
    target_compile_features(rx_thread_use_test PRIVATE cxx_std_20)
    add_test(NAME rx_thread_use COMMAND rx_thread_use_test)
    if(UNIX)
        add_executable(rx_unknown_target_diagnostic_test tests/UnknownTargetDiagnostic.cpp)
        target_link_libraries(rx_unknown_target_diagnostic_test PRIVATE rx_runtime)
        target_compile_features(rx_unknown_target_diagnostic_test PRIVATE cxx_std_20)
        set_target_properties(rx_unknown_target_diagnostic_test PROPERTIES ENABLE_EXPORTS ON)
        add_test(NAME rx_unknown_target_diagnostic COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/UnknownTargetDiagnostic.py" $<TARGET_FILE:rx_unknown_target_diagnostic_test>)
    endif()
    add_executable(rx_guest_image_imports_test tests/GuestImageImports.cpp src/GuestImage.cpp)
    target_include_directories(rx_guest_image_imports_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(rx_guest_image_imports_test PRIVATE cxx_std_20)
    add_executable(rx_guest_image_host tests/GuestImageHost.cpp src/GuestImage.cpp)
    target_include_directories(rx_guest_image_host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(rx_guest_image_host PRIVATE cxx_std_20)
    add_test(NAME rx_translation_streaming COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/TranslationStreaming.py" $<TARGET_FILE:rx>
        --guest-image-test $<TARGET_FILE:rx_guest_image_imports_test>)
    add_test(NAME rx_guest_image_streaming COMMAND Python3::Interpreter
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/GuestImageStreaming.py" $<TARGET_FILE:rx_guest_image_host>)
    add_executable(rx_display_mode_test tests/DisplayMode.cpp)
    target_compile_features(rx_display_mode_test PRIVATE cxx_std_20)
    add_test(NAME rx_display_mode COMMAND rx_display_mode_test)
    add_executable(rx_livecontainer_tweaks_test tests/LiveContainerTweaks.cpp)
    target_compile_features(rx_livecontainer_tweaks_test PRIVATE cxx_std_20)
    add_test(NAME rx_livecontainer_tweaks COMMAND rx_livecontainer_tweaks_test)
endif()

if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND UNIX AND NOT APPLE)
    find_program(RX_OBJCOPY NAMES llvm-objcopy objcopy)
    if(RX_OBJCOPY)
        add_test(NAME rx_unwind_functions COMMAND ${CMAKE_COMMAND} -DRX=$<TARGET_FILE:rx> -DOBJCOPY=${RX_OBJCOPY}
            -DLIBRARY=$<TARGET_FILE:rx_integer_functions> -DWORK=${CMAKE_CURRENT_BINARY_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/UnwindFunctions.cmake)
    endif()
    rx_differential_test(integer Functions.c
        OPTIONS -O2 -fno-tree-vectorize
        CASES rx_arithmetic rx_mixed_widths rx_loop_sum rx_gcd rx_signed_division rx_wide_multiply rx_shifts rx_switch rx_fibonacci rx_calls
            rx_compare rx_bits rx_array_sum:bytes rx_records:bytes rx_string_length:bytes rx_linked_list:pointers rx_struct_copy:bytes rx_carry_chain rx_double_shift rx_strings:bytes rx_struct_copies:bytes rx_cpu_state rx_byte_swaps rx_two_switches)
    add_library(rx_address_limit_functions SHARED tests/AddressLimit.c)
    target_compile_options(rx_address_limit_functions PRIVATE -O2 -fcf-protection=none)
    add_test(NAME rx_address_limit COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/AddressLimit.py"
        $<TARGET_FILE:rx> $<TARGET_FILE:rx_address_limit_functions>)
    add_library(rx_memory_plan_functions SHARED tests/MemoryPlan.c)
    target_compile_options(rx_memory_plan_functions PRIVATE -O2 -fcf-protection=none)
    add_test(NAME rx_memory_plan COMMAND Python3::Interpreter "${CMAKE_CURRENT_SOURCE_DIR}/tests/MemoryPlan.py"
        $<TARGET_FILE:rx> $<TARGET_FILE:rx_memory_plan_functions> "${rxRoot}/tools/ios/convert/memory-plans")
    enable_language(ASM)
    rx_differential_test(integer_split Functions.c
        PARTS 3
        OPTIONS -O2 -fno-tree-vectorize
        CASES rx_arithmetic rx_mixed_widths rx_loop_sum rx_gcd rx_signed_division rx_wide_multiply rx_shifts rx_switch rx_fibonacci rx_calls
            rx_compare rx_bits rx_array_sum:bytes rx_records:bytes rx_string_length:bytes rx_linked_list:pointers rx_struct_copy:bytes rx_carry_chain rx_double_shift rx_strings:bytes rx_struct_copies:bytes rx_cpu_state rx_byte_swaps rx_two_switches)
    rx_differential_test(float Floats.c
        OPTIONS -O2 -fno-tree-vectorize -fno-math-errno -msse4.1
        CASES rx_f_arithmetic rx_f_compare rx_f_convert rx_f_min_max rx_f_sqrt_abs rx_f_polynomial rx_f_round rx_f_mixed)
    rx_differential_test(vector Vectors.c
        OPTIONS -O3 -ftree-vectorize -ffast-math -mno-recip -msse4.2
        CASES rx_v_saxpy:floats rx_v_int32:bytes rx_v_bytes:bytes rx_v_int16:bytes rx_v_float_math:floats rx_v_convert:bytes rx_v_widen:bytes
            rx_v_reverse:bytes rx_v_double:floats rx_v_minpos)
    rx_differential_test(avx Avx.c
        OPTIONS -O3 -ftree-vectorize -ffast-math -mno-recip -mavx2 -mfma -mf16c -mbmi -mbmi2 -mlzcnt
        CASES --require=avx2,fma,f16c,bmi2 rx_avx_saxpy:floats rx_avx_int:bytes rx_avx_bytes:bytes rx_avx_double:floats rx_avx_convert:bytes
            rx_avx_shuffles:bytes rx_avx_integer_ops:bytes rx_avx_float_ops:floats rx_avx_masked:bytes rx_avx_halves:floats rx_avx_bmi rx_avx_bmi_flags)
    rx_differential_test(atomic Atomics.c
        OPTIONS -O2 -mcx16 -msse2
        CASES rx_atomic_fetch:bytes rx_atomic_exchange:bytes rx_atomic_bits:bytes rx_atomic_asm:bytes rx_bit_strings:bytes rx_atomic_threads:threads)
    rx_differential_test(crypto Crypto.c
        OPTIONS -O2 -maes -mpclmul
        CASES --require=aes,pclmul,sse4.2,adx rx_aes:bytes rx_carryless:bytes rx_checksum:bytes rx_carry_chains:bytes)
    rx_differential_test(crypto_vex Crypto.c
        OPTIONS -O2 -mavx -maes -mpclmul
        CASES --require=avx,aes,pclmul,sse4.2,adx rx_aes:bytes rx_carryless:bytes)
    rx_differential_test(bridge Bridges.c
        HOST BridgeHost.cpp
        OPTIONS -O2
        CASES rx_bridge_integers rx_bridge_floats rx_bridge_structs rx_bridge_sort:bytes rx_bridge_callbacks rx_bridge_pointers rx_bridge_variadic rx_bridge_forward)
    rx_differential_test(bridge_image Bridges.c
        IMAGE
        HOST BridgeHost.cpp
        OPTIONS -O2
        CASES rx_bridge_integers rx_bridge_floats rx_bridge_structs rx_bridge_sort:bytes rx_bridge_callbacks rx_bridge_pointers rx_bridge_variadic rx_bridge_forward)
    rx_differential_test(sse4a Sse4a.c
        OPTIONS -O2
        CASES rx_sse4a=rx_sse4a_reference)
    rx_differential_test(entries Entries.c
        OPTIONS -O2
        CASES rx_entries rx_entries_loop)
    rx_differential_test(entries_split Entries.c
        ENTRIES
        PARTS 2
        OPTIONS -O2
        CASES rx_entries rx_entries_loop)
    rx_differential_test(jump Jumps.c
        OPTIONS -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
        CASES rx_jump_basic rx_jump_zero rx_jump_saved rx_jump_signal)
    rx_differential_test(jump_split Jumps.c
        PARTS 2
        OPTIONS -O2 -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0
        CASES rx_jump_basic rx_jump_zero rx_jump_saved rx_jump_signal)
    rx_differential_test(integer_image Functions.c
        IMAGE
        OPTIONS -O2 -fno-tree-vectorize
        CASES rx_arithmetic rx_mixed_widths rx_loop_sum rx_gcd rx_signed_division rx_wide_multiply rx_shifts rx_switch rx_fibonacci rx_calls
            rx_compare rx_bits rx_array_sum:bytes rx_records:bytes rx_string_length:bytes rx_linked_list:pointers rx_struct_copy:bytes rx_carry_chain rx_double_shift rx_strings:bytes rx_struct_copies:bytes rx_cpu_state rx_byte_swaps rx_two_switches)
endif()
