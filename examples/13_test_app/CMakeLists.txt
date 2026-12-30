cmake_minimum_required(VERSION 3.22)
project(13_test_app C ASM)
include(${CMAKE_CURRENT_LIST_DIR}/../common/gsafe.cmake)
set(page ${CMAKE_BINARY_DIR}/web_page.h)
add_custom_command(OUTPUT ${page}
  COMMAND python3 ${CMAKE_CURRENT_LIST_DIR}/web/embed.py ${CMAKE_CURRENT_LIST_DIR}/web/index.html ${page}
  DEPENDS web/index.html web/embed.py)
gsafe_example(src/main.c src/app.c src/net.c src/mqtt.c src/w5500.c src/text.c src/hal_board.c ${page})
target_include_directories(${PROJECT_NAME} PRIVATE src ${CMAKE_BINARY_DIR})
