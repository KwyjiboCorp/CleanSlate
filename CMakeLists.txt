cmake_minimum_required(VERSION 3.20)
project(CleanSlate VERSION 0.6.12 LANGUAGES CXX)

include(CTest)

add_library(cleanslate_document STATIC src/document.cpp src/grid.cpp)
target_compile_features(cleanslate_document PUBLIC cxx_std_20)
target_include_directories(cleanslate_document PUBLIC src)
set_target_properties(cleanslate_document PROPERTIES CXX_EXTENSIONS OFF)

if(WIN32)
    enable_language(RC)
    add_executable(CleanSlate WIN32
        src/editor.cpp
        src/settings.cpp
        src/workspace.cpp
        src/pageview.cpp
        src/scroll.cpp
        src/folding.cpp
        src/drag.cpp
        src/textdrop.cpp
        src/gridview.cpp
        src/chrome.cpp
        src/platform.cpp
        src/printing.cpp
        src/operations.cpp
        src/toolbar.cpp
        src/toolsearch.cpp
        src/secondary.cpp
        src/tooldebug.cpp
        src/symbols.cpp
        resources/CleanSlate.rc
    )
    target_link_libraries(CleanSlate PRIVATE cleanslate_document advapi32 comctl32 comdlg32 dwmapi dwrite gdi32 imm32 msimg32 ole32 shell32 user32 uuid winspool)
    target_include_directories(CleanSlate PRIVATE resources)
    target_compile_definitions(CleanSlate PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
    set_target_properties(CleanSlate PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        set_property(TARGET CleanSlate cleanslate_document PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(CleanSlate PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8>)
        target_link_options(CleanSlate PRIVATE /MANIFEST:NO)
    elseif(MINGW)
        target_compile_options(cleanslate_document PRIVATE -ffunction-sections -fdata-sections $<$<CONFIG:Release>:-Os>)
        target_compile_options(CleanSlate PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-ffunction-sections;-fdata-sections>
            $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:-Os>)
        target_link_options(CleanSlate PRIVATE -municode -static -Wl,--gc-sections $<$<CONFIG:Release>:-s>)
    endif()
endif()

if(BUILD_TESTING)
    add_executable(cleanslate_tests test/document_test.cpp)
    target_link_libraries(cleanslate_tests PRIVATE cleanslate_document)
    if(MSVC)
        set_property(TARGET cleanslate_tests PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    elseif(MINGW)
        target_link_options(cleanslate_tests PRIVATE -static)
    endif()
    add_test(NAME document_model COMMAND cleanslate_tests)
endif()
