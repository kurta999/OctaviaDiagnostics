cmake_minimum_required(VERSION 3.20)
project(OctaviaOBD LANGUAGES C ASM)

set(STM32_CUBE_G4 "" CACHE PATH "Root of the STM32CubeG4 firmware package")
set(drivers "${STM32_CUBE_G4}/Drivers")
set(hal "${drivers}/STM32G4xx_HAL_Driver")
set(device "${drivers}/CMSIS/Device/ST/STM32G4xx")
set(linker "${STM32_CUBE_G4}/Projects/NUCLEO-G474RE/Templates/STM32CubeIDE/STM32G474RETX_FLASH.ld")
if(NOT EXISTS "${hal}/Src/stm32g4xx_hal_fdcan.c" OR NOT EXISTS "${linker}")
    message(FATAL_ERROR "Set STM32_CUBE_G4 to an installed full STM32CubeG4 package (tested with V1.6.3).")
endif()

add_executable(OctaviaOBD
    Firmware/main.c
    Firmware/board.c
    Firmware/obd.c
    Firmware/vag.c
    "${device}/Source/Templates/gcc/startup_stm32g474xx.s"
    "${device}/Source/Templates/system_stm32g4xx.c"
)
foreach(module IN ITEMS hal hal_cortex hal_dma hal_dma_ex hal_fdcan hal_gpio hal_rcc hal_rcc_ex hal_uart hal_uart_ex)
    target_sources(OctaviaOBD PRIVATE "${hal}/Src/stm32g4xx_${module}.c")
endforeach()

set(cpu -mcpu=cortex-m4 -mthumb -mfpu=fpv4-sp-d16 -mfloat-abi=hard)
target_compile_features(OctaviaOBD PRIVATE c_std_11)
target_compile_definitions(OctaviaOBD PRIVATE STM32G474xx USE_HAL_DRIVER HSE_VALUE=24000000UL)
target_include_directories(OctaviaOBD PRIVATE Firmware "${drivers}/CMSIS/Include" "${device}/Include" "${hal}/Inc")
target_compile_options(OctaviaOBD PRIVATE ${cpu} -ffunction-sections -fdata-sections)
set_source_files_properties(Firmware/main.c Firmware/board.c Firmware/obd.c Firmware/vag.c
    PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Werror;-Wformat=2")
target_link_options(OctaviaOBD PRIVATE ${cpu} --specs=nano.specs --specs=nosys.specs
    "-T${linker}" -Wl,--gc-sections "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/OctaviaOBD.map")
set_target_properties(OctaviaOBD PROPERTIES SUFFIX ".elf" LINK_DEPENDS "${linker}")
add_custom_command(TARGET OctaviaOBD POST_BUILD
    COMMAND "${CMAKE_OBJCOPY}" -O binary "$<TARGET_FILE:OctaviaOBD>" "${CMAKE_CURRENT_BINARY_DIR}/OctaviaOBD.bin"
    VERBATIM)
