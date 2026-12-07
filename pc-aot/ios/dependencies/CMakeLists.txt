# Public dependency closure for an iPhoneOS application. No game inputs are read.
cmake_minimum_required(VERSION 3.24)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  project(SkyrimIOSDependencies LANGUAGES C CXX)
endif()
string(TOLOWER "${CMAKE_OSX_SYSROOT}" _ios_sdk)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOT _ios_sdk MATCHES "iphoneos")
  message(FATAL_ERROR "Dependencies require the Apple iPhoneOS SDK; macOS/simulator are not substitutes")
endif()
if(NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
  message(FATAL_ERROR "Set CMAKE_OSX_ARCHITECTURES=arm64")
endif()
get_filename_component(_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(_deps_root "${_root}/local/ios-dependencies-build15")
if(NOT "$ENV{SKYRIM_IOS_DEPS_ROOT}" STREQUAL "")
  set(_deps_root "$ENV{SKYRIM_IOS_DEPS_ROOT}")
endif()
set(SKYRIM_IOS_DEPS_PREFIX "${_deps_root}/prefix" CACHE PATH "Prepared iPhoneOS static dependencies")
set(SKYDREAM_SOURCE_DIR "${_root}/vendor/skydream" CACHE PATH "Public Skydream source checkout")

# This is an already-built iPhoneOS prefix outside the SDK. Do not re-root
# its absolute path below the SDK as CMake's iOS search defaults would do.
find_package(SDL2 CONFIG REQUIRED GLOBAL
  PATHS "${SKYRIM_IOS_DEPS_PREFIX}/lib/cmake/SDL2"
  NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
if(NOT TARGET SDL2::SDL2-static OR NOT TARGET SDL2::SDL2main)
  message(FATAL_ERROR "The dependency prefix must provide static SDL2 and its UIKit SDL2main entry point")
endif()
find_package(Threads REQUIRED GLOBAL)

function(_skyrim_import_archive target basename)
  set(_path "${SKYRIM_IOS_DEPS_PREFIX}/lib/lib${basename}.a")
  if(NOT EXISTS "${_path}")
    message(FATAL_ERROR "Missing iPhoneOS archive: ${_path}; run build-dependencies.sh on macOS")
  endif()
  add_library(${target} STATIC IMPORTED GLOBAL)
  set_target_properties(${target} PROPERTIES IMPORTED_LOCATION "${_path}"
    INTERFACE_INCLUDE_DIRECTORIES "${SKYRIM_IOS_DEPS_PREFIX}/include")
endfunction()
_skyrim_import_archive(skyrim_vkd3d_shader vkd3d-shader)
_skyrim_import_archive(skyrim_moltenvk MoltenVK)
target_link_libraries(skyrim_vkd3d_shader INTERFACE m Threads::Threads)
foreach(_lib avformat avcodec swresample swscale avutil)
  _skyrim_import_archive(skyrim_${_lib} ${_lib})
endforeach()
add_library(skyrim_ffmpeg INTERFACE)
target_link_libraries(skyrim_ffmpeg INTERFACE skyrim_avformat skyrim_avcodec
  skyrim_swresample skyrim_swscale skyrim_avutil m Threads::Threads)
target_compile_definitions(skyrim_ffmpeg INTERFACE LB_HAVE_FFMPEG)
# FFmpeg's Darwin configure probes these unconditionally, including with
# --disable-autodetect. Match the static closure recorded in its pkg-config files.
foreach(_framework CoreFoundation CoreMedia CoreVideo CoreAudio)
  target_link_libraries(skyrim_ffmpeg INTERFACE "$<LINK_LIBRARY:FRAMEWORK,${_framework}>")
endforeach()

# Keep the patched public DXVK source list authoritative without editing vendor
# or producing an embedded dylib. Its checked-in SPIR-V headers need no shader tool.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(_dxvk "${CMAKE_CURRENT_BINARY_DIR}/public-dxvk")
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/prepare_dxvk.py"
  --source "${SKYDREAM_SOURCE_DIR}/third_party/dxvk" --output "${_dxvk}"
  RESULT_VARIABLE _dxvk_prepare_result)
if(NOT _dxvk_prepare_result EQUAL 0)
  message(FATAL_ERROR "Pinned public DXVK adapter preparation failed")
endif()
file(READ "${_dxvk}/CMakeLists.txt" _dxvk_cmake)
string(REGEX MATCH "add_library\\(dxvk_d3d9 SHARED[^)]*\\)" _declaration "${_dxvk_cmake}")
if(NOT _declaration)
  message(FATAL_ERROR "Upstream DXVK declaration changed; review the static source-list adapter")
endif()
string(REGEX REPLACE "^add_library\\(dxvk_d3d9 SHARED[ \r\n\t]*" "" _sources "${_declaration}")
string(REGEX REPLACE "\\)$" "" _sources "${_sources}")
separate_arguments(_sources UNIX_COMMAND "${_sources}")
list(TRANSFORM _sources PREPEND "${_dxvk}/")
add_library(dxvk_d3d9 STATIC ${_sources})
if(SKYRIM_IOS_ENB)
  set(_grade_src "${_root}/experiments/d3d9-present-grade")
  find_program(_glslang NAMES glslangValidator glslang REQUIRED NO_CMAKE_FIND_ROOT_PATH)
  find_program(_spirv_val NAMES spirv-val REQUIRED NO_CMAKE_FIND_ROOT_PATH)
  set(_grade_dir "${CMAKE_CURRENT_BINARY_DIR}/present-grade")
  # The generator publishes the complete directory by rename. Hash inputs so
  # both CMake configure passes can reuse it and edits get a fresh directory.
  set(_grade_inputs "${_grade_src}/prepare.py" "${_grade_src}/warm_grade.glsl"
                    "${_grade_src}/preset_lut.glsl" "${_grade_src}/preset_lut.inc"
                    "${_dxvk}/src/dxvk/dxvk_swapchain_blitter.cpp" "${_glslang}" "${_spirv_val}")
  set(_grade_hashes "")
  foreach(_input IN LISTS _grade_inputs)
    file(SHA256 "${_input}" _hash)
    string(APPEND _grade_hashes "${_hash}")
  endforeach()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_grade_inputs})
  string(SHA256 _grade_key "${_grade_hashes}")
  set(_grade_dir "${_grade_dir}/${_grade_key}")
  if(NOT EXISTS "${_grade_dir}")
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${_grade_src}/prepare.py"
      --dxvk "${_dxvk}" --output "${_grade_dir}" --glslang "${_glslang}" --spirv-val "${_spirv_val}"
      COMMAND_ERROR_IS_FATAL ANY)
  endif()
  include("${_grade_src}/staged_host.cmake")
  skyrim_trial_present_grade(dxvk_d3d9 "${_dxvk}" "${_grade_dir}")
endif()
target_sources(dxvk_d3d9 PRIVATE "${CMAKE_CURRENT_LIST_DIR}/pipeline_cache.cpp")
target_include_directories(dxvk_d3d9 PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
# Both modes retain shader/serialization/toolchain and runtime OS/GPU checks.
# The opt-in reuse identity accepts only explicitly reviewed observation files;
# an unknown revision falls back to the full identity, never a permissive hit.
execute_process(COMMAND xcrun --sdk iphoneos --show-sdk-build-version
  RESULT_VARIABLE _cache_sdk_result OUTPUT_VARIABLE _cache_sdk_build
  OUTPUT_STRIP_TRAILING_WHITESPACE)
execute_process(COMMAND "${CMAKE_CXX_COMPILER}" --version
  RESULT_VARIABLE _cache_compiler_result OUTPUT_VARIABLE _cache_compiler_build
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _cache_sdk_result EQUAL 0 OR NOT _cache_compiler_result EQUAL 0
    OR _cache_sdk_build STREQUAL "" OR _cache_compiler_build STREQUAL "")
  message(FATAL_ERROR "Pipeline cache toolchain identity could not be verified")
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_LIST_DIR}/pipeline_cache_namespace.py"
  --root "${_root}" --compiler "${CMAKE_CXX_COMPILER_VERSION};${_cache_compiler_build}"
  --sdk "${CMAKE_OSX_SYSROOT};${_cache_sdk_build}" --target "${CMAKE_OSX_DEPLOYMENT_TARGET}"
  RESULT_VARIABLE _cache_identity_result OUTPUT_VARIABLE _cache_identities
  OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT _cache_identity_result EQUAL 0)
  message(FATAL_ERROR "Pipeline cache source identity could not be verified")
endif()
string(JSON _cache_namespace GET "${_cache_identities}" strict)
string(JSON _cache_reuse_namespace GET "${_cache_identities}" reuse)
string(JSON _cache_reuse_reviewed GET "${_cache_identities}" reviewed)
string(JSON _cache_input_count LENGTH "${_cache_identities}" inputs)
math(EXPR _cache_last_input "${_cache_input_count}-1")
foreach(_index RANGE ${_cache_last_input})
  string(JSON _cache_input GET "${_cache_identities}" inputs ${_index})
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_root}/${_cache_input}")
endforeach()
target_compile_definitions(dxvk_d3d9 PRIVATE
  "SKYRIM_PIPELINE_CACHE_NAMESPACE=\"${_cache_namespace}\""
  "SKYRIM_PIPELINE_CACHE_REUSE_NAMESPACE=\"${_cache_reuse_namespace}\""
  "SKYRIM_PIPELINE_CACHE_REUSE_REVIEWED=${_cache_reuse_reviewed}")
enable_language(OBJC)
add_library(skyrim_performance STATIC "${_root}/ios/runtime-port/performance_metrics.c"
  "${_root}/ios/runtime-port/water_probe.cpp"
  "${_root}/ios/runtime-port/lock_metrics.c"
  "${_root}/ios/runtime-port/device_policy.c" "${_root}/ios/runtime-port/device_platform.m"
  "${_root}/ios/runtime-port/display_timing_core.c" "${_root}/ios/runtime-port/display_timing.m"
  "${_root}/ios/runtime-port/cpu_sample_core.c" "${_root}/ios/runtime-port/cpu_sampler.m"
  "${_root}/ios/runtime-port/present_pacing_core.c")
target_compile_features(skyrim_performance PRIVATE c_std_11 cxx_std_17)
target_compile_options(skyrim_performance PRIVATE -O2 "$<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>")
target_include_directories(skyrim_performance PUBLIC "${_root}/ios/runtime-port")
set_target_properties(dxvk_d3d9 PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(dxvk_d3d9 PUBLIC cxx_std_17)
target_include_directories(dxvk_d3d9 PRIVATE "${_dxvk}/generated"
  "${_dxvk}/include" "${_dxvk}/src/util" "${_dxvk}/src/dxvk"
  "${_dxvk}/src/d3d9" "${_dxvk}/src/dxso" "${_dxvk}/src/wsi"
  "${_dxvk}/src/spirv" "${_dxvk}/src/vulkan")
target_include_directories(dxvk_d3d9 PUBLIC "${_dxvk}/include/native/directx"
  "${_dxvk}/include/native/windows" "${_dxvk}/include/native"
  "${SKYRIM_IOS_DEPS_PREFIX}/include")
target_compile_definitions(dxvk_d3d9 PRIVATE NOMINMAX _WIN32_WINNT=0xa00
  DXVK_NATIVE DXVK_WSI_SDL2 _FILE_OFFSET_BITS=64 SKYRIM_IOS_RENDER_SUBMISSION=1)
target_compile_options(dxvk_d3d9 PRIVATE -O2
  "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstdint>"
  "$<$<COMPILE_LANGUAGE:CXX>:SHELL:-include cstring>"
  -Wno-deprecated-declarations -fvisibility=default)
target_link_libraries(dxvk_d3d9 PUBLIC SDL2::SDL2-static Threads::Threads skyrim_performance)

add_library(skyrim_ios_dependencies INTERFACE)
target_link_libraries(skyrim_ios_dependencies INTERFACE dxvk_d3d9
  skyrim_ffmpeg skyrim_vkd3d_shader skyrim_moltenvk)
target_include_directories(skyrim_ios_dependencies INTERFACE
  "${SKYRIM_IOS_DEPS_PREFIX}/include/vkd3d")
foreach(_framework Metal Foundation QuartzCore CoreGraphics IOSurface UIKit)
  target_link_libraries(skyrim_moltenvk INTERFACE "$<LINK_LIBRARY:FRAMEWORK,${_framework}>")
endforeach()
target_link_libraries(skyrim_moltenvk INTERFACE c++ skyrim_performance)
# SDL's UIKit Vulkan backend resolves this symbol via dlsym(RTLD_DEFAULT).
# Pull it from the archive and retain/export it through application dead stripping.
target_link_options(skyrim_ios_dependencies INTERFACE
  "LINKER:-u,_vkGetInstanceProcAddr" "LINKER:-export_dynamic")
