cmake_minimum_required(VERSION 3.16)
project(ember VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON) # POSIX functions (clock_gettime, getaddrinfo, ...)

option(EMBER_SANITIZE "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)
option(EMBER_FUZZ "Build libFuzzer targets (clang only)" OFF)

find_package(CURL REQUIRED)
find_package(SQLite3 REQUIRED)
find_package(Threads REQUIRED)

file(GLOB EMBER_SRC CONFIGURE_DEPENDS src/*.c third_party/*.c)
list(REMOVE_ITEM EMBER_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c)
set(EMBER_PLATFORM_SRC
    src/platform/net.c src/platform/thread.c src/platform/paths.c src/platform/service.c)

add_library(ember_core STATIC ${EMBER_SRC} ${EMBER_PLATFORM_SRC})
target_include_directories(ember_core PUBLIC src src/platform third_party)
target_link_libraries(ember_core PUBLIC CURL::libcurl SQLite::SQLite3 Threads::Threads)

if(WIN32)
  target_link_libraries(ember_core PUBLIC ws2_32)
  target_compile_definitions(ember_core PUBLIC _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0601)
endif()

if(MSVC)
  target_compile_options(ember_core PRIVATE /W3)
else()
  target_compile_options(ember_core PRIVATE -Wall -Wextra -Wno-unused-result)
endif()

if(EMBER_SANITIZE AND NOT MSVC)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
  target_compile_options(ember_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(ember_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(ember src/main.c)
target_link_libraries(ember PRIVATE ember_core)

enable_testing()
add_executable(ember_tests tests/test_unit.c)
target_link_libraries(ember_tests PRIVATE ember_core)
add_test(NAME unit COMMAND ember_tests)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME integration
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration.py $<TARGET_FILE:ember>)
endif()

if(EMBER_FUZZ)
  foreach(t json http)
    add_executable(fuzz_${t} tests/fuzz_${t}.c)
    target_compile_options(fuzz_${t} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_options(fuzz_${t} PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(fuzz_${t} PRIVATE ember_core)
  endforeach()
endif()

install(TARGETS ember RUNTIME DESTINATION bin)
