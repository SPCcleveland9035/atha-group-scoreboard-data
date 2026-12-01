cmake_minimum_required(VERSION 3.16)
project(scoreboard-text VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(libobs REQUIRED)
find_package(obs-frontend-api REQUIRED)

add_library(scoreboard-text MODULE scoreboard-text.cpp)
target_link_libraries(scoreboard-text PRIVATE OBS::libobs OBS::obs-frontend-api)
set_target_properties(scoreboard-text PROPERTIES PREFIX "")

if(MSVC)
  target_compile_options(scoreboard-text PRIVATE /W3 /utf-8 /wd4996)
endif()
