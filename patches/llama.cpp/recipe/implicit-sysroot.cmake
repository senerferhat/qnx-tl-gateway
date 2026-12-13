# The SDP sysroot include dir is the compiler's own C include dir: never pass it as -isystem (that puts it before libc++'s
# headers and breaks <cstddef> and friends). Loaded through CMAKE_PROJECT_INCLUDE, after the compilers are detected.
list(APPEND CMAKE_C_IMPLICIT_INCLUDE_DIRECTORIES $ENV{QNX_TARGET}/usr/include)
list(APPEND CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES $ENV{QNX_TARGET}/usr/include)
