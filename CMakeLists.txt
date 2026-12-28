cmake_minimum_required(VERSION 3.21)
project(gardi-link VERSION 0.1.0 LANGUAGES C CXX)

# Gardi'ye submodule olarak eklenince yalnızca kütüphane derlenir
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(GARDI_LINK_ANA ON)
else()
    set(GARDI_LINK_ANA OFF)
endif()
option(GARDI_LINK_TEST "Sınamaları derle" ${GARDI_LINK_ANA})
option(GARDI_LINK_ARAC "Komut satırı aracını derle" ${GARDI_LINK_ANA})
if(WIN32)
    option(GARDI_LINK_KARSILAYICI "Öbür bilgisayarda açılan küçük programı derle" ${GARDI_LINK_ANA})
endif()
if(GARDI_LINK_ANA AND NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY) # tek dosya, yanında DLL istemez
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()
set(GARDI_LINK_SANITIZE OFF CACHE STRING "Bellek (adres) ya da yarış (is) denetimiyle derle: OFF, adres, is")

if(GARDI_LINK_KARSILAYICI)
    enable_language(RC)
endif()
find_package(Threads REQUIRED)

add_library(gardi_link STATIC
    src/Bytes.h src/Protocol.h
    src/Crypto.h src/Crypto.cpp
    src/Cpace.h src/Cpace.cpp
    src/Noise.h src/Noise.cpp
    src/Net.h src/Net.cpp
    src/Channel.h src/Channel.cpp
    src/Files.h src/Files.cpp
    src/Store.h src/Store.cpp
    src/Finder.h src/Finder.cpp
    src/Station.h src/Station.cpp
    third_party/monocypher/monocypher.h third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.h third_party/monocypher/monocypher-ed25519.c
)
target_compile_features(gardi_link PUBLIC cxx_std_17)
target_include_directories(gardi_link PUBLIC src PRIVATE third_party/monocypher)
target_link_libraries(gardi_link PUBLIC Threads::Threads)
set_target_properties(gardi_link PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
if(WIN32)
    target_compile_definitions(gardi_link PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
    target_link_libraries(gardi_link PUBLIC ws2_32 iphlpapi bcrypt crypt32)
endif()
if(MSVC)
    target_compile_options(gardi_link PRIVATE /utf-8 /W3)
    target_compile_definitions(gardi_link PRIVATE _CRT_SECURE_NO_WARNINGS _SILENCE_ALL_CXX17_DEPRECATION_WARNINGS)
else()
    target_compile_options(gardi_link PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
    if(GARDI_LINK_SANITIZE STREQUAL "adres")
        target_compile_options(gardi_link PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(gardi_link PUBLIC -fsanitize=address,undefined)
    elseif(GARDI_LINK_SANITIZE STREQUAL "is")
        target_compile_options(gardi_link PUBLIC -fsanitize=thread)
        target_link_options(gardi_link PUBLIC -fsanitize=thread)
    endif()
endif()

function(gardi_program ad)
    target_link_libraries(${ad} PRIVATE gardi_link)
    target_compile_definitions(${ad} PRIVATE GARDI_LINK_SURUM="${PROJECT_VERSION}")
    if(MSVC)
        target_compile_options(${ad} PRIVATE /utf-8 /W3)
        target_compile_definitions(${ad} PRIVATE _CRT_SECURE_NO_WARNINGS _SILENCE_ALL_CXX17_DEPRECATION_WARNINGS)
    endif()
endfunction()

if(GARDI_LINK_ARAC)
    add_executable(gardi-link apps/arac/main.cpp)
    gardi_program(gardi-link)
endif()
if(GARDI_LINK_KARSILAYICI)
    add_executable(Karsilayici WIN32 apps/karsilayici/main.cpp apps/karsilayici/karsilayici.rc)
    gardi_program(Karsilayici)
    target_link_libraries(Karsilayici PRIVATE comctl32 shell32 ole32 uuid advapi32 user32 gdi32)
    if(MSVC)
        target_link_options(Karsilayici PRIVATE /MANIFEST:NO) # bizimki .rc'de
    elseif(MINGW)
        target_link_options(Karsilayici PRIVATE -municode)
    endif()
endif()

if(GARDI_LINK_TEST)
    enable_testing()
    foreach(ad crypto parts station)
        add_executable(test_${ad} tests/${ad}.cpp tests/Test.h)
        gardi_program(test_${ad})
        add_test(NAME ${ad} COMMAND test_${ad})
        set_tests_properties(${ad} PROPERTIES TIMEOUT 180)
    endforeach()
endif()
