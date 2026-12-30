cmake_minimum_required(VERSION 3.22)
project(01_led_buzzer C ASM)
include(${CMAKE_CURRENT_LIST_DIR}/../common/gsafe.cmake)
gsafe_example(main.c)
