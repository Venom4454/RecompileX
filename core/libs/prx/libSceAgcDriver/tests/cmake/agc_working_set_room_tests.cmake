add_test_executable(agc_working_set_room_tests EXCLUDE_FROM_ALL tests/WorkingSetRoom.cpp)
target_include_directories(agc_working_set_room_tests PRIVATE ${LIBS_INCLUDE_DIR} ${CMAKE_SOURCE_DIR}/core/shader/recompiler ${ANYPS5_VULKAN_HEADERS_INCLUDE_DIR} ${ANYPS5_SPIRV_HEADERS_INCLUDE_DIR})
target_link_libraries(agc_working_set_room_tests PRIVATE libSceAgcDriver libc)
set_target_properties(agc_working_set_room_tests PROPERTIES CXX_EXTENSIONS OFF)
configure_windows_unwind(agc_working_set_room_tests)

if(BUILD_TESTING)
    set_target_properties(agc_working_set_room_tests PROPERTIES EXCLUDE_FROM_ALL OFF)
    add_test(NAME agc_working_set_room COMMAND agc_working_set_room_tests)
    if(WIN32)
        set_tests_properties(agc_working_set_room PROPERTIES ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:$<TARGET_FILE_DIR:libc>")
    endif()
endif()
