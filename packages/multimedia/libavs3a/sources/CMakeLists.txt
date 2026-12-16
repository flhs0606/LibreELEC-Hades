cmake_minimum_required(VERSION 3.16)
project(avs3a VERSION 4.0.0 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT EIGEN3_INCLUDE_DIR)
  find_path(EIGEN3_INCLUDE_DIR NAMES Eigen/Core PATH_SUFFIXES eigen3)
endif()
if(NOT EIGEN3_INCLUDE_DIR)
  message(FATAL_ERROR "EIGEN3_INCLUDE_DIR not set and Eigen/Core not found")
endif()

file(GLOB AVS3_COMMON_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/libavs3_common/*.c")
file(GLOB AVS3_DEC_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/avs3Decoder/src/*.c")
file(GLOB_RECURSE ADM_RENDER_SRCS "${CMAKE_CURRENT_SOURCE_DIR}/adm_render/src/*.cpp")
list(FILTER AVS3_COMMON_SRCS EXCLUDE REGEX "/\\._")
list(FILTER AVS3_DEC_SRCS EXCLUDE REGEX "/\\._")
list(FILTER ADM_RENDER_SRCS EXCLUDE REGEX "/\\._")

add_library(avs3a SHARED
  ${AVS3_COMMON_SRCS}
  ${AVS3_DEC_SRCS}
  ${ADM_RENDER_SRCS}
  src/avs3a_dec_api.cpp
)

set_source_files_properties(${AVS3_COMMON_SRCS} ${AVS3_DEC_SRCS} PROPERTIES
  COMPILE_OPTIONS "-ffp-contract=off;-Wno-incompatible-pointer-types;-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-parentheses;-Wno-misleading-indentation"
)

target_include_directories(avs3a
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/libavs3_common
    ${CMAKE_CURRENT_SOURCE_DIR}/avs3Decoder/include
    ${CMAKE_CURRENT_SOURCE_DIR}/adm_render/include
    ${CMAKE_CURRENT_SOURCE_DIR}/adm_render/include/generated
    ${CMAKE_CURRENT_SOURCE_DIR}/adm_render/src
    ${EIGEN3_INCLUDE_DIR}
)

target_link_libraries(avs3a PRIVATE m)

set_target_properties(avs3a PROPERTIES
  VERSION ${PROJECT_VERSION}
  SOVERSION 4
)

configure_file(
  ${CMAKE_CURRENT_SOURCE_DIR}/avs3a.pc.in
  ${CMAKE_CURRENT_BINARY_DIR}/avs3a.pc
  @ONLY
)

install(TARGETS avs3a
  LIBRARY DESTINATION lib
  ARCHIVE DESTINATION lib
)
install(FILES include/avs3a_dec_api.h DESTINATION include)
install(FILES model/model.bin DESTINATION share/avs3a)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/avs3a.pc DESTINATION lib/pkgconfig)
