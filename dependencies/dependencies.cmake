include_guard(GLOBAL)

########################################################################
# Dependencies

########################################################################
# Catch2

message(STATUS "Setting up Catch2...")

find_package(Catch2 3 CONFIG QUIET)

if(Catch2_FOUND)
  message(STATUS "Using installed Catch2 package")
endif()

if(NOT Catch2_FOUND)
  if(NOT DEFINED FETCHCONTENT_BASE_DIR)
    set(FETCHCONTENT_BASE_DIR "${CMAKE_BINARY_DIR}/dependencies" CACHE PATH
      "Directory used to populate dependencies")
  endif()

  include(FetchContent)

  message(STATUS "Providing Catch2 with FetchContent")

  FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.16.0
  )
  FetchContent_MakeAvailable(Catch2)
endif()

include(CTest)
include(Catch)

########################################################################
# stdexec
set(STDEXEC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(STDEXEC_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(STDEXEC_BUILD_DOCS OFF CACHE BOOL "" FORCE)

include(FetchContent)

FetchContent_Declare(
  stdexec
  GIT_REPOSITORY https://github.com/NVIDIA/stdexec.git
  GIT_TAG        6d7ad689f4d4831c5136e4abe1c601f9a3b64e43
)
FetchContent_MakeAvailable(stdexec)
# later add: target_link_libraries(${TARGET_MAIN_TESTS} PRIVATE STDEXEC::stdexec)

########################################################################
# capy
set(BOOST_CAPY_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BOOST_CAPY_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BOOST_CAPY_BUILD_BENCH OFF CACHE BOOL "" FORCE)

include(FetchContent)

FetchContent_Declare(capy
    GIT_REPOSITORY https://github.com/cppalliance/capy.git
    GIT_TAG develop
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(capy)

# later add: target_link_libraries(${TARGET_MAIN_TESTS} PRIVATE Boost::capy)

########################################################################
# corosio
set(BOOST_COROSIO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BOOST_COROSIO_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BOOST_COROSIO_BUILD_BENCH OFF CACHE BOOL "" FORCE)

include(FetchContent)

FetchContent_Declare(corosio
        GIT_REPOSITORY https://github.com/cppalliance/corosio.git
        GIT_TAG develop
        GIT_SHALLOW TRUE)
FetchContent_MakeAvailable(corosio)

# later add: target_link_libraries(${TARGET_MAIN_TESTS} PRIVATE Boost::corosio)

# # if unix and not apple, then add liburing
# if(UNIX AND NOT APPLE)
#   # liburing
#   find_package(PkgConfig)
#   pkg_check_modules(liburing REQUIRED IMPORTED_TARGET GLOBAL liburing>=2.0)
#   # later add: target_link_libraries(${TARGET_MAIN_TESTS} PRIVATE PkgConfig::liburing)
# endif()