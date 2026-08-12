# vanetza-ns3: Out-of-tree NS-3 module bridging Vanetza (ETSI ITS-G5) with NS-3
#
# This module is built as an independent CMake project. It consumes:
#   - NS-3.40 build artifacts (headers in <ns-3.40>/build/include,
#     shared libs in <ns-3.40>/build/lib)
#   - Vanetza shared libraries (installed to /usr/local, found via find_library)
#
# Usage:
#   cmake -S . -B build -DNS3_BUILD_DIR=/path/to/ns-3.40/build
#   cmake --build build -j

cmake_minimum_required(VERSION 3.10)
project(vanetza-ns3 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---------------------------------------------------------------------------
# Locate NS-3.40 build tree
# ---------------------------------------------------------------------------
set(NS3_BUILD_DIR "" CACHE PATH "Path to the NS-3 build directory (<ns-3.40>/build)")

if(NOT NS3_BUILD_DIR)
    message(FATAL_ERROR
        "NS-3 not located. Pass -DNS3_BUILD_DIR=<ns-3.40>/build on the command line.")
endif()

if(NOT EXISTS "${NS3_BUILD_DIR}/include/ns3/core-module.h")
    message(FATAL_ERROR "NS-3 headers not found under ${NS3_BUILD_DIR}/include")
endif()

set(NS3_INCLUDE_DIR "${NS3_BUILD_DIR}/include")
set(NS3_LIB_DIR "${NS3_BUILD_DIR}/lib")

# Modules used by this bridge.
set(NS3_MODULES core network mobility wifi propagation internet)

set(NS3_LIBS)
foreach(_mod ${NS3_MODULES})
    file(GLOB _libs "${NS3_LIB_DIR}/libns3.40-${_mod}*.so")
    list(APPEND NS3_LIBS ${_libs})
endforeach()

if(NOT NS3_LIBS)
    message(FATAL_ERROR "No NS-3 shared libraries found under ${NS3_LIB_DIR}")
endif()

message(STATUS "NS-3 build dir: ${NS3_BUILD_DIR}")
message(STATUS "NS-3 libraries: ${NS3_LIBS}")

# ---------------------------------------------------------------------------
# Locate Vanetza
# ---------------------------------------------------------------------------
set(VANETZA_PREFIX "${VANETZA_PREFIX}" CACHE PATH "Vanetza install prefix")
if(NOT VANETZA_PREFIX)
    set(VANETZA_PREFIX "/usr/local")
endif()

find_library(VANETZA_COMMON_LIB  vanetza_common  PATHS "${VANETZA_PREFIX}/lib")
find_library(VANETZA_GEONET_LIB  vanetza_geonet  PATHS "${VANETZA_PREFIX}/lib")
find_library(VANETZA_BTP_LIB     vanetza_btp     PATHS "${VANETZA_PREFIX}/lib")
find_library(VANETZA_ACCESS_LIB  vanetza_access  PATHS "${VANETZA_PREFIX}/lib")
find_library(VANETZA_DCC_LIB     vanetza_dcc     PATHS "${VANETZA_PREFIX}/lib")
find_library(VANETZA_NET_LIB     vanetza_net     PATHS "${VANETZA_PREFIX}/lib")
find_library(VANETZA_GEODESY_LIB vanetza_geodesy PATHS "${VANETZA_PREFIX}/lib")

if(NOT VANETZA_COMMON_LIB OR NOT VANETZA_GEONET_LIB OR NOT VANETZA_BTP_LIB OR
   NOT VANETZA_ACCESS_LIB OR NOT VANETZA_DCC_LIB OR NOT VANETZA_NET_LIB)
    message(FATAL_ERROR "Vanetza libraries not found under ${VANETZA_PREFIX}/lib")
endif()

set(VANETZA_LIBS
    ${VANETZA_GEONET_LIB}
    ${VANETZA_BTP_LIB}
    ${VANETZA_ACCESS_LIB}
    ${VANETZA_DCC_LIB}
    ${VANETZA_NET_LIB}
    ${VANETZA_GEODESY_LIB}
    ${VANETZA_COMMON_LIB}
)

set(VANETZA_INCLUDE_DIR "${VANETZA_PREFIX}/include")
message(STATUS "Vanetza prefix: ${VANETZA_PREFIX}")

# ---------------------------------------------------------------------------
# Bridge library
# ---------------------------------------------------------------------------
add_library(vanetza-ns3 STATIC
    model/geo-router.cc
    model/link-layer.cc
    model/gps-service.cc
    model/geo-deployment.cc
    model/geo-metrics.cc
)

target_include_directories(vanetza-ns3 PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${VANETZA_INCLUDE_DIR}
    ${VANETZA_INCLUDE_DIR}/vanetza/asn1/its
    ${VANETZA_INCLUDE_DIR}/vanetza/asn1/security
    ${VANETZA_INCLUDE_DIR}/vanetza/asn1/support
    ${NS3_INCLUDE_DIR}
)

# NS-3 modules are linked with --no-as-needed so their runtime deps resolve.
target_link_libraries(vanetza-ns3 PUBLIC
    -Wl,--no-as-needed
    ${NS3_LIBS}
    -Wl,--as-needed
)

target_link_libraries(vanetza-ns3 PRIVATE ${VANETZA_LIBS})

# Vanetza uses Boost heavily; keep a couple of common Boost libs just in case.
find_package(Boost REQUIRED)
target_include_directories(vanetza-ns3 PUBLIC ${Boost_INCLUDE_DIRS})

# ---------------------------------------------------------------------------
# Example + self-loop test
# ---------------------------------------------------------------------------
option(VANETZA_NS3_BUILD_EXAMPLES "Build example scenarios" ON)
option(VANETZA_NS3_BUILD_TESTS "Build self-loop tests" ON)

if(VANETZA_NS3_BUILD_EXAMPLES)
    add_executable(geo-routing-example examples/geo-routing-example.cc)
    target_link_libraries(geo-routing-example PRIVATE vanetza-ns3)
    target_include_directories(geo-routing-example PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)
endif()

if(VANETZA_NS3_BUILD_TESTS)
    add_executable(geo-router-test test/geo-router-test.cc)
    target_link_libraries(geo-router-test PRIVATE vanetza-ns3)
    target_include_directories(geo-router-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-deployment-test test/geo-deployment-test.cc)
    target_link_libraries(geo-deployment-test PRIVATE vanetza-ns3)
    target_include_directories(geo-deployment-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-broadcast-test test/geo-broadcast-test.cc)
    target_link_libraries(geo-broadcast-test PRIVATE vanetza-ns3)
    target_include_directories(geo-broadcast-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-anycast-test test/geo-anycast-test.cc)
    target_link_libraries(geo-anycast-test PRIVATE vanetza-ns3)
    target_include_directories(geo-anycast-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-metrics-test test/geo-metrics-test.cc)
    target_link_libraries(geo-metrics-test PRIVATE vanetza-ns3)
    target_include_directories(geo-metrics-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-round-trip-test test/geo-round-trip-test.cc)
    target_link_libraries(geo-round-trip-test PRIVATE vanetza-ns3)
    target_include_directories(geo-round-trip-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-verification-test test/geo-verification-test.cc)
    target_link_libraries(geo-verification-test PRIVATE vanetza-ns3)
    target_include_directories(geo-verification-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)

    add_executable(geo-stability-test test/geo-stability-test.cc)
    target_link_libraries(geo-stability-test PRIVATE vanetza-ns3)
    target_include_directories(geo-stability-test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/model)
endif()
