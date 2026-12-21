cmake_minimum_required(VERSION 3.16)
project(cs2-cheat LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CORE_SOURCES
    src/cheat_core.cpp
    src/offsets/offsets.cpp
    src/offsets/codec.cpp
    src/offsets/updater.cpp
    src/features/esp.cpp
    src/features/aimbot.cpp
    src/features/skin_changer.cpp
    src/features/misc.cpp
)

if(WIN32)
    list(APPEND CORE_SOURCES src/memory/memory_win.cpp src/offsets/http_win32.cpp
         src/render/overlay_win32.cpp)
elseif(UNIX)
    list(APPEND CORE_SOURCES src/memory/memory_linux.cpp src/offsets/http_linux.cpp
         src/render/overlay_linux.cpp)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CAIRO REQUIRED cairo)
    pkg_check_modules(X11 REQUIRED x11 xext)
endif()

add_executable(cs2-cheat src/main.cpp ${CORE_SOURCES})
target_include_directories(cs2-cheat PRIVATE src)

if(WIN32)
    add_library(cs2-cheat-dll SHARED src/dllmain.cpp ${CORE_SOURCES})
    target_include_directories(cs2-cheat-dll PRIVATE src)
    set_target_properties(cs2-cheat-dll PROPERTIES OUTPUT_NAME "cs2-cheat")
    target_link_libraries(cs2-cheat-dll PRIVATE winhttp gdi32 user32)
    target_link_libraries(cs2-cheat PRIVATE winhttp gdi32 user32)
elseif(UNIX)
    find_package(CURL REQUIRED)
    target_include_directories(cs2-cheat PRIVATE ${CAIRO_INCLUDE_DIRS} ${X11_INCLUDE_DIRS})
    target_link_libraries(cs2-cheat PRIVATE CURL::libcurl ${CAIRO_LIBRARIES} ${X11_LIBRARIES})

    # Injectable shared library for native Linux CS2 (loaded with dlopen by x3d).
    add_library(cs2-cheat-so SHARED src/library_linux.cpp ${CORE_SOURCES})
    target_include_directories(cs2-cheat-so PRIVATE src ${CAIRO_INCLUDE_DIRS} ${X11_INCLUDE_DIRS})
    set_target_properties(cs2-cheat-so PROPERTIES OUTPUT_NAME "cs2-cheat" PREFIX "")
    target_link_libraries(cs2-cheat-so PRIVATE CURL::libcurl ${CAIRO_LIBRARIES} ${X11_LIBRARIES})
endif()
