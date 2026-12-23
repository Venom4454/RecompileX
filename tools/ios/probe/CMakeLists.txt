cmake_minimum_required(VERSION 3.20)
project(RxProbe LANGUAGES CXX)

set(relinker "${CMAKE_CURRENT_SOURCE_DIR}/../../../core/relinker")
add_library(probe_image STATIC Probe.cpp Signature.cpp IpaArchive.cpp GamePackage.cpp LinkInputs.cpp PkgInspector.cpp PlaintextExtractionSelfTest.cpp "${relinker}/elfpatcher/src/macos/MacOsCodeSignature.cpp")
target_include_directories(probe_image PRIVATE "${relinker}/domain/include" "${relinker}/elfpatcher/include")
target_compile_features(probe_image PUBLIC cxx_std_20)
target_link_libraries(probe_image PUBLIC z)

if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    enable_language(OBJCXX)
    add_library(RxReference SHARED Reference.cpp)
    set_target_properties(RxReference PROPERTIES
        FRAMEWORK TRUE
        MACOSX_FRAMEWORK_IDENTIFIER "com.recompilex.RxProbe.RxReference"
        MACOSX_FRAMEWORK_BUNDLE_NAME "RxReference"
        MACOSX_FRAMEWORK_BUNDLE_VERSION "1"
        MACOSX_FRAMEWORK_SHORT_VERSION_STRING "1.0"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.recompilex.RxProbe.RxReference"
        XCODE_ATTRIBUTE_GCC_SYMBOLS_PRIVATE_EXTERN NO)
    add_executable(RxProbe MACOSX_BUNDLE Main.mm)
    add_dependencies(RxProbe RxReference)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(rx_self_test_resource_dir "${CMAKE_CURRENT_BINARY_DIR}/plaintext-self-test")
    set(rx_self_test_fixture "${rx_self_test_resource_dir}/RecompileX-Plaintext-CNT-self-test.cnt")
    set(rx_self_test_member_manifest "${rx_self_test_fixture}.sha256")
    set(rx_self_test_manifest "${rx_self_test_fixture}.selftest-manifest")
    add_custom_command(OUTPUT "${rx_self_test_fixture}" "${rx_self_test_member_manifest}" "${rx_self_test_manifest}"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/create-synthetic-cnt-fixture.py" --replace-existing "${rx_self_test_fixture}"
        DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/create-synthetic-cnt-fixture.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pkg_inspector.py"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../tools/tests/test_unwrap_self.py"
        VERBATIM)
    set_source_files_properties("${rx_self_test_fixture}" "${rx_self_test_manifest}"
        PROPERTIES GENERATED TRUE MACOSX_PACKAGE_LOCATION ".")
    target_sources(RxProbe PRIVATE "${rx_self_test_fixture}" "${rx_self_test_manifest}")
    set_target_properties(RxProbe PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER "$(PRODUCT_BUNDLE_IDENTIFIER)"
        MACOSX_BUNDLE_BUNDLE_NAME "RxProbe"
        MACOSX_BUNDLE_BUNDLE_VERSION "1"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "1.0"
        XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.recompilex.RxProbe"
        XCODE_ATTRIBUTE_GENERATE_INFOPLIST_FILE YES
        XCODE_ATTRIBUTE_INFOPLIST_KEY_UIApplicationSceneManifest_Generation YES
        XCODE_ATTRIBUTE_INFOPLIST_KEY_UIFileSharingEnabled YES
        XCODE_ATTRIBUTE_INFOPLIST_KEY_LSSupportsOpeningDocumentsInPlace YES
        XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "@executable_path/Frameworks"
        XCODE_EMBED_FRAMEWORKS RxReference
        XCODE_EMBED_FRAMEWORKS_CODE_SIGN_ON_COPY YES
        XCODE_ATTRIBUTE_INFOPLIST_KEY_UILaunchScreen_Generation YES
        XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES
        OBJCXX_STANDARD 20)
    target_link_libraries(RxProbe PRIVATE probe_image "-framework UIKit" "-framework Foundation" "-framework UniformTypeIdentifiers" "-framework CoreGraphics")
    set(RX_LLVM_IOS_PREFIX "" CACHE PATH "LLVM, clang and lld for iOS from tools/ios/build-llvm-ios.sh; adds on-device compiling")
    if(RX_LLVM_IOS_PREFIX)
        set(rx_root "${CMAKE_CURRENT_SOURCE_DIR}/../../..")
        set(rx_toolchain_dir "${rx_root}/tools/ios/toolchain")
        set(rx_embedded "${CMAKE_CURRENT_BINARY_DIR}/EmbeddedHeaders.cpp")
        file(GLOB rx_headers CONFIGURE_DEPENDS "${rx_root}/core/recompiler/include/rx/*.hpp")
        add_custom_command(OUTPUT "${rx_embedded}"
            COMMAND "${CMAKE_COMMAND}" "-DRX_HEADER_DIR=${rx_root}/core/recompiler/include/rx" "-DRX_OUTPUT=${rx_embedded}"
                -P "${rx_toolchain_dir}/EmbedHeaders.cmake"
            DEPENDS ${rx_headers} "${rx_toolchain_dir}/EmbedHeaders.cmake" VERBATIM)
        set(rx_cc1as "${rx_root}/3rdparty/llvm-project/clang/tools/driver/cc1as_main.cpp")
        add_library(rx_toolchain STATIC "${rx_toolchain_dir}/Toolchain.cpp" "${rx_embedded}" "${rx_cc1as}")
        target_include_directories(rx_toolchain PUBLIC "${rx_toolchain_dir}")
        target_include_directories(rx_toolchain SYSTEM PRIVATE "${RX_LLVM_IOS_PREFIX}/include")
        target_compile_features(rx_toolchain PUBLIC cxx_std_20)
        target_compile_options(rx_toolchain PRIVATE -fno-rtti)
        set_source_files_properties("${rx_cc1as}" PROPERTIES COMPILE_OPTIONS "-fno-exceptions;-w")
        file(GLOB rx_llvm_archives "${RX_LLVM_IOS_PREFIX}/lib/*.a")
        if(NOT rx_llvm_archives)
            message(FATAL_ERROR "RX_LLVM_IOS_PREFIX has no libraries: ${RX_LLVM_IOS_PREFIX}")
        endif()
        target_link_libraries(rx_toolchain PUBLIC ${rx_llvm_archives})
        target_link_libraries(RxProbe PRIVATE rx_toolchain)
        target_compile_definitions(RxProbe PRIVATE RXPROBE_TOOLCHAIN=1)
        set(ANYPS5_RELINKER_CLI OFF CACHE BOOL "" FORCE)
        add_subdirectory("${rx_root}/core/relinker" relinker EXCLUDE_FROM_ALL)
        set(ZYDIS_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
        set(ZYDIS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(ZYDIS_BUILD_MAN OFF CACHE BOOL "" FORCE)
        set(ZYDIS_BUILD_DOXYGEN OFF CACHE BOOL "" FORCE)
        set(ZYDIS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(ZYDIS_BUILD_SHARED_LIB OFF CACHE BOOL "" FORCE)
        set(ZYDIS_FEATURE_ENCODER OFF CACHE BOOL "" FORCE)
        add_subdirectory("${rx_root}/3rdparty/zydis" zydis EXCLUDE_FROM_ALL)
        add_library(rx_convert STATIC "${rx_root}/tools/ios/convert/Convert.cpp"
            "${rx_root}/tools/ios/convert/ConversionJournal.cpp"
            "${rx_root}/tools/ios/convert/LinkedGameRecovery.cpp"
            "${rx_root}/tools/ios/convert/SelfUnwrap.cpp"
            "${rx_root}/core/recompiler/src/ElfImage.cpp" "${rx_root}/core/recompiler/src/Translator.cpp" "${rx_root}/core/recompiler/src/GuestImage.cpp")
        target_include_directories(rx_convert PUBLIC "${rx_root}/tools/ios/convert" "${CMAKE_CURRENT_SOURCE_DIR}" PRIVATE "${rx_root}/core/recompiler/src")
        target_compile_features(rx_convert PUBLIC cxx_std_20)
        target_link_libraries(rx_convert PUBLIC rx_toolchain probe_image relinker_core Zydis)
        target_link_libraries(RxProbe PRIVATE rx_convert)
        target_compile_definitions(RxProbe PRIVATE RXPROBE_CONVERT=1)
        set(rx_player_dir "${rx_root}/core/recompiler/player")
        add_executable(RxPlayerUpdate MACOSX_BUNDLE "${rx_player_dir}/Player.mm")
        set_target_properties(RxPlayerUpdate PROPERTIES
            OUTPUT_NAME RxPlayer
            MACOSX_BUNDLE_INFO_PLIST "${rx_player_dir}/Info.plist"
            XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "com.recompilex.player"
            XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
            XCODE_ATTRIBUTE_CLANG_ENABLE_OBJC_ARC YES
            XCODE_ATTRIBUTE_LD_RUNPATH_SEARCH_PATHS "@executable_path/Frameworks"
            OBJCXX_STANDARD 20)
        target_link_libraries(RxPlayerUpdate PRIVATE "-framework UIKit" "-framework Foundation" "-framework CoreGraphics" "-framework QuartzCore")
        add_dependencies(RxProbe RxPlayerUpdate)
        set(rx_player_update "${CMAKE_CURRENT_BINARY_DIR}/player-update/$<CONFIG>")
        add_custom_command(TARGET RxProbe POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E rm -rf "${rx_player_update}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${rx_player_update}"
            COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:RxPlayerUpdate>" "${rx_player_update}/RxPlayer"
            COMMAND "${CMAKE_COMMAND}" -E copy "${rx_player_dir}/RecompileXLibrary.json" "${rx_player_update}/RecompileXLibrary.json"
            COMMAND "${CMAKE_COMMAND}" -E rm -f "$<TARGET_BUNDLE_DIR:RxProbe>/PlayerUpdate.zip"
            COMMAND "${CMAKE_COMMAND}" -E chdir "${rx_player_update}" "${CMAKE_COMMAND}" -E tar cf "$<TARGET_BUNDLE_DIR:RxProbe>/PlayerUpdate.zip" --format=zip RxPlayer RecompileXLibrary.json)
        target_compile_definitions(RxProbe PRIVATE RXPROBE_PLAYER_UPDATE=1)
        target_sources(RxProbe PRIVATE "${RX_LLVM_IOS_PREFIX}/LLVM-LICENSE.txt")
        set_source_files_properties("${RX_LLVM_IOS_PREFIX}/LLVM-LICENSE.txt" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    endif()
else()
    add_executable(probe_host Host.cpp)
    target_link_libraries(probe_host PRIVATE probe_image)
    include(CTest)
    if(BUILD_TESTING)
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        add_executable(conversion_journal_tests "${CMAKE_CURRENT_SOURCE_DIR}/../convert/ConversionJournal.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../convert/tests/ConversionJournalTests.cpp")
        target_compile_features(conversion_journal_tests PRIVATE cxx_std_20)
        add_test(NAME conversion_journal COMMAND conversion_journal_tests)
        add_test(NAME probe_signature COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/test_probe.py" $<TARGET_FILE:probe_host>)
        add_executable(ipa_archive_tests IpaArchiveTests.cpp)
        target_link_libraries(ipa_archive_tests PRIVATE probe_image)
        add_test(NAME ipa_archive COMMAND ipa_archive_tests)
        add_executable(ipa_archive_host IpaArchiveHost.cpp)
        target_link_libraries(ipa_archive_host PRIVATE probe_image)
        add_test(NAME ipa_archive_malformed COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/test_ipa_archive.py" $<TARGET_FILE:ipa_archive_host>)
        add_executable(game_package_host GamePackageHost.cpp)
        target_sources(game_package_host PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../convert/LinkedGameRecovery.cpp")
        target_link_libraries(game_package_host PRIVATE probe_image)
        add_test(NAME game_package COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/test_game_package.py" $<TARGET_FILE:game_package_host>)
        add_executable(link_inputs_host LinkInputsHost.cpp)
        target_link_libraries(link_inputs_host PRIVATE probe_image)
        add_test(NAME link_inputs COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/test_link_inputs.py" $<TARGET_FILE:link_inputs_host>)
        add_executable(pkg_inspector_host PkgInspectorHost.cpp)
        target_link_libraries(pkg_inspector_host PRIVATE probe_image)
        add_test(NAME pkg_inspector COMMAND Python3::Interpreter
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pkg_inspector.py" $<TARGET_FILE:pkg_inspector_host>)
    endif()
endif()
