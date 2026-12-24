cmake_minimum_required(VERSION 3.20.2 FATAL_ERROR)
cmake_policy(SET CMP0091 NEW)
project(openzl_jni_native LANGUAGES C CXX)

if(OPENZL_JNI_EXPECTED_CLASSIFIER)
    if(NOT OPENZL_JNI_EXPECTED_CLASSIFIER STREQUAL "linux_amd64"
            OR NOT CMAKE_SYSTEM_NAME STREQUAL "Linux"
            OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$"
            OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "The local native build requires a Linux x86-64 target for linux_amd64")
    endif()
endif()

if(WIN32)
  # Match the prebuilt protobuf package on GitHub Actions Windows.
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(OPENZL_BUILD_TESTS OFF CACHE BOOL "Don't build OpenZL tests" FORCE)
set(OPENZL_BUILD_BENCHMARKS OFF CACHE BOOL "Don't build OpenZL benchmarks" FORCE)
set(OPENZL_BUILD_MODE opt CACHE STRING "OpenZL build mode" FORCE)
set(OPENZL_BUILD_TOOLS ON CACHE BOOL "Build OpenZL tools for JNI" FORCE)
set(OPENZL_BUILD_PROTOBUF_TOOLS ON CACHE BOOL "Build OpenZL protobuf tooling for JNI" FORCE)

include(FetchContent)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/release-version.txt")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/cmake/release-version.txt" OPENZL_JNI_VERSION)
string(STRIP "${OPENZL_JNI_VERSION}" OPENZL_JNI_VERSION)
if(NOT OPENZL_JNI_VERSION MATCHES "^((0|[1-9][0-9]*)\\.(0|[1-9][0-9]*)\\.(0|[1-9][0-9]*))-[1-9][0-9]*$")
  message(FATAL_ERROR "Expected MAJOR.MINOR.PATCH-N in cmake/release-version.txt, got '${OPENZL_JNI_VERSION}'")
endif()
set(OPENZL_VERSION "${CMAKE_MATCH_1}")

# CMake and Maven independently derive the same identity from the binding sources.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
file(GLOB CONFIGURE_ID_FILES CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/cmake/*.cmake"
    "${PROJECT_SOURCE_DIR}/JNI/*.c"
    "${PROJECT_SOURCE_DIR}/JNI/*.cpp"
    "${PROJECT_SOURCE_DIR}/JNI/*.h")
file(GLOB_RECURSE CONFIGURE_ID_SUBFILES CONFIGURE_DEPENDS
    "${PROJECT_SOURCE_DIR}/JNI/compressor/*"
    "${PROJECT_SOURCE_DIR}/JNI/generated/*.h"
    "${PROJECT_SOURCE_DIR}/JNI/protobuf/*"
    "${PROJECT_SOURCE_DIR}/JNI/openzl-jni/src/main/java/*.java")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${CONFIGURE_ID_FILES} ${CONFIGURE_ID_SUBFILES}
    "${PROJECT_SOURCE_DIR}/scripts/build_identity.py")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/scripts/build_identity.py"
    --cpp "${CMAKE_CURRENT_BINARY_DIR}/openzl_build_identity.h"
    COMMAND_ERROR_IS_FATAL ANY)

FetchContent_Declare(
  openzl
  GIT_REPOSITORY https://github.com/meta/openzl.git
  GIT_TAG v${OPENZL_VERSION}
  GIT_SHALLOW TRUE
  GIT_PROGRESS TRUE
  GIT_SUBMODULES ""        
  GIT_SUBMODULES_RECURSE TRUE
  PATCH_COMMAND ${CMAKE_COMMAND} -DOPENZL_SOURCE_DIR=<SOURCE_DIR> -P ${PROJECT_SOURCE_DIR}/cmake/patch_openzl_windows_xgboost.cmake
)
FetchContent_MakeAvailable(openzl)

# Keep the private arena query in the same translation unit as ZL_DCtx_s.
set_source_files_properties("${openzl_SOURCE_DIR}/src/openzl/decompress/decompress2.c"
    TARGET_DIRECTORY openzl PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(openzl PRIVATE "${PROJECT_SOURCE_DIR}/JNI/OpenZLDecoderBudget.c")

include("${PROJECT_SOURCE_DIR}/cmake/patch_openzl_protobuf_context.cmake")

if(WIN32 AND TARGET xgboost_external AND TARGET xgboost AND TARGET dmlc)
    foreach(OPENZL_XGBOOST_TARGET xgboost dmlc)
        get_target_property(OPENZL_XGBOOST_LOCATION ${OPENZL_XGBOOST_TARGET} IMPORTED_LOCATION)
        get_filename_component(OPENZL_XGBOOST_LIB_DIR "${OPENZL_XGBOOST_LOCATION}" DIRECTORY)
        add_custom_command(
            OUTPUT "${OPENZL_XGBOOST_LOCATION}"
            COMMAND ${CMAKE_COMMAND}
                -DOUTPUT_FILE=${OPENZL_XGBOOST_LOCATION}
                -DLIB_DIR=${OPENZL_XGBOOST_LIB_DIR}
                -DLIB_NAME=${OPENZL_XGBOOST_TARGET}
                -P ${PROJECT_SOURCE_DIR}/cmake/copy_first_existing.cmake
            DEPENDS xgboost_external
            VERBATIM)
        list(APPEND OPENZL_XGBOOST_IMPORTS "${OPENZL_XGBOOST_LOCATION}")
    endforeach()
    add_custom_target(openzl_xgboost_imports DEPENDS ${OPENZL_XGBOOST_IMPORTS})
endif()

find_package(JNI REQUIRED)
find_package(protobuf CONFIG REQUIRED)
if(TARGET custom_parsers AND TARGET pytorch_model_parser)
    target_link_libraries(custom_parsers pytorch_model_parser)
endif()

set(OPENZL_JNI_DIR ${PROJECT_SOURCE_DIR}/JNI)

add_library(openzl_jni SHARED
    ${OPENZL_JNI_DIR}/DictionarySupport.cpp
    ${OPENZL_JNI_DIR}/OpenZLAdvanced.cpp
    ${OPENZL_JNI_DIR}/OpenZLCompressor.cpp
    ${OPENZL_JNI_DIR}/OpenZLNative.cpp
    ${OPENZL_JNI_DIR}/OpenZLNativeSupport.cpp
    ${OPENZL_JNI_DIR}/OpenZLProtobuf.cpp
    ${OPENZL_JNI_DIR}/protobuf/StructuredProto.cpp
    ${OPENZL_JNI_DIR}/compressor/OpenZLCompressorArrays.cpp
    ${OPENZL_JNI_DIR}/compressor/OpenZLCompressorDirect.cpp
    ${OPENZL_JNI_DIR}/compressor/OpenZLCompressorMetadata.cpp
    ${OPENZL_JNI_DIR}/compressor/OpenZLCompressorNumeric.cpp
)
set_target_properties(openzl_jni PROPERTIES
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/cli"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/cli"
)
if(WIN32)
    set_target_properties(openzl_jni PROPERTIES PREFIX "")
endif()
target_include_directories(openzl_jni PRIVATE
    ${PROJECT_BINARY_DIR}/include
    ${PROJECT_SOURCE_DIR}/include
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}
    ${openzl_SOURCE_DIR}
    ${openzl_SOURCE_DIR}/include
    ${openzl_SOURCE_DIR}/tools
    ${openzl_BINARY_DIR}/include
    ${openzl_BINARY_DIR}/tools
    ${CMAKE_CURRENT_BINARY_DIR}
    ${OPENZL_JNI_DIR}
    ${JNI_INCLUDE_DIRS}
)
target_link_libraries(openzl_jni PRIVATE
    openzl_cpp
    custom_parsers
    sddl_profile
    sddl_compiler_lib
    tools_io
    tools_training
    utils
    arg
    protobuf_serializer
    protobuf::libprotobuf
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Keep the five LD_PRELOAD targets in scripts/validation/Native*Faults.cpp
    # interposable. Match C++ Itanium prefixes to allow for STL and ABI tags.
    set(jni_dynamic_list "${CMAKE_CURRENT_BINARY_DIR}/jni-interposable.list")
    file(CONFIGURE OUTPUT "${jni_dynamic_list}" CONTENT [=[
{
    ZL_CCtx_resetParameters;
    ZL_CCtx_setDataArena;
    ZL_SDDL_setupProfile;
    _ZNK6openzl10Compressor15serializeToJson*;
    _ZN6openzl8training5trainE*;
};
]=] @ONLY)
    set_property(TARGET openzl_jni APPEND PROPERTY LINK_DEPENDS "${jni_dynamic_list}")
    target_link_options(openzl_jni PRIVATE
        "LINKER:-Bsymbolic-functions" "LINKER:--dynamic-list=${jni_dynamic_list}")
endif()
if(WIN32)
    target_link_libraries(openzl_jni PRIVATE xgboost dmlc xgboost dmlc)
endif()
if(WIN32 AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    target_link_options(openzl_jni PRIVATE LINKER:/force:multiple)
endif()
if(WIN32 AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_link_options(openzl_jni PRIVATE -static-libgcc -static-libstdc++ -static)
endif()
if(TARGET openzl_xgboost_imports)
    add_dependencies(openzl_jni openzl_xgboost_imports)
endif()

# Record the selected compiler for runtime notice collection.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/native-compiler.txt" CONTENT "${CMAKE_CXX_COMPILER}\n")

# Native-only fixture exercises cache admission without exporting JNI test hooks.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(Threads REQUIRED)
    add_executable(decoder_budget_test EXCLUDE_FROM_ALL
        scripts/validation/DecoderBudgetFixture.c
        scripts/validation/DecoderBudgetTest.cpp)
    target_include_directories(decoder_budget_test PRIVATE "${PROJECT_SOURCE_DIR}/JNI")
    target_link_libraries(decoder_budget_test PRIVATE openzl_cpp openzl Threads::Threads)
endif()
