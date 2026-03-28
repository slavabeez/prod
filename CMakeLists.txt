cmake_minimum_required(VERSION 3.15)
project(hft_core VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Оптимизации для производительности
if(MSVC)
    add_compile_options(/O2 /Ot /GL /arch:AVX2)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    add_compile_options(-O3 -march=native -mtune=native)
endif()

# Статическая библиотека
add_library(hft_core STATIC
    hft_core.cpp
)

target_include_directories(hft_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Инструкции для Rust bindgen (через cmake --install)
install(FILES hft_core.h DESTINATION include)
install(TARGETS hft_core DESTINATION lib)
