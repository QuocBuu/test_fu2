# Include after project(<name> C ASM), then call gsafe_example(<sources>).
# build.sh passes NEON_MDF_PATH and NEON_MDF_PROFILE (normal = UART image, xip = QSPI image).
if(NOT NEON_MDF_PATH)
  message(FATAL_ERROR "Build with examples/build.sh, or pass -DNEON_MDF_PATH=<neon_mdf>/neon-mdf")
endif()
include(${NEON_MDF_PATH}/tools/cmake/project.cmake)
set(GSAFE_COMMON_DIR ${CMAKE_CURRENT_LIST_DIR})

function(gsafe_example)
  neon_mdf_add_executable(${PROJECT_NAME} ${ARGN} ${GSAFE_COMMON_DIR}/board.c)
  target_include_directories(${PROJECT_NAME} PRIVATE ${GSAFE_COMMON_DIR})
  target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra)
  if(NEON_MDF_PROFILE STREQUAL "xip")
    target_compile_definitions(${PROJECT_NAME} PRIVATE GSAFE_XIP=1)
  else()
    target_compile_definitions(${PROJECT_NAME} PRIVATE GSAFE_XIP=0)
  endif()
endfunction()
