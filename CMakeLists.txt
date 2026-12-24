cmake_minimum_required(VERSION 3.21)
project(Hermes VERSION 0.3.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Core Gui Widgets Network Sql Multimedia MultimediaWidgets)

set(CORE
  src/textkey.h src/textkey.cpp
  src/memory.h src/memory.cpp
  src/translators.h src/translators.cpp
  src/config.h src/config.cpp
  src/capture.h src/capture_screen.cpp
  src/ocr.h src/ocr.cpp
  src/pipeline.h src/pipeline.cpp
  src/gameinfo.h src/gameinfo.cpp
  src/voice.h src/voice.cpp
  src/voicesetup.h src/voicesetup.cpp
)
if(WIN32)
  list(APPEND CORE src/ocr_win.cpp)
else()
  list(APPEND CORE src/ocr_none.cpp)
endif()

add_library(hermes_core STATIC ${CORE})
target_link_libraries(hermes_core PUBLIC Qt6::Core Qt6::Gui Qt6::Network Qt6::Sql)
target_include_directories(hermes_core PUBLIC src)
if(WIN32)
  target_link_libraries(hermes_core PUBLIC d3d11 dxgi dwmapi windowsapp)
  target_compile_definitions(hermes_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
endif()
if(MSVC)
  target_compile_options(hermes_core PUBLIC /utf-8 /permissive- /Zc:__cplusplus /await:strict)
endif()

qt_add_executable(hermes WIN32
  src/main.cpp
  src/overlay.h src/overlay.cpp
  src/picker.h src/picker.cpp
  src/devicewindow.h src/devicewindow.cpp
  src/hotkeys.h src/hotkeys.cpp
  src/mainwindow.h src/mainwindow.cpp
)
target_link_libraries(hermes PRIVATE hermes_core Qt6::Widgets Qt6::Multimedia Qt6::MultimediaWidgets)
qt_add_resources(hermes voice_server PREFIX "/" BASE scripts FILES scripts/hermes_voice.py) # Hermes writes it out and runs it
target_compile_definitions(hermes PRIVATE HERMES_VERSION="${PROJECT_VERSION}")
if(WIN32)
  target_link_libraries(hermes PRIVATE user32)
  set_target_properties(hermes PROPERTIES OUTPUT_NAME Hermes)
endif()

option(HERMES_TESTS "Build the tests" ON)
if(HERMES_TESTS)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  enable_testing()
  add_executable(hermes_tests tests/test_core.cpp)
  target_link_libraries(hermes_tests PRIVATE hermes_core Qt6::Test)
  add_test(NAME core COMMAND hermes_tests)
endif()
