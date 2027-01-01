#
# Portable build of SNGEXticle (Linux, Windows, PSP, PS2)
#
#   cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#
# Targets:
#   snescore     static library with the emulator core
#   snheadless   command-line runner for testing and benchmarking (no dependencies)
#   snpputest    checks the PPU renderer against a per-pixel reference (ctest)
#   sngexticle    SDL2 frontend (built when SDL2 is found)
#   sngexticle_psp  PSP EBOOT.PBP (when configured with psp-cmake from pspdev)
#   sngexticle_ps2  PS2 SNGEXTICLE.ELF (when configured with ps2dev's toolchain file)
#
# The Visual Studio project in SNGEXticle/Project/win32 remains the native
# Windows (DirectX) build.
#

cmake_minimum_required(VERSION 3.10)
project(SNGEXticle C CXX)

option(SNGEXTICLE_SDL "Build the SDL2 frontend if SDL2 is available" ON)
option(SNGEXTICLE_NATIVE "Optimise for the build machine's CPU (-march=native)" OFF)
option(SNGEXTICLE_SYSTEM_ZLIB "Use system zlib when available for ZIP ROM loading" ON)

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# the core assumes a little-endian cpu (as are x86, ARM and RISC-V in practice)
include(TestBigEndian)
test_big_endian(SNGEXTICLE_BIG_ENDIAN)
if(SNGEXTICLE_BIG_ENDIAN)
	message(FATAL_ERROR "SNGEXticle requires a little-endian target")
endif()

set(GEP ${CMAKE_CURRENT_SOURCE_DIR}/Gep)
set(SNS ${CMAKE_CURRENT_SOURCE_DIR}/SNGEXticle/Source)

file(GLOB SNESCORE_SOURCES
	${SNS}/common/*.c
	${SNS}/common/*.cpp
)

list(APPEND SNESCORE_SOURCES
	${SNS}/win32/snmask.cpp
	${GEP}/Source/portable/console.c
	${GEP}/Source/common/dataio.cpp
	${GEP}/Source/common/emurom.cpp
	${GEP}/Source/common/emusys.cpp
	${GEP}/Source/common/memspace.cpp
	${GEP}/Source/common/mixbuffer.cpp
	${GEP}/Source/common/mixconvert.cpp
	${GEP}/Source/common/pixelformat.cpp
	${GEP}/Source/common/surface.cpp
	${GEP}/Source/common/ziprom.cpp
	${GEP}/Source/win32/rendersurface.cpp
)

add_library(snescore STATIC ${SNESCORE_SOURCES})

# ZIP ROM loading: prefer system zlib when available, otherwise build the minimal
# inflate + crc32 subset of the bundled zlib 1.4.
set(SNGEXTICLE_USE_SYSTEM_ZLIB OFF)
if(SNGEXTICLE_SYSTEM_ZLIB AND NOT PSP AND NOT PS2)
	find_package(ZLIB QUIET)
	if(ZLIB_FOUND)
		set(SNGEXTICLE_USE_SYSTEM_ZLIB ON)
	endif()
endif()

if(SNGEXTICLE_USE_SYSTEM_ZLIB)
	message(STATUS "Using system zlib ${ZLIB_VERSION_STRING} for ZIP ROM support")
	target_link_libraries(snescore PUBLIC ZLIB::ZLIB)
else()
	message(STATUS "Using bundled zlib 1.4 (inflate + crc32) for ZIP ROM support")
	add_library(sneszlib STATIC
		${GEP}/Source/common/zlib/adler32.c
		${GEP}/Source/common/zlib/crc32.c
		${GEP}/Source/common/zlib/inffast.c
		${GEP}/Source/common/zlib/inflate.c
		${GEP}/Source/common/zlib/inftrees.c
		${GEP}/Source/common/zlib/zutil.c
	)
	target_include_directories(sneszlib PRIVATE ${GEP}/Source/common/zlib)
	target_include_directories(snescore PRIVATE ${GEP}/Source/common/zlib)
	if(MSVC)
		target_compile_definitions(sneszlib PRIVATE _CRT_SECURE_NO_WARNINGS)
		target_compile_options(sneszlib PRIVATE /w)
	else()
		target_compile_options(sneszlib PRIVATE -w)
		if(PSP)
			target_compile_options(sneszlib PRIVATE -O3 -fomit-frame-pointer)
		endif()
	endif()
	target_link_libraries(snescore PRIVATE sneszlib)
endif()

# the portable headers must come first: SNGEXticle/Source/win32 has its own types.h
target_include_directories(snescore PUBLIC
	${GEP}/Include/portable
	${GEP}/Include/common
	${SNS}/portable
	${SNS}/common
	${GEP}/Source/common
)

target_compile_definitions(snescore PUBLIC
	CODE_PLATFORM=5
	CODE_DEBUG=0
	PROF_ENABLED=0
)

if(MSVC)
	target_compile_definitions(snescore PUBLIC _CRT_SECURE_NO_WARNINGS)
	target_compile_options(snescore PRIVATE /W3)
else()
	target_compile_options(snescore PRIVATE -Wall -Wno-unused-parameter -Wno-missing-field-initializers
		$<$<COMPILE_LANGUAGE:CXX>:-Wno-write-strings>)
	if(SNGEXTICLE_NATIVE)
		target_compile_options(snescore PUBLIC -march=native)
	endif()
endif()

find_library(MATH_LIBRARY m)
if(MATH_LIBRARY)
	target_link_libraries(snescore PUBLIC ${MATH_LIBRARY})
endif()

if(PSP)
	# PSP homebrew (pspdev toolchain):
	#   psp-cmake -S . -B build-psp && cmake --build build-psp
	# produces build-psp/EBOOT.PBP
	target_compile_options(snescore PRIVATE
		-O3 -fomit-frame-pointer
		$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>
	)
	add_executable(sngexticle_psp
		${SNS}/psp/pspmain.cpp
		${SNS}/psp/pspvideo.cpp
		${SNS}/psp/pspsound.cpp
		${SNS}/psp/pspme.cpp
	)
	target_link_libraries(sngexticle_psp PRIVATE snescore
		pspdebug pspgu pspge pspdisplay pspaudio pspctrl psppower psprtc)
	target_compile_options(sngexticle_psp PRIVATE
		-O3 -fomit-frame-pointer -fno-exceptions -fno-rtti
		-Wall -Wno-unused-parameter -Wno-write-strings
	)

	# Sound mixing and colour math on the Media Engine need mcidclan's
	# libmecore (MIT): https://github.com/mcidclan/psp-media-engine-custom-core
	# Without it both run on the main CPU.
	# SNGEXTICLE_PSP_ME=OFF leaves it out even if it is there: an EBOOT.PBP
	# for user mode only, without any kernel code.
	option(SNGEXTICLE_PSP_ME "Use the PSP's Media Engine (needs libmecore and custom firmware)" ON)
	find_library(MECORE_LIB me-core)
	# Recent libmecore releases package the runtime and kcall imports separately.
	find_library(MECORE_RUNTIME_LIB me-core-lib)
	find_path(MECORE_INCLUDE me-core-mapper/me-core.h)
	if(NOT SNGEXTICLE_PSP_ME)
		message(STATUS "User-mode build: sound mixing and colour math run on the main CPU")
	elseif(MECORE_LIB AND MECORE_INCLUDE)
		message(STATUS "libmecore found: sound mixing and colour math can run on the Media Engine")
		target_compile_definitions(sngexticle_psp PRIVATE PSP_HAVE_MECORE=1)
		target_include_directories(sngexticle_psp PRIVATE ${MECORE_INCLUDE})
		target_link_libraries(sngexticle_psp PRIVATE ${MECORE_LIB})
		if(MECORE_RUNTIME_LIB)
			target_link_libraries(sngexticle_psp PRIVATE ${MECORE_RUNTIME_LIB})
		endif()
	else()
		message(STATUS "libmecore not found: sound mixing and colour math run on the main CPU")
	endif()

	create_pbp_file(
		TARGET sngexticle_psp
		TITLE "SNGEXticle"
		ICON_PATH ${CMAKE_CURRENT_SOURCE_DIR}/SNGEXticle/Data/psp/ICON0.PNG
		ANIM_PATH ${CMAKE_CURRENT_SOURCE_DIR}/SNGEXticle/Data/psp/ICON1.PMF
		BACKGROUND_PATH ${CMAKE_CURRENT_SOURCE_DIR}/SNGEXticle/Data/psp/PIC1.PNG
		MUSIC_PATH ${CMAKE_CURRENT_SOURCE_DIR}/SNGEXticle/Data/psp/SND0.AT3
		BUILD_PRX
	)
	return()
endif()

if(PS2)
	# PS2 homebrew (ps2dev toolchain, with ps2sdk and gsKit):
	#   cmake -S . -B build-ps2 -DCMAKE_TOOLCHAIN_FILE=$PS2SDK/ps2dev.cmake && cmake --build build-ps2
	# produces build-ps2/SNGEXTICLE.ELF. The IOP modules it needs are inside.
	enable_language(ASM)
	set(PS2SDK_DIR $ENV{PS2SDK})
	set(GSKIT_DIR $ENV{GSKIT})
	if(NOT GSKIT_DIR)
		set(GSKIT_DIR $ENV{PS2DEV}/gsKit)
	endif()
	target_compile_options(snescore PRIVATE
		-O3 -fomit-frame-pointer
		$<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>
	)
	add_executable(sngexticle_ps2
		${SNS}/ps2/ps2main.cpp
		${SNS}/ps2/ps2sys.cpp
		${SNS}/ps2/ps2input.cpp
		${SNS}/ps2/ps2video.cpp
		${SNS}/ps2/ps2sound.cpp
		${SNS}/ps2/ps2irx.S
	)
	target_include_directories(sngexticle_ps2 PRIVATE
		${PS2SDK_DIR}/ee/include ${PS2SDK_DIR}/common/include ${GSKIT_DIR}/include)
	target_compile_options(sngexticle_ps2 PRIVATE
		$<$<COMPILE_LANGUAGE:CXX>:-O3 -fomit-frame-pointer -fno-exceptions -fno-rtti -Wall -Wno-unused-parameter -Wno-write-strings>
		$<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${PS2SDK_DIR}/iop/irx>
	)
	target_link_directories(sngexticle_ps2 PRIVATE ${PS2SDK_DIR}/ee/lib ${GSKIT_DIR}/lib)
	target_link_libraries(sngexticle_ps2 PRIVATE snescore
		gskit dmakit audsrv pad fileXio patches -ldebug
		-Wl,--defsym,_stack_size=0x80000)
	set_target_properties(sngexticle_ps2 PROPERTIES OUTPUT_NAME SNGEXTICLE SUFFIX .ELF LINK_FLAGS_RELEASE -s)
	return()
endif()

add_executable(snheadless ${SNS}/portable/snheadless.cpp)
target_link_libraries(snheadless PRIVATE snescore)

add_executable(snpputest ${SNS}/portable/snpputest.cpp)
target_link_libraries(snpputest PRIVATE snescore)
enable_testing()
add_test(NAME ppu COMMAND snpputest 200)

add_executable(snaudiotest ${SNS}/portable/snaudiotest.cpp)
target_link_libraries(snaudiotest PRIVATE snescore)
add_test(NAME audio COMMAND snaudiotest)

add_executable(pspaudiotest ${SNS}/portable/pspaudiotest.cpp)
target_link_libraries(pspaudiotest PRIVATE snescore)
add_test(NAME psp_audio_queue COMMAND pspaudiotest)

add_executable(snmsutest ${SNS}/portable/snmsutest.cpp)
target_link_libraries(snmsutest PRIVATE snescore)
add_test(NAME msu1 COMMAND snmsutest)

if(SNGEXTICLE_SDL)
	find_package(SDL2 QUIET)
	if(SDL2_FOUND)
		add_executable(sngexticle ${SNS}/portable/sdlmain.cpp)
		if(TARGET SDL2::SDL2)
			if(TARGET SDL2::SDL2main)
				target_link_libraries(sngexticle PRIVATE SDL2::SDL2main)
			endif()
			target_link_libraries(sngexticle PRIVATE snescore SDL2::SDL2)
		else()
			# older SDL2 config files only set variables
			target_include_directories(sngexticle PRIVATE ${SDL2_INCLUDE_DIRS})
			target_link_libraries(sngexticle PRIVATE snescore ${SDL2_LIBRARIES})
		endif()
	else()
		message(STATUS "SDL2 not found: building without the sngexticle frontend")
	endif()
endif()
