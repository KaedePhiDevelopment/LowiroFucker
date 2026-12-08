cmake_minimum_required(VERSION 3.22)
project(lowirofucker C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Dobby: Android inline hook engine

set(Plugin.Android.BionicLinkerUtil ON)
add_subdirectory(third_party/Dobby)

add_library(native-hook SHARED native-hook.c)

target_include_directories(native-hook PRIVATE third_party/Dobby/include)

find_library(log-lib log)
target_link_libraries(native-hook ${log-lib} dl dobby_static)
