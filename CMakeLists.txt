cmake_minimum_required(VERSION 3.25)
project(AutomotiveDiagnosticWorkbench VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(ADW_BUILD_DESKTOP "Build the Windows Qt Widgets application" ON)

add_subdirectory(src/core)
add_subdirectory(src/io)
add_subdirectory(src/application)

if(ADW_BUILD_DESKTOP)
    if(NOT WIN32 OR NOT MINGW OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
       OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "GNU"
       OR NOT CMAKE_CXX_COMPILER_VERSION VERSION_EQUAL "15.1.0")
        message(FATAL_ERROR "ADW desktop requires the Qt MinGW-w64 15.1.0 x64 kit. See README.md.")
    endif()

    find_package(Qt6 6.12.0 EXACT CONFIG REQUIRED COMPONENTS Widgets)
    qt_standard_project_setup()
    add_subdirectory(src/desktop)
endif()

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
