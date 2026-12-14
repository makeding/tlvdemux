execute_process(
    COMMAND "${TLVDEMUX_CLI}" hlg-sdr-lut --prototype
    OUTPUT_FILE "${OUTPUT_FILE}"
    RESULT_VARIABLE result)
file(STRINGS "${OUTPUT_FILE}" title LIMIT_COUNT 1)
file(REMOVE "${OUTPUT_FILE}")
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "LUT export failed: ${result}")
endif()
if(NOT title STREQUAL "TITLE \"tlvdemux HLG-SDR prototype\"")
    message(FATAL_ERROR "Unexpected LUT title: ${title}")
endif()
