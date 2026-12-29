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

# The page of `hermit remote` is embedded too: the binary serves it without any files next to it.
set(HERMIT_WEB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/remote/web)
file(READ ${HERMIT_WEB_DIR}/index.html HERMIT_WEB_INDEX_HTML)
file(READ ${HERMIT_WEB_DIR}/login.html HERMIT_WEB_LOGIN_HTML)
file(READ ${HERMIT_WEB_DIR}/app.js HERMIT_WEB_APP_JS)
file(READ ${HERMIT_WEB_DIR}/style.css HERMIT_WEB_STYLE_CSS)
file(READ ${HERMIT_WEB_DIR}/favicon.svg HERMIT_WEB_FAVICON_SVG)
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/remote/assets.hpp
     CONTENT "#pragma once\nnamespace hermit::remote {\ninline constexpr const char* kWebIndexHtml = R\"HERMITWEB(@HERMIT_WEB_INDEX_HTML@)HERMITWEB\";\ninline constexpr const char* kWebLoginHtml = R\"HERMITWEB(@HERMIT_WEB_LOGIN_HTML@)HERMITWEB\";\ninline constexpr const char* kWebAppJs = R\"HERMITWEB(@HERMIT_WEB_APP_JS@)HERMITWEB\";\ninline constexpr const char* kWebStyleCss = R\"HERMITWEB(@HERMIT_WEB_STYLE_CSS@)HERMITWEB\";\ninline constexpr const char* kWebFaviconSvg = R\"HERMITWEB(@HERMIT_WEB_FAVICON_SVG@)HERMITWEB\";\n}\n"
     @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             ${HERMIT_WEB_DIR}/index.html ${HERMIT_WEB_DIR}/login.html ${HERMIT_WEB_DIR}/app.js ${HERMIT_WEB_DIR}/style.css
             ${HERMIT_WEB_DIR}/favicon.svg)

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
