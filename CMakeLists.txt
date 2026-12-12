# SPDX-License-Identifier: GPL-3.0-or-later
#
# KoraOS's userland: init, the screen manager, consoles, the file tools, the
# demos and the console fonts, built with the kernel's SDK and installed as
# the volume lays them out (bin/, fonts/ and the files of fsroot/):
#
#   cmake -S . -B build -DKORAOS_KERNEL=../kernel
#   cmake --build build
#   cmake --install build --prefix stage
#
# KORAOS_KERNEL is a kernel checkout (kora-os/kernel); in a kora checkout it
# is the sibling submodule, the default.
cmake_minimum_required(VERSION 3.20)

if(NOT KORAOS_KERNEL AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../kernel/cmake/koraos-sdk.cmake")
    get_filename_component(KORAOS_KERNEL "${CMAKE_CURRENT_LIST_DIR}/../kernel" ABSOLUTE)
endif()
set(KORAOS_KERNEL "${KORAOS_KERNEL}" CACHE PATH "KoraOS kernel checkout (its SDK)")
if(NOT EXISTS "${KORAOS_KERNEL}/cmake/koraos-sdk.cmake")
    message(FATAL_ERROR "Set KORAOS_KERNEL to a kernel checkout with cmake/koraos-sdk.cmake")
endif()
if(NOT CMAKE_TOOLCHAIN_FILE)
    set(CMAKE_TOOLCHAIN_FILE "${KORAOS_KERNEL}/cmake/aarch64-toolchain.cmake"
        CACHE PATH "AArch64 toolchain file")
endif()
project(KoraOSUserland C ASM)
include("${KORAOS_KERNEL}/cmake/koraos-sdk.cmake")

set(SRC "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(PROGRAMS)
foreach(name hello init echo termdemo ls cat cp rm mkdir rmdir mv ps pindemo font)
    koraos_add_program(${name} SOURCES "${SRC}/${name}.c")
    list(APPEND PROGRAMS "${${name}_ELF}")
endforeach()
foreach(name screens tone)
    koraos_add_program(${name} SOURCES "${SRC}/${name}.c" FLAGS -Wextra -Werror)
    list(APPEND PROGRAMS "${${name}_ELF}")
endforeach()
# Programs on screens: libscreen, and with consoles on them libconsole.
foreach(name gfxdemo jobdemo)
    koraos_add_program(${name} SOURCES "${SRC}/${name}.c" LIBS koraos_screen)
    list(APPEND PROGRAMS "${${name}_ELF}")
endforeach()
foreach(name newcon display condemo)
    koraos_add_program(${name} SOURCES "${SRC}/${name}.c" LIBS koraos_screen
        FLAGS -Wextra -Werror)
    list(APPEND PROGRAMS "${${name}_ELF}")
endforeach()
foreach(elf IN LISTS PROGRAMS)
    get_filename_component(stem "${elf}" NAME_WE)
    install(PROGRAMS "${elf}" DESTINATION bin RENAME "${stem}")
endforeach()

# The console fonts (sys:fonts): Spleen's BDFs (third_party/spleen),
# converted to PSF2.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(FONTS)
foreach(size 5x8 6x12 8x16 12x24 16x32)
    set(bdf "${CMAKE_CURRENT_SOURCE_DIR}/third_party/spleen/spleen-${size}.bdf")
    set(psf "${CMAKE_CURRENT_BINARY_DIR}/fonts/spleen-${size}.psf")
    add_custom_command(
        OUTPUT "${psf}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/fonts"
        COMMAND "${Python3_EXECUTABLE}" -I "${CMAKE_CURRENT_SOURCE_DIR}/scripts/bdf2psf.py"
                "${bdf}" "${psf}"
        DEPENDS "${bdf}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/bdf2psf.py"
        COMMENT "Converting font spleen-${size} to PSF2"
        VERBATIM)
    list(APPEND FONTS "${psf}")
endforeach()
add_custom_target(fonts ALL DEPENDS ${FONTS})
install(FILES ${FONTS} DESTINATION fonts)

# The volume's own files: README.TXT, s: (sys:s) and the sample documents.
install(DIRECTORY fsroot/ DESTINATION .)
