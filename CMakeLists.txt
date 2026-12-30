cmake_minimum_required(VERSION 3.21)
project(gardi-link VERSION 0.10.0 LANGUAGES C CXX)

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
if(WIN32)
    set(yalniz_windows src/Child.cpp src/Clip.cpp src/Monitor.cpp src/Capture.cpp src/Video.cpp)
endif()

set(kaynaklar
    src/Bytes.h src/Protocol.h
    src/Crypto.h src/Crypto.cpp
    src/Cpace.h src/Cpace.cpp
    src/Noise.h src/Noise.cpp
    src/Net.h src/Net.cpp
    src/Channel.h src/Channel.cpp
    src/Files.h src/Files.cpp
    src/Disk.h src/Disk.cpp
    src/Tree.h src/Tree.cpp
    src/Sync.h src/Sync.cpp
    src/Store.h src/Store.cpp
    src/Finder.h src/Finder.cpp
    src/Station.h src/Station.cpp
    src/Reach.h src/Reach.cpp src/Child.h
    src/Clip.h src/ClipData.cpp
    src/Monitor.h src/MonitorData.cpp
    src/Screen.h src/Screen.cpp
    third_party/monocypher/monocypher.h third_party/monocypher/monocypher.c
    third_party/monocypher/monocypher-ed25519.h third_party/monocypher/monocypher-ed25519.c
)

function(gardi_kitaplik kitaplik)
    add_library(${kitaplik} STATIC ${kaynaklar} ${yalniz_windows})
    target_compile_features(${kitaplik} PUBLIC cxx_std_17)
    target_include_directories(${kitaplik} PUBLIC src PRIVATE third_party/monocypher)
    target_link_libraries(${kitaplik} PUBLIC Threads::Threads)
    target_compile_definitions(${kitaplik} PUBLIC GARDI_LINK_SURUM="${PROJECT_VERSION}")
    set_target_properties(${kitaplik} PROPERTIES CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON)
    if(WIN32)
        target_compile_definitions(${kitaplik} PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _WIN32_WINNT=0x0A00)
        target_link_libraries(${kitaplik} PUBLIC ws2_32 iphlpapi bcrypt crypt32 user32 gdi32 ole32 dxva2 d3d11 dxgi mfuuid)
    endif()
    if(MSVC)
        target_compile_options(${kitaplik} PRIVATE /utf-8 /W3)
        target_compile_definitions(${kitaplik} PRIVATE _CRT_SECURE_NO_WARNINGS _SILENCE_ALL_CXX17_DEPRECATION_WARNINGS)
    else()
        target_compile_options(${kitaplik} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra>)
        if(GARDI_LINK_SANITIZE STREQUAL "adres")
            target_compile_options(${kitaplik} PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${kitaplik} PUBLIC -fsanitize=address,undefined)
        elseif(GARDI_LINK_SANITIZE STREQUAL "is")
            target_compile_options(${kitaplik} PUBLIC -fsanitize=thread)
            target_link_options(${kitaplik} PUBLIC -fsanitize=thread)
        endif()
    endif()
endfunction()
gardi_kitaplik(gardi_link)

function(gardi_program ad)
    set(kitaplik gardi_link)
    if(ARGC GREATER 1)
        set(kitaplik ${ARGV1})
    endif()
    target_link_libraries(${ad} PRIVATE ${kitaplik})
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
    set(program "Gardi Karsilayici")
    configure_file(apps/program.rc.in ${CMAKE_CURRENT_BINARY_DIR}/karsilayici.rc @ONLY)
    add_executable(Karsilayici WIN32 apps/karsilayici/main.cpp apps/karsilayici/Hands.h apps/karsilayici/Hands.cpp ${CMAKE_CURRENT_BINARY_DIR}/karsilayici.rc)
    # Ana bilgisayarda Gardi'nin yanında durur; fareyi ve klavyeyi geçirme açılınca Gardi çalıştırır
    set(program "Gardi Kumanda: fare ve klavye")
    configure_file(apps/program.rc.in ${CMAKE_CURRENT_BINARY_DIR}/kumanda.rc @ONLY)
    add_executable(GardiKumanda WIN32 apps/kumanda/main.cpp ${CMAKE_CURRENT_BINARY_DIR}/kumanda.rc)
    # Öbür bilgisayara tek başına taşınır: Gardi'nin içinden derlenirken de yanında DLL istememeli
    set(kitaplik gardi_link)
    if(MSVC AND NOT GARDI_LINK_ANA)
        set(kitaplik gardi_link_tek)
        gardi_kitaplik(${kitaplik})
        set_target_properties(${kitaplik} Karsilayici GardiKumanda PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    endif()
    gardi_program(Karsilayici ${kitaplik})
    target_link_libraries(Karsilayici PRIVATE comctl32 shell32 ole32 uuid advapi32 user32 gdi32 version shcore)
    gardi_program(GardiKumanda ${kitaplik})
    target_link_libraries(GardiKumanda PRIVATE shell32 user32 shcore)
    if(MSVC)
        target_link_options(Karsilayici PRIVATE /MANIFEST:NO) # bizimki .rc'de
        target_link_options(GardiKumanda PRIVATE /MANIFEST:NO)
    elseif(MINGW)
        target_link_options(Karsilayici PRIVATE -municode)
        target_link_options(GardiKumanda PRIVATE -municode)
    endif()
endif()

if(GARDI_LINK_TEST)
    enable_testing()
    if(WIN32) # Karşılayıcı'nın açacağı sahte bir Misafir Gardi
        add_executable(sahte-misafir tests/sahte-misafir.cpp)
        target_compile_features(sahte-misafir PRIVATE cxx_std_17)
        add_executable(test_fare tests/fare.cpp tests/Test.h) # gerçek masaüstü ister, ctest'e girmez
        gardi_program(test_fare)
        target_link_libraries(test_fare PRIVATE user32 shcore)
        if(MINGW)
            target_link_options(test_fare PRIVATE -municode)
        endif()
    endif()
    foreach(ad crypto parts tree sync station screen)
        add_executable(test_${ad} tests/${ad}.cpp tests/Test.h)
        target_include_directories(test_${ad} PRIVATE third_party/monocypher)
        gardi_program(test_${ad})
        add_test(NAME ${ad} COMMAND test_${ad})
        set_tests_properties(${ad} PROPERTIES TIMEOUT 180)
    endforeach()
endif()
