cmake_minimum_required(VERSION 3.24)
project(freetype_cpp LANGUAGES C CXX)

include(FetchContent)
include(GNUInstallDirs)
FetchContent_Declare(freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG        VER-2-15-0 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none # only downloads; added below, with our settings
)
# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(freetype tl_expected span_lite)
find_package(Threads REQUIRED) # the header has a std::mutex

# Nothing from the system: by default FreeType takes the zlib, bzip2, libpng, HarfBuzz and Brotli that it finds there.
foreach(library ZLIB BZIP2 PNG HARFBUZZ BROTLI HVF)
    set(FT_DISABLE_${library} ON)
endforeach()
set(SKIP_INSTALL_ALL ON) # ours, below, puts everything where it cannot overwrite a system FreeType
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(${freetype_SOURCE_DIR} ${freetype_BINARY_DIR} EXCLUDE_FROM_ALL)
set_target_properties(freetype PROPERTIES INTERFACE_INCLUDE_DIRECTORIES
    "$<BUILD_INTERFACE:${freetype_BINARY_DIR}/include;${freetype_SOURCE_DIR}/include>;$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/freetype_cpp>")

add_library(freetype_cpp INTERFACE)
add_library(freetype_cpp::freetype_cpp ALIAS freetype_cpp) # same name as after find_package
target_include_directories(freetype_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # freetype_cpp/ first: our FreeType headers and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/freetype_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(freetype_cpp INTERFACE freetype Threads::Threads)
target_compile_features(freetype_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(freetype_cpp CONFIG) + freetype_cpp::freetype_cpp.
install(FILES include/freetype.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# FreeType's headers, the library and the stand-ins in subdirectories, so they never overwrite another package's copy
# of the same files. ftconfig.h and ftoption.h are the ones made for this build.
install(DIRECTORY ${freetype_SOURCE_DIR}/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/freetype_cpp
    PATTERN internal EXCLUDE PATTERN ftconfig.h EXCLUDE PATTERN ftoption.h EXCLUDE)
install(DIRECTORY ${freetype_BINARY_DIR}/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/freetype_cpp)
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/freetype_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/freetype_cpp/nonstd)
install(TARGETS freetype_cpp freetype EXPORT freetype_cpp-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/freetype_cpp)
install(EXPORT freetype_cpp-targets NAMESPACE freetype_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/freetype_cpp)
install(FILES cmake/freetype_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/freetype_cpp)

enable_testing()
add_executable(freetype_test test/freetype_test.cpp)
target_link_libraries(freetype_test PRIVATE freetype_cpp)
add_test(NAME freetype_test COMMAND freetype_test)
