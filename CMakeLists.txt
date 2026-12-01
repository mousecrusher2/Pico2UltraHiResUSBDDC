# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Initialise pico_sdk from installed location
# (note this can come from environment, CMake cache etc)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================

# set boardtype
set(PICO_BOARD pico2 CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(Pico2UltraHiResUSBDDC C CXX ASM)

# 同梱のpico-extrasを使う (pico_sdk_init()より前に追加する必要がある)
# pico-extras自身がビルドディレクトリのpico_extrasに出力するため、出力先を揃える
add_subdirectory(external/pico-extras pico_extras)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# CMSIS-DSPは使う関数のソースだけをビルドする
set(CMSIS_DSP_SOURCES
        external/CMSIS/DSP/Source/BasicMathFunctions/arm_add_f32.c
        external/CMSIS/DSP/Source/BasicMathFunctions/arm_scale_f32.c
        external/CMSIS/DSP/Source/CommonTables/arm_common_tables.c
        external/CMSIS/DSP/Source/CommonTables/arm_const_structs.c
        external/CMSIS/DSP/Source/ComplexMathFunctions/arm_cmplx_mult_cmplx_f32.c
        external/CMSIS/DSP/Source/FilteringFunctions/arm_biquad_cascade_df1_f32.c
        external/CMSIS/DSP/Source/FilteringFunctions/arm_biquad_cascade_df1_init_f32.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_bitreversal2.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_cfft_f32.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_cfft_init_f32.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_cfft_radix8_f32.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_rfft_fast_f32.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_rfft_fast_init_f32.c
)
set_source_files_properties(${CMSIS_DSP_SOURCES} PROPERTIES
        INCLUDE_DIRECTORIES ${CMAKE_CURRENT_LIST_DIR}/external/CMSIS/DSP/PrivateInclude
)

# Add executable. Default name is the project name, version 0.1
add_executable(Pico2UltraHiResUSBDDC
        src/main.c
        src/general_func.c
        src/usb_device_control.c
        src/core1.c
        src/i2s_pio_interface.c
        src/transmit_to_dac.c
        src/upsampling_coef.c
        src/fft_fir_coef.c
        src/upsampling.c
        src/upsampling_bq.c
        src/fft_fir_core0.c
        src/fft_fir_core1.c
        src/ringbuffer.c
        src/debug_with_gpio.c
        src/ess_specific.c
        src/nonblocking_i2c.c
        ${CMSIS_DSP_SOURCES}
)

pico_set_program_name(Pico2UltraHiResUSBDDC "Pico2UltraHiResUSBDDC")
pico_set_program_version(Pico2UltraHiResUSBDDC "0.1")

# Generate PIO header
pico_generate_pio_header(Pico2UltraHiResUSBDDC ${CMAKE_CURRENT_LIST_DIR}/src/i2s.pio)

# Modify the below lines to enable/disable output over UART/USB
#pico_enable_stdio_uart(Pico2UltraHiResUSBDDC 0)
#pico_enable_stdio_usb(Pico2UltraHiResUSBDDC 0)

# 外部のヘッダの警告を抑えるため、SYSTEMにする
# pico-extrasとpico_atomic(stdatomic.h)はリンクで-Iに追加されるが、-isystemにもあれば-Iは無視される
target_include_directories(Pico2UltraHiResUSBDDC SYSTEM PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/external # lufa/AudioClassCommon.h
        ${CMAKE_CURRENT_LIST_DIR}/external/CMSIS/Core/Include
        ${CMAKE_CURRENT_LIST_DIR}/external/CMSIS/DSP/Include
        ${CMAKE_CURRENT_LIST_DIR}/external/pico-extras/src/rp2_common/usb_device/include
        ${PICO_SDK_PATH}/src/rp2_common/pico_atomic/include
)

target_compile_definitions(Pico2UltraHiResUSBDDC PRIVATE
        # ours are zero based, so say so
        PICO_USBDEV_USE_ZERO_BASED_INTERFACES=1

        # 使っているエンドポイント(0~2)に合わせる
        # 存在しないエンドポイントへの要求で、usb_deviceが未登録のNULLを参照するのを防ぐ
        PICO_USBDEV_MAX_ENDPOINTS=3

        # need large descriptor
        PICO_USBDEV_MAX_DESCRIPTOR_SIZE=256

        PICO_USBDEV_ISOCHRONOUS_BUFFER_STRIDE_TYPE=3
        PICO_USBDEV_ENABLE_DEBUG_TRACE
)

target_compile_options(Pico2UltraHiResUSBDDC PRIVATE -Wall -Wextra)

# SDK、pico-extras、CMSISのソースも同じターゲットでビルドされるため、追加の警告はsrcだけに付ける
get_target_property(OWN_SOURCES Pico2UltraHiResUSBDDC SOURCES)
list(FILTER OWN_SOURCES INCLUDE REGEX "^src/.*[.]c$")
set_property(SOURCE ${OWN_SOURCES} APPEND PROPERTY COMPILE_OPTIONS
        -Werror
        -Wpedantic
        -Walloca
        -Wcast-align=strict
        -Wcast-qual
        -Wconversion
        -Wdate-time
        -Wdouble-promotion
        -Wduplicated-cond
        -Wfloat-equal
        -Wformat-signedness
        -Wformat=2
        -Wlogical-op
        -Wmissing-prototypes
        -Wmissing-variable-declarations
        -Wnested-externs
        -Wold-style-definition
        -Wpointer-arith
        -Wredundant-decls
        -Wshadow
        -Wsign-conversion
        -Wstrict-prototypes
        -Wsuggest-attribute=noreturn
        -Wswitch-default
        -Wswitch-enum
        -Wundef
        -Wunused-macros
        -Wvla
        -Wwrite-strings
        -Wzero-as-null-pointer-constant
)

# 外部のソースにある、srcでは直せない未定義動作
# - SDKのpico_timeなどは、割り込みと共有する変数をvolatileにしている(そのまま使う)
# - CMSISとpico-extrasには、別の型のポインタで読み書きするstrict aliasing違反がある
#   (-fno-strict-aliasingで定義された動作にする)
# LTOでも、このソースの関数がインライン展開された関数に引き継がれる
set_property(SOURCE
        external/CMSIS/DSP/Source/TransformFunctions/arm_bitreversal2.c
        external/CMSIS/DSP/Source/TransformFunctions/arm_cfft_f32.c
        ${CMAKE_CURRENT_LIST_DIR}/external/pico-extras/src/rp2_common/usb_device/usb_device.c
        ${CMAKE_CURRENT_LIST_DIR}/external/pico-extras/src/rp2_common/usb_device/usb_stream_helper.c
        APPEND PROPERTY COMPILE_OPTIONS -fno-strict-aliasing
)

target_link_libraries(Pico2UltraHiResUSBDDC PRIVATE
        pico_stdlib
        pico_multicore
        usb_device
        hardware_clocks
        hardware_dma
        hardware_i2c
        hardware_irq
        hardware_pio
        hardware_sync
        hardware_timer
        hardware_vreg
)

# LTO
set_target_properties(Pico2UltraHiResUSBDDC PROPERTIES INTERPROCEDURAL_OPTIMIZATION ON)

# SDKは-ffunction-sectionsをコンパイル時にしか付けないが、LTOではリンク時に生成するコードに効かない
# 関数が1つの大きなセクションにまとまると、SDKの__aeabi_read_tpが定数に届かずアセンブルに失敗する
target_link_options(Pico2UltraHiResUSBDDC PRIVATE
        -ffunction-sections
        -fdata-sections
)

# LTOではコンパイル時に最適化しないため、最適化の結果を使う警告はリンク時に付ける
target_link_options(Pico2UltraHiResUSBDDC PRIVATE
        -Wnull-dereference
        -Wstack-usage=512
)

# SDKは--wrapで標準関数を__wrap_*に差し替えるが、LTOではこの参照が認識されず
# __wrap_*が削除されてリンクに失敗するため、残すシンボルを明示する
target_link_options(Pico2UltraHiResUSBDDC PRIVATE
        "LINKER:-u,__wrap_printf"
        "LINKER:-u,__wrap_puts"
        "LINKER:-u,__wrap_putchar"
        "LINKER:-u,__wrap_getchar"
        "LINKER:-u,__wrap_vprintf"
        "LINKER:-u,__wrap_powf"
        "LINKER:-u,__wrap_log10f"
)

pico_add_extra_outputs(Pico2UltraHiResUSBDDC)

# clang-tidyは手で書いたソースだけを対象にする
find_program(CLANG_TIDY clang-tidy)
if (CLANG_TIDY)
    set(TIDY_SOURCES ${OWN_SOURCES})
    list(FILTER TIDY_SOURCES EXCLUDE REGEX "_coef[.]c$")
    add_custom_target(tidy
            COMMAND ${CLANG_TIDY} -p ${CMAKE_BINARY_DIR} --quiet ${TIDY_SOURCES}
            WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
            VERBATIM
    )
    # i2s.pio.hを先に生成する
    add_dependencies(tidy Pico2UltraHiResUSBDDC_i2s_pio_h)
endif ()
