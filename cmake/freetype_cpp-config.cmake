include(CMakeFindDependencyMacro)
find_dependency(Threads) # freetype.hpp has a std::mutex
include("${CMAKE_CURRENT_LIST_DIR}/freetype_cpp-targets.cmake")
