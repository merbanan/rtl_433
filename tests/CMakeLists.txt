########################################################################
# Compile test cases
########################################################################
add_executable(data-test data-test.c ../src/output_file.c ../src/term_ctl.c)

target_link_libraries(data-test data)

add_test(data-test data-test)

add_executable(pulse-detect-test pulse-detect-test.c)
target_link_libraries(pulse-detect-test r_433)
if(UNIX)
    target_link_libraries(pulse-detect-test m)
endif()
add_test(pulse-detect-test pulse-detect-test)

add_executable(psk-demod-test psk-demod-test.c)
target_link_libraries(psk-demod-test r_433)
if(UNIX)
    target_link_libraries(psk-demod-test m)
endif()
add_test(psk-demod-test psk-demod-test)

# Sends valid, changed, and random messages to all decoders.
# Memory errors and undefined behavior are found with a Debug build.
add_executable(decoder-fuzz-test decoder-fuzz-test.c)
target_link_libraries(decoder-fuzz-test r_433 ${SDR_LIBRARIES} ${NET_LIBRARIES} "${CMAKE_THREAD_LIBS_INIT}")
if(UNIX)
    target_link_libraries(decoder-fuzz-test m)
endif()
add_test(decoder-fuzz-test decoder-fuzz-test ${CMAKE_CURRENT_SOURCE_DIR}/decoder-fuzz-codes.txt 20)
set_tests_properties(decoder-fuzz-test PROPERTIES ENVIRONMENT "UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1")

add_executable(fft-test fft-test.c ../src/fft.c)
add_test(fft-test fft-test)

add_executable(baseband-test baseband-test.c ../src/baseband.c ../src/logger.c)

if(UNIX)
target_link_libraries(baseband-test m)
endif()

#add_test(baseband-test baseband-test)

########################################################################
# Define and build all unit tests
########################################################################
# target_compile_definitions was only added in CMake 2.8.11
add_definitions(-D_TEST)
foreach(testSrc bitbuffer.c fileformat.c optparse.c bit_util.c r_util.c abuf.c aes.c lora.c)
    get_filename_component(testName ${testSrc} NAME_WE)

    # Note that r_util.c needs compat_time.c shims
    add_executable(test_${testName} ../src/${testSrc} ../src/compat_time.c)

    add_test(${testName}_test test_${testName})
endforeach(testSrc)

# lora.c has a test main but uses the production FFT and CRC helpers.
target_link_libraries(test_lora r_433)

add_executable(test_lora_fm lora-fm-test.c)
target_link_libraries(test_lora_fm r_433)
add_test(lora_fm_test test_lora_fm)

########################################################################
# Define integration tests
########################################################################
add_test(rtl_433_help ../src/rtl_433 -h)
add_test(lora_fft_demod_option ../src/rtl_433 -Y lora-fft -h)
add_test(lora_fm_demod_option ../src/rtl_433 -Y lora-fm -h)
add_test(flex_decoder_help ../src/rtl_433 -X)
# Flex spec keys that need a value are rejected without one.
add_test(flex_decoder_missing_values bash -c
    "for key in n name m modulation match preamble decode_uart symbol_zero symbol_one symbol_sync; do \
        ../src/rtl_433 -X n=name,m=OOK_PWM,s=100,l=200,r=1000,$key 2>&1 | grep -q 'Bad flex spec' || exit 1; \
    done")
add_test(flex_decoder bash -c
    "touch empty_file.cu8 && \
    ../src/rtl_433 \
        -X n=name,m=FSK_PCM,s=10,l=10,r=10240 \
        -r empty_file.cu8")
# Borrowed from: https://github.com/merbanan/rtl_433/pull/786#issuecomment-410513334
add_test(flex_decoder_w_getter bash -c
    "touch empty_file.cu8 && \
    ../src/rtl_433 \
        -X 'n=name,m=FSK_PCM,s=10,l=10,r=10240,get=@20:{12}0x7f:status:[10:pir 14:open 7:close 11:tamper 0xf:battery_low]' \
        -r empty_file.cu8")
# Borrowed from: https://github.com/merbanan/rtl_433/pull/1532#issue-728103584
add_test(flex_decoder_w_getter_and_format_specifier bash -c
    "touch empty_file.cu8 && \
    ../src/rtl_433 \
        -X 'n=name,m=FSK_PCM,s=10,l=10,r=10240,get=@2:{32}:code:%x' \
        -r empty_file.cu8")

# A value missing from a full map (16 entries) is reported as a number.
add_test(flex_decoder_w_full_getter_map
    ../src/rtl_433
    -F json
    -X "n=name,m=OOK_PWM,s=100,l=200,r=1000,get=@0:{8}:code:[0:v0 1:v1 2:v2 3:v3 4:v4 5:v5 6:v6 7:v7 8:v8 9:v9 10:v10 11:v11 12:v12 13:v13 14:v14 15:v15]"
    -y {8}ff)
set_tests_properties(flex_decoder_w_full_getter_map PROPERTIES
    PASS_REGULAR_EXPRESSION "\"code\" : 255"
    FAIL_REGULAR_EXPRESSION "runtime error")
# A map with more entries than slots is rejected.
add_test(flex_decoder_w_oversized_getter_map
    ../src/rtl_433
    -F json
    -X "n=name,m=OOK_PWM,s=100,l=200,r=1000,get=@0:{8}:code:[0:v0 1:v1 2:v2 3:v3 4:v4 5:v5 6:v6 7:v7 8:v8 9:v9 10:v10 11:v11 12:v12 13:v13 14:v14 15:v15 16:v16 17:v17 18:v18 19:v19 20:v20 21:v21 22:v22 23:v23 24:v24 25:v25 26:v26 27:v27 28:v28 29:v29 30:v30 31:v31 32:v32]"
    -y {8}ff)
set_tests_properties(flex_decoder_w_oversized_getter_map PROPERTIES
    PASS_REGULAR_EXPRESSION "map has more than 32 entries")

# Atlantic HP 270 CH, synthetic Manchester frames with example IDs.
add_test(atlantic_hp270_request
    ../src/rtl_433 -R 432 -F json
    -y {400}9999656965a556665555695556565959556a656965955a5955556a555556555555556a65555955555a595a5a656559996a6a)
set_tests_properties(atlantic_hp270_request PROPERTIES
    PASS_REGULAR_EXPRESSION "Atlantic-HP270CH.*Request.*Eco.*target_temperature_C. : 50.000.*P2.*LO.*CHECKSUM")
add_test(atlantic_hp270_reply44
    ../src/rtl_433 -R 432 -F json
    -y {720}9999656965a55996555569555a5a65655595656655965555555569aa5556569a55596956555555a95559696555555969555969665555599a55596a695559555555556a5a6aaa6a69555a6aa95a5555555555565659595a666a6a)
set_tests_properties(atlantic_hp270_reply44 PROPERTIES
    PASS_REGULAR_EXPRESSION "Atlantic-HP270CH.*Reply.*temperature_C. : 41.100.*upper_temperature_C. : -1.000.*compressor. : 1.*electric. : 0.*fan. : 1.*CHECKSUM")
add_test(atlantic_hp270_reply48
    ../src/rtl_433 -R 432 -F json
    -y {784}9999656965a559a6555569555a5a65655595656655a65555555569aa555955955555695655556aa555556965555569a9555569665556659a55596a695556555a5a696a5a555566a955556aa95a55555555556a6a55566a9955555656595956696a6a)
set_tests_properties(atlantic_hp270_reply48 PROPERTIES
    PASS_REGULAR_EXPRESSION "Atlantic-HP270CH.*Reply.*temperature_C. : 52.000.*outlet_temperature_C. : 45.900.*electric. : 1.*CHECKSUM")
# Same request with a corrupt checksum. Only the raw flex decoder should report it.
add_test(atlantic_hp270_bad_checksum
    ../src/rtl_433 -R 432 -F json
    -X n=raw,m=FSK_PCM,s=104,l=104,r=2000
    -y {400}9999656965a556665555695556565959556a656965955a5955556a555556555555556a65555955555a595a5a6565599a6a6a)
set_tests_properties(atlantic_hp270_bad_checksum PROPERTIES
    PASS_REGULAR_EXPRESSION "model. : .raw"
    FAIL_REGULAR_EXPRESSION "Atlantic-HP270CH")

# LaCrosse TX63U-IT message with bit stuffing, from a recording.
add_test(lacrosse_tx63
    ../src/rtl_433
    -R 427
    -F json
    -y {275}003fffffff0000000000000001f8f00c0100018071f278fc0000007ffeffffffffffe)
set_tests_properties(lacrosse_tx63 PROPERTIES
    PASS_REGULAR_EXPRESSION "LaCrosse-TX63UIT.*wind_avg_m_s. : 0.200.*wind_max_m_s. : 0.600.*wind_dir_deg. : 0.000.*CRC")
# The same message with a wrong bit is only shown by the flex decoder.
add_test(lacrosse_tx63_bad_crc
    ../src/rtl_433
    -R 427
    -X n=raw,m=PSK_DBPSK,s=27.78,l=27.78,r=1200
    -F json
    -y {275}003fffffff0000000000000001f8f00c0100018071f27cfc0000007ffeffffffffffe)
set_tests_properties(lacrosse_tx63_bad_crc PROPERTIES
    PASS_REGULAR_EXPRESSION "model. : .raw"
    FAIL_REGULAR_EXPRESSION "LaCrosse-TX63UIT")

# OpenSSL-generated LoRaWAN 1.0.x uplink containing an ELSYS ERS CO2 payload.
add_test(elsys_ers_lorawan
    ../src/rtl_433
    -R 389:nwkskey=000102030405060708090a0b0c0d0e0f,appskey=101112131415161718191a1b1c1d1e1f,devaddr=26011bda
    -F json
    -y {232}40da1b0126803412054c7b09b35182041da68f1d7f476c16913de6aa95)
set_tests_properties(elsys_ers_lorawan PROPERTIES
    PASS_REGULAR_EXPRESSION "ELSYS-ERSCO2.*temperature_C.*20.500.*co2_ppm.*420.*CMAC")

# Independent LoRaWAN 1.0.x vectors from github.com/brocaar/lorawan.
add_test(lorawan_data_vector
    ../src/rtl_433
    -R 388:nwkskey=02020202020202020202020202020202,appskey=01010101010101010101010101010101,devaddr=01020304
    -F json
    -y {144}400403020180010001a694642615d6c3b582)
set_tests_properties(lorawan_data_vector PROPERTIES
    PASS_REGULAR_EXPRESSION "Unconfirmed Data Up.*frm_payload.*68656c6c6f.*CMAC")

add_test(lorawan_fport_zero_vector
    ../src/rtl_433
    -R 388:nwkskey=01010101010101010101010101010101,devaddr=01020304
    -F json
    -y {128}40040302010000000069369eee6aa508)
set_tests_properties(lorawan_fport_zero_vector PROPERTIES
    PASS_REGULAR_EXPRESSION "fport.*0.*frm_payload.*020305.*CMAC")

add_test(lorawan_join_request_vector
    ../src/rtl_433
    -R 388:appkey=01010101010101010101010101010101
    -F json
    -y {184}00040302010403020105040302050403022d106a990e12)
set_tests_properties(lorawan_join_request_vector PROPERTIES
    PASS_REGULAR_EXPRESSION "Join Request.*join_eui.*0102030401020304.*dev_nonce.*4141.*CMAC")

add_test(lorawan_join_accept_vector
    ../src/rtl_433
    -R 388:appkey=00112233445566778899aabbccddeeff
    -F json
    -y {136}20493eeb51fba2116f810edb3742975142)
set_tests_properties(lorawan_join_accept_vector PROPERTIES
    PASS_REGULAR_EXPRESSION "Join Accept.*join_nonce.*570bc7.*dev_addr.*02031980.*CMAC")

# Black-box test of the HTTP/WS API server. Starts rtl_433 in manual device
# mode (no SDR), exercises each endpoint, and shuts it down cleanly. Skipped
# on Windows (POSIX shell script) and when python3/curl are unavailable.
if(UNIX)
    find_program(BASH_PROGRAM sh)
    find_program(CURL_PROGRAM curl)
    find_program(PYTHON3_PROGRAM python3)
    if(BASH_PROGRAM AND CURL_PROGRAM)
        add_test(
            NAME http_server_integration
            COMMAND ${BASH_PROGRAM}
                ${CMAKE_CURRENT_SOURCE_DIR}/http-integration-test.sh
                $<TARGET_FILE:rtl_433>)
        # Feeds a synthetic OOK signal over a fake rtl_tcp server so rtl_433 runs
        # its live poll loop, then reads the decode back over the WS API. Needs
        # python3 for the rtl_tcp server and ws probe.
        if(PYTHON3_PROGRAM)
            add_test(
                NAME http_server_rtltcp
                COMMAND ${BASH_PROGRAM}
                    ${CMAKE_CURRENT_SOURCE_DIR}/http-rtltcp-test.sh
                    $<TARGET_FILE:rtl_433>)
            # Regression test for print_http_data() truncating a large stats
            # report into invalid JSON (fixed-size buffer -> data_print_jsons_dup()).
            add_test(
                NAME http_server_stats_truncation
                COMMAND ${BASH_PROGRAM}
                    ${CMAKE_CURRENT_SOURCE_DIR}/http-stats-truncation-test.sh
                    $<TARGET_FILE:rtl_433>)
        else()
            message(STATUS "Skipping http_server_rtltcp test (need python3)")
        endif()
    else()
        message(STATUS "Skipping http_server_integration test (need sh and curl)")
    endif()
    # Unknown tuner types in the rtl_tcp dongle-info header are reported as "Invalid".
    if(BASH_PROGRAM AND PYTHON3_PROGRAM)
        add_test(
            NAME rtltcp_tuner_type
            COMMAND ${BASH_PROGRAM}
                ${CMAKE_CURRENT_SOURCE_DIR}/rtltcp-tuner-test.sh
                $<TARGET_FILE:rtl_433>)
    endif()
    # Black-box test of the MQTT client against a scripted fake broker that
    # doesn't accept the connection.
    if(PYTHON3_PROGRAM)
        add_test(
            NAME mqtt_reconnect
            COMMAND ${PYTHON3_PROGRAM}
                ${CMAKE_CURRENT_SOURCE_DIR}/mqtt-reconnect-test.py
                $<TARGET_FILE:rtl_433>
                connack_timeout connack_rejected)
    else()
        message(STATUS "Skipping mqtt_reconnect tests (need python3)")
    endif()
endif()

########################################################################
# Define style checks
########################################################################
add_executable(style-check style-check.c)
file(GLOB STYLE_CHECK_FILES  ../include/*.h ../src/*.c ../src/devices/*.c ../CMakeLists.txt ../*/CMakeLists.txt)
list(REMOVE_ITEM STYLE_CHECK_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/../include/jsmn.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/jsmn.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include/mongoose.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/mongoose.c")
add_test(style-check style-check ${STYLE_CHECK_FILES})

########################################################################
# Define clang static analyzer checks
########################################################################
if(BUILD_TESTING_ANALYZER)
file(GLOB ANALYZER_CHECK_FILES  ../include/*.h ../src/*.c ../src/devices/*.c)
list(REMOVE_ITEM ANALYZER_CHECK_FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/../include/jsmn.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/jsmn.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../include/mongoose.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/../src/mongoose.c")
add_test(clang-analyzer
    ${CMAKE_CURRENT_SOURCE_DIR}/exitcode-for-output.sh
    clang
    -I${CMAKE_CURRENT_SOURCE_DIR}/../include
    --analyze
    -Xanalyzer
    -analyzer-output=text
    -Xanalyzer
    ${ANALYZER_CHECK_FILES})
endif()
