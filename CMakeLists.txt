# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.20)
project(avatarc VERSION 0.1.0 LANGUAGES CXX)
set_source_files_properties(
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c
    PROPERTIES LANGUAGE CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(avatarc_lib
    src/molang.cpp
    src/query.cpp
    src/controller.cpp
    src/geometry.cpp
    src/to_bedrock.cpp
    src/skinpack.cpp
    src/preview.cpp
    src/project.cpp
    src/project_paths.cpp
    src/project_helpers.cpp
    src/project_controllers.cpp
    src/figura_to_ysm.cpp
    src/figura_to_ysm_post.cpp
    src/cpm_to_models.cpp
    src/scene_ir.cpp
    src/mpm_convert.cpp
    src/nbs_convert.cpp
    src/model_convert.cpp
    src/optimize.cpp
    third_party/miniz/miniz.c
    third_party/miniz/miniz_tdef.c
    third_party/miniz/miniz_tinfl.c
    third_party/miniz/miniz_zip.c
)
if(WIN32)
    target_link_libraries(avatarc_lib PUBLIC windowscodecs ole32)
endif()
target_include_directories(avatarc_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz
)
target_include_directories(avatarc_lib SYSTEM PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/CLI11/include
)

add_executable(avatarc src/main.cpp)
target_link_libraries(avatarc PRIVATE avatarc_lib)
if(MINGW)
    target_link_options(avatarc PRIVATE -static -static-libgcc -static-libstdc++ -municode)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(avatarc_tests
        tests/test_main.cpp
        tests/test_molang.cpp
        tests/test_controller.cpp
        tests/test_geometry_export.cpp
        tests/test_project.cpp
        tests/test_regressions.cpp
        tests/test_skinpack.cpp
        tests/test_formats.cpp
        tests/test_optimize.cpp
    )
    target_link_libraries(avatarc_tests PRIVATE avatarc_lib)
    if(MINGW)
        target_link_options(avatarc_tests PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    add_test(NAME avatarc_tests COMMAND avatarc_tests)
endif()
