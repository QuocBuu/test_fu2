cmake_minimum_required(VERSION 3.22)
project(05_eeprom C ASM)
include(${CMAKE_CURRENT_LIST_DIR}/../common/gsafe.cmake)
gsafe_example(main.c)
