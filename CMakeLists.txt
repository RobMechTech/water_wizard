cmake_minimum_required(VERSION 3.22)

# --------------------- Project Setup ---------------------
set(CMAKE_PROJECT_NAME roboticarmwaterwizard)
project(${CMAKE_PROJECT_NAME} C ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

message("Build type: ${CMAKE_BUILD_TYPE}")

# --------------------- Toolchain -------------------------
# (expects cmake/gcc-arm-none-eabi.cmake to set CROSS tools and CMAKE_OBJCOPY)
include("cmake/gcc-arm-none-eabi.cmake")
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# --------------------- Sources ---------------------------
# Collect HAL and project sources.
file(GLOB STM32_HAL_SOURCES
    "${CMAKE_SOURCE_DIR}/Drivers/STM32F1xx_HAL_Driver/Src/*.c"
    "${CMAKE_SOURCE_DIR}/Core/Src/*.c"
)

# Remove any HAL template files that will not compile when the peripheral is not enabled.
# This removes files like: *_template.c (RTC/timebase templates, msp template etc.)
foreach(_f IN LISTS STM32_HAL_SOURCES)
    get_filename_component(_name "${_f}" NAME)
    if(_name MATCHES "_template\\.c$")
        list(REMOVE_ITEM STM32_HAL_SOURCES "${_f}")
        message(STATUS "Excluding template source from build: ${_name}")
    endif()
endforeach()

# If there are other specific problematic files you saw, remove them explicitly here:
# list(REMOVE_ITEM STM32_HAL_SOURCES "${CMAKE_SOURCE_DIR}/Drivers/STM32F1xx_HAL_Driver/Src/stm32f1xx_hal_timebase_rtc_alarm_template.c")

# Startup file (ensure this file exists in the given path)
set(STARTUP_FILE "${CMAKE_SOURCE_DIR}/Drivers/STM32F1xx_HAL_Driver/Src/startup_stm32f103xb.s")
if(NOT EXISTS ${STARTUP_FILE})
    message(FATAL_ERROR "Startup file not found: ${STARTUP_FILE}\nPlace startup_stm32f103xb.s at the path above or update STARTUP_FILE.")
endif()

# Create executable target using collected sources
add_executable(${CMAKE_PROJECT_NAME} ${STM32_HAL_SOURCES} ${STARTUP_FILE})

# --------------------- Includes --------------------------
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    "${CMAKE_SOURCE_DIR}/Core/Inc"
    "${CMAKE_SOURCE_DIR}/Drivers/STM32F1xx_HAL_Driver/Inc"
    "${CMAKE_SOURCE_DIR}/Drivers/STM32F1xx_HAL_Driver/Inc/Legacy"
    "${CMAKE_SOURCE_DIR}/Drivers/CMSIS/Device/ST/STM32F1xx/Include"
    "${CMAKE_SOURCE_DIR}/Drivers/CMSIS/Include"
)

# --------------------- Defines ---------------------------
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    STM32F103xB        # MCU define for Bluepill (change if different)
    USE_HAL_DRIVER
    # USE_FULL_ASSERT   # enable if you want assert checks from HAL
)

# --------------------- Linker Script ---------------------
# Replace this path if your linker script is located elsewhere (CubeMX usually creates it under Core/)
set(LINKER_SCRIPT "${CMAKE_SOURCE_DIR}/Core/STM32F103C8Tx_FLASH.ld")
if(NOT EXISTS ${LINKER_SCRIPT})
    message(FATAL_ERROR "Linker script not found: ${LINKER_SCRIPT}\nEnsure the .ld file exists or update LINKER_SCRIPT.")
endif()

# Pass linker script to linker
set_target_properties(${CMAKE_PROJECT_NAME} PROPERTIES
    LINK_FLAGS "-T${LINKER_SCRIPT}"
)

# --------------------- Post-build: ELF -> BIN ------------------------
# Ensure objcopy is available via toolchain file as ${CMAKE_OBJCOPY}
if(NOT CMAKE_OBJCOPY)
    message(WARNING "CMAKE_OBJCOPY not set. Ensure your toolchain file defines it (usually via CROSS toolchain).")
endif()

add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary $<TARGET_FILE:${CMAKE_PROJECT_NAME}> ${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin
    COMMENT "Generating .bin file from ELF"
)

# --------------------- Flash Targets ---------------------
add_custom_target(flash
    COMMAND st-flash write ${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin 0x8000000
    DEPENDS ${CMAKE_PROJECT_NAME}
    COMMENT "Flashing binary to Bluepill via ST-Link"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)

add_custom_target(pflash
    COMMAND STM32_Programmer_CLI -c port=SWD -w ${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin 0x8000000
    DEPENDS ${CMAKE_PROJECT_NAME}
    COMMENT "Flashing binary to Bluepill via STM32CubeProgrammer"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)