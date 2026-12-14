cmake_minimum_required(VERSION 3.16)
project(inputstream.ac4 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(KODI_INCLUDE_DIR "" CACHE PATH "include folder of Kodi's kodi-dev-kit")
set(FFMPEG_DIR "" CACHE PATH "install folder of the static FFmpeg that build.ps1 makes")

add_library(inputstream.ac4 SHARED src/Main.cpp)
target_include_directories(inputstream.ac4 PRIVATE ${KODI_INCLUDE_DIR} ${FFMPEG_DIR}/include)
target_compile_definitions(inputstream.ac4 PRIVATE BUILD_KODI_ADDON TARGET_WINDOWS NOMINMAX
  WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS __STDC_CONSTANT_MACROS
  ADDON_GLOBAL_VERSION_MAIN_USED ADDON_GLOBAL_VERSION_GENERAL_USED
  ADDON_GLOBAL_VERSION_FILESYSTEM_USED ADDON_INSTANCE_VERSION_INPUTSTREAM_USED)
target_compile_options(inputstream.ac4 PRIVATE /utf-8 /W3)
target_link_libraries(inputstream.ac4 PRIVATE ${FFMPEG_DIR}/lib/avformat.lib
  ${FFMPEG_DIR}/lib/avcodec.lib ${FFMPEG_DIR}/lib/swresample.lib ${FFMPEG_DIR}/lib/avutil.lib
  bcrypt ole32 user32)
