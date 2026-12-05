# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0

add_executable(sipl_frame_saver sipl_frame_saver.cpp)

target_compile_features(sipl_frame_saver PRIVATE cxx_std_20)
target_include_directories(sipl_frame_saver PRIVATE "${PROJECT_SOURCE_DIR}")

target_link_libraries(sipl_frame_saver PRIVATE
    holoscan::sipl_capture_op
    holoscan::core)

# sipl_capture_op.so carries undefined references to L4T BSP libs (nvsipl, nvscibuf, nvscisync)
# that are mounted at runtime via the holohub wrapper.
target_link_options(sipl_frame_saver PRIVATE "LINKER:--allow-shlib-undefined")

include(GNUInstallDirs)
install(TARGETS sipl_frame_saver
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    COMPONENT ${HOLOSCAN_CAMERA_EXAMPLES_INSTALL_COMPONENT})

if(HOLOSCAN_CAMERA_BUILD_TESTING)
    if(NOT TARGET GTest::gtest_main)
        find_package(GTest REQUIRED)
    endif()
    find_package(Python3 QUIET COMPONENTS Interpreter)
    if(Python3_Interpreter_FOUND)
        add_test(NAME sipl_frame_decoder
            COMMAND "${Python3_EXECUTABLE}" -m unittest tools.test_decode_sipl_frame)
        set_tests_properties(sipl_frame_decoder PROPERTIES
            WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}"
            LABELS "camera;sipl;unit"
            SKIP_RETURN_CODE 77)
    endif()
    add_executable(sipl_frame_bytes_test frame_bytes_test.cpp)
    target_compile_features(sipl_frame_bytes_test PRIVATE cxx_std_20)
    target_include_directories(sipl_frame_bytes_test PRIVATE "${PROJECT_SOURCE_DIR}")
    target_link_libraries(sipl_frame_bytes_test PRIVATE GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(sipl_frame_bytes_test
        PROPERTIES LABELS "camera;sipl;unit"
        DISCOVERY_MODE PRE_TEST)
endif()
