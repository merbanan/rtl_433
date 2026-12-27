########################################################################
# ESP-IDF component, included by the top-level CMakeLists.txt
########################################################################
# See README.md in this directory. Everything for ESP-IDF is here, the sources
# in src/ are built without changes.

set(R433_DIR "${CMAKE_CURRENT_LIST_DIR}/../..")
file(GLOB R433_SRCS "${R433_DIR}/src/*.c" "${R433_DIR}/src/devices/*.c")

idf_component_register(
    SRCS ${R433_SRCS} "${CMAKE_CURRENT_LIST_DIR}/compat_esp.c" "${CMAKE_CURRENT_LIST_DIR}/rtl_433_esp.c"
    INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
    PRIV_INCLUDE_DIRS "${R433_DIR}/include" "${CMAKE_CURRENT_LIST_DIR}"
    PRIV_REQUIRES pthread lwip esp_netif freertos log vfs)

target_compile_definitions(${COMPONENT_LIB} PRIVATE
    THREADS _GNU_SOURCE
    MG_ENABLE_FILESYSTEM=1 MG_ENABLE_HTTP_CGI=0 MG_ENABLE_DIRECTORY_LISTING=0 MG_ENABLE_BROADCAST=1
    # mg_broadcast() sends one sdr_event_t, the default 8 KB message is on the stack of every caller
    MG_CTL_MSG_MESSAGE_SIZE=64
    # the demodulator state has buffers of this many samples, the default does not fit in RAM
    "MAXIMAL_BUF_LENGTH=(16 * 16384)")
if(CONFIG_LWIP_IPV6)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE MG_ENABLE_IPV6=1)
endif()

# uint32_t is unsigned long here, so the "%u" formats warn, and ESP-IDF has -Werror
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -Wno-format -Wno-error
    -include "${CMAKE_CURRENT_LIST_DIR}/compat_esp.h")
set_source_files_properties("${R433_DIR}/src/rtl_433.c" PROPERTIES COMPILE_DEFINITIONS "main=rtl_433_main")

# With the esp_rtl_sdr driver in the build, rtlsdr_esp.c takes the place of librtlsdr.
# Not in PRIV_REQUIRES: ESP-IDF reads that before it knows the components of the build.
idf_build_get_property(R433_BUILD_COMPONENTS BUILD_COMPONENTS)
if("esp_rtl_sdr" IN_LIST R433_BUILD_COMPONENTS)
    idf_component_optional_requires(PRIVATE esp_rtl_sdr)
    target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/rtlsdr_esp.c")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE RTLSDR)
endif()
