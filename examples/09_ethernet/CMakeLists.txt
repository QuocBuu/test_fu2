cmake_minimum_required(VERSION 3.22)
project(09_ethernet C ASM)
include(${CMAKE_CURRENT_LIST_DIR}/../common/gsafe.cmake)
gsafe_example(main.c)
