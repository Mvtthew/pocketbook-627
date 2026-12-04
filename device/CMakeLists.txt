cmake_minimum_required(VERSION 3.13)
project(pbmonitor C)

# OFF = device build (use the PocketBook SDK toolchain file).
# ON  = host build (macOS/Linux, system libcurl, unit tests).
option(PBM_HOST "Build for the host (tests, hostcli) instead of the device" OFF)
set(PBM_DATA_DIR "/mnt/ext1/pbmonitor" CACHE STRING "Device data directory")

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_EXTENSIONS ON)   # gnu99
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -std=gnu99 -Wall -Wextra")
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -O2")   # Release brings its own -O3
endif()
add_definitions(-DPBM_DATA_DIR="${PBM_DATA_DIR}")

set(SRC ${CMAKE_CURRENT_SOURCE_DIR}/src)
set(TP  ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# A missing source is an error (it used to be skipped while jobs landed).
function(pbm_existing out)
  set(res "")
  foreach(f ${ARGN})
    if(EXISTS ${f})
      list(APPEND res ${f})
    else()
      message(FATAL_ERROR "pbmonitor: missing source ${f}")
    endif()
  endforeach()
  set(${out} ${res} PARENT_SCOPE)
endfunction()

# Sources (see docs/plan-v2.md section 0), listed explicitly.
pbm_existing(CORE_SOURCES
  ${SRC}/config.c
  ${SRC}/log.c
  ${SRC}/state.c
  ${SRC}/image.c
  ${SRC}/replay.c
  ${SRC}/shared.c
  ${SRC}/uipolicy.c
  ${SRC}/net.c
  ${TP}/cJSON.c)
pbm_existing(LAYOUT_SOURCES ${SRC}/layout.c ${SRC}/chart.c ${SRC}/icon.c)
pbm_existing(APP_SOURCES
  ${SRC}/main.c
  ${SRC}/ui.c
  ${SRC}/widgets.c
  ${SRC}/platform.c)

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

if(PBM_HOST)
  find_package(CURL REQUIRED)
  set(PBM_CURL_LIBS CURL::libcurl)
else()
  find_library(PBM_CURL_LIB curl)
  if(PBM_CURL_LIB)
    set(PBM_CURL_LIBS ${PBM_CURL_LIB})
  else()
    message(WARNING "pbmonitor: libcurl not found in the SDK sysroot")
    set(PBM_CURL_LIBS "")
  endif()
endif()

# --- core library (no InkView) -------------------------------------------
set(PBM_HAVE_CORE OFF)
set(CORE_ALL ${CORE_SOURCES})
if(PBM_HOST)
  list(APPEND CORE_ALL ${LAYOUT_SOURCES})   # host tests need layout too
endif()
if(CORE_ALL)
  add_library(pbm_core STATIC ${CORE_ALL})
  target_include_directories(pbm_core PUBLIC ${SRC} ${TP})
  target_link_libraries(pbm_core PUBLIC ${PBM_CURL_LIBS} Threads::Threads m)
  set(PBM_HAVE_CORE ON)
endif()

if(PBM_HOST)
  # --- host: unit tests + hostcli ----------------------------------------
  # -DPBM_SANITIZE=address (ASan+UBSan) or thread (TSan), host only.
  set(PBM_SANITIZE "" CACHE STRING "Host sanitizer: address, thread or empty")
  if(PBM_SANITIZE STREQUAL "address")
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=address,undefined)
  elseif(PBM_SANITIZE STREQUAL "thread")
    add_compile_options(-fsanitize=thread -g)
    add_link_options(-fsanitize=thread)
  elseif(PBM_SANITIZE)
    message(FATAL_ERROR "PBM_SANITIZE must be address, thread or empty")
  endif()
  enable_testing()
  file(GLOB PBM_TESTS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.c)
  foreach(t ${PBM_TESTS})
    get_filename_component(name ${t} NAME_WE)
    add_executable(${name} ${t})
    target_include_directories(${name} PRIVATE ${SRC} ${TP}
      ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    if(PBM_HAVE_CORE)
      target_link_libraries(${name} PRIVATE pbm_core)
    endif()
    add_test(NAME ${name} COMMAND ${name}
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/tests)
  endforeach()

  set(HOSTCLI ${CMAKE_CURRENT_SOURCE_DIR}/tools/hostcli.c)
  if(EXISTS ${HOSTCLI} AND PBM_HAVE_CORE)
    add_executable(pbm_hostcli ${HOSTCLI})
    target_link_libraries(pbm_hostcli PRIVATE pbm_core)
  endif()
else()
  # --- device -------------------------------------------------------------
  set(PBM_DEVICE_LIBS inkview ${PBM_CURL_LIBS} pthread dl)

  if(APP_SOURCES AND EXISTS ${SRC}/main.c AND PBM_HAVE_CORE)
    add_executable(pbmonitor.app ${APP_SOURCES} ${LAYOUT_SOURCES})
    target_include_directories(pbmonitor.app PRIVATE ${SRC} ${TP})
    target_link_libraries(pbmonitor.app PRIVATE pbm_core ${PBM_DEVICE_LIBS})
  else()
    message(STATUS "pbmonitor: src/main.c or core not there yet, "
                   "pbmonitor.app target skipped")
  endif()

  add_executable(pbspike.app spike/spike.c)
  if(NOT PBM_CURL_LIBS)
    target_compile_definitions(pbspike.app PRIVATE SPIKE_NO_CURL=1)
  endif()
  target_link_libraries(pbspike.app PRIVATE ${PBM_DEVICE_LIBS})
endif()
