# Runs the exported film player as real ESP32-S3 firmware, inside QEMU. See run.sh.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
project(film_test)
