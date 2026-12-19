cmake_minimum_required(VERSION 3.21)
project(NeckJointFix VERSION 1.4.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NECKJOINTFIX_BUILD_TESTS "Build automated reliability & regression test suite" ON)

# Link static MSVC runtime (/MT) so the single DLL has zero external VC++ redistributable version dependencies
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(NeckJointFix SHARED
    src/main.cpp
    exports.def
)

target_include_directories(NeckJointFix PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(MSVC)
    target_compile_options(NeckJointFix PRIVATE
        /utf-8
        /W4
        /WX
        /permissive-
        /Zc:__cplusplus
        /EHsc
        /O2
        /Oi
        /Gy
        /Zi
        /GL
    )
    target_link_options(NeckJointFix PRIVATE
        /DEBUG
        /OPT:REF
        /OPT:ICF
        /LTCG
    )
endif()

target_compile_definitions(NeckJointFix PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

target_link_libraries(NeckJointFix PRIVATE
    version
    shell32
    ole32
    user32
)

if(NECKJOINTFIX_BUILD_TESTS)
    enable_testing()

    add_executable(NeckJointFixTests
        tests/reliability_tests.cpp
    )

    target_include_directories(NeckJointFixTests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

    if(MSVC)
        target_compile_options(NeckJointFixTests PRIVATE
            /utf-8
            /W4
            /WX
            /permissive-
            /Zc:__cplusplus
            /EHsc
            /O2
            /Zi
        )
        target_link_options(NeckJointFixTests PRIVATE
            /DEBUG
        )
    endif()

    target_compile_definitions(NeckJointFixTests PRIVATE
        WIN32_LEAN_AND_MEAN
        NOMINMAX
        UNICODE
        _UNICODE
    )

    target_link_libraries(NeckJointFixTests PRIVATE
        version
        shell32
        ole32
        user32
    )

    add_test(NAME NeckJointFixReliabilityTests COMMAND NeckJointFixTests)
endif()
