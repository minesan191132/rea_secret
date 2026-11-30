cmake_minimum_required(VERSION 3.16)
project(zaka_executor CXX C)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if (NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "x64 only")
endif()

# MinHook (static)
add_library(minhook STATIC
    vendor/minhook/src/buffer.c
    vendor/minhook/src/hook.c
    vendor/minhook/src/trampoline.c
    vendor/minhook/src/hde/hde64.c)
target_include_directories(minhook PUBLIC vendor/minhook/include vendor/minhook/src)

# executor.dll
add_library(executor SHARED
    executor/dllmain.cpp
    executor/env.cpp
    executor/rbx.cpp
    executor/sigs.cpp
    executor/drhook.cpp)
target_link_libraries(executor PRIVATE minhook psapi)
target_include_directories(executor PRIVATE executor)
if (MSVC)
    target_compile_options(executor PRIVATE /MT /EHsc /W3)
    set_property(TARGET executor PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
endif()

# injector.exe
add_executable(zaka-injector injector/main.cpp injector/manualmap.cpp)
target_link_libraries(zaka-injector PRIVATE psapi)
if (MSVC)
    target_compile_options(zaka-injector PRIVATE /MT)
    set_property(TARGET zaka-injector PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded")
    set_target_properties(zaka-injector PROPERTIES LINK_FLAGS "/SUBSYSTEM:CONSOLE /ENTRY:wmainCRTStartup")
endif()
if (MINGW)
    # wmain needs the wide-character entry point, same as build.bat's -municode
    target_link_options(zaka-injector PRIVATE -municode)
endif()

# keep the signature template next to the binaries
add_custom_command(TARGET executor POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${CMAKE_SOURCE_DIR}/docs/sigs.example.ini
            $<TARGET_FILE_DIR:executor>/sigs.example.ini)
