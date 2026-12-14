cmake_minimum_required(VERSION 3.16)
project(hermit VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(HERMIT_SANITIZE "Build with AddressSanitizer and UBSan" OFF)

find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

file(GLOB_RECURSE HERMIT_SOURCES CONFIGURE_DEPENDS src/*.cpp)
list(FILTER HERMIT_SOURCES EXCLUDE REGEX "src/main\\.cpp$")

# The default sandbox image's Dockerfile is embedded so `hermit sandbox build`
# works from an installed binary.
file(READ ${CMAKE_CURRENT_SOURCE_DIR}/sandbox/Dockerfile HERMIT_SANDBOX_DOCKERFILE)
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/sandbox/dockerfile.hpp
     CONTENT "#pragma once\nnamespace hermit {\ninline constexpr const char* kSandboxDockerfile = R\"HERMITDOCKERFILE(@HERMIT_SANDBOX_DOCKERFILE@)HERMITDOCKERFILE\";\n}\n"
     @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/sandbox/Dockerfile)

add_library(hermit_core STATIC ${HERMIT_SOURCES})
target_include_directories(hermit_core PUBLIC src ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(hermit_core PUBLIC OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
target_compile_options(hermit_core PUBLIC -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wno-sign-conversion)
target_compile_definitions(hermit_core PUBLIC HERMIT_VERSION="${PROJECT_VERSION}")
if(HERMIT_SANITIZE)
  target_compile_options(hermit_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(hermit_core PUBLIC -fsanitize=address,undefined)
endif()

add_executable(hermit src/main.cpp)
target_link_libraries(hermit PRIVATE hermit_core)
install(TARGETS hermit RUNTIME DESTINATION bin)

enable_testing()
file(GLOB HERMIT_TESTS CONFIGURE_DEPENDS tests/*.cpp)
add_executable(hermit_tests ${HERMIT_TESTS})
target_include_directories(hermit_tests PRIVATE tests)
target_link_libraries(hermit_tests PRIVATE hermit_core)
add_test(NAME unit COMMAND hermit_tests)
