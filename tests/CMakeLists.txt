# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0

if(HOLOSCAN_CAMERA_BUILD_CPP)
    # The SIPL storage contract needs no BSP headers or runtime; validate it on every architecture.
    if(NOT TARGET GTest::gtest_main)
        find_package(GTest REQUIRED)
    endif()
    add_executable(test_sipl_frame_contract
        ../operators/sipl_capture_op/tests/sipl_frame_contract_test.cpp)
    target_include_directories(test_sipl_frame_contract PRIVATE "${PROJECT_SOURCE_DIR}/operators")
    target_link_libraries(test_sipl_frame_contract PRIVATE holoscan::core holoscan::sensor_io
        GTest::gtest_main)
    include(GoogleTest)
    gtest_discover_tests(test_sipl_frame_contract DISCOVERY_MODE PRE_TEST
        PROPERTIES LABELS "camera;sipl;unit")
endif()

# Installed-consumer checks require the package's installation rules.
if(NOT PKG_holoscan_camera)
    return()
endif()

set(camera_operators "")
foreach(camera_operator IN ITEMS v4l2_capture_op sipl_capture_op argus_capture_op)
    if(TARGET holoscan::${camera_operator})
        list(APPEND camera_operators ${camera_operator})
    endif()
endforeach()

# In-tree SDK tests need a completed SDK installation for external consumers.
# Standalone Camera builds already selected an installed SDK with find_package.
get_target_property(camera_core_imported holoscan::core IMPORTED)
if(NOT camera_core_imported AND COMMAND holoscan_add_installed_consumer_test)
    string(REPLACE ";" "\\;" camera_operator_targets "${camera_operators}")
    holoscan_add_installed_consumer_test(camera.installed_consumer
        SOURCE_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer"
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/installed-consumer"
        LABELS camera package
        CMAKE_ARGS
            "-DHOLOSCAN_EXTRA_BUILD_TARGETS=${camera_operator_targets}"
            "-DHOLOSCAN_EXTRA_INSTALL_COMPONENTS=holoscan-camera;holoscan-camera-cmake"
        CONFIGURE_ARGS "-DCAMERA_OPERATORS=${camera_operators}")
else()
    add_test(NAME camera.installed_consumer
        COMMAND ${CMAKE_COMMAND}
            "-DCAMERA_BINARY_DIR=${PROJECT_BINARY_DIR}"
            "-DCAMERA_CONSUMER_SOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/installed_consumer"
            "-DCAMERA_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer"
            "-DCAMERA_OPERATORS=${camera_operators}"
            "-Dholoscan_DIR=${holoscan_DIR}"
            "-DCMAKE_PREFIX_PATH=${CMAKE_PREFIX_PATH}"
            "-DCMAKE_BUILD_TYPE=$<CONFIG>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/run_installed_consumer.cmake")
    set_tests_properties(camera.installed_consumer PROPERTIES LABELS "camera;package" RUN_SERIAL TRUE)
endif()
