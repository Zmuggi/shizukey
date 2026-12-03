# Runs the host test client on the real ESP-IDF build (mbedTLS config, 32-bit
# arithmetic) inside QEMU, talking to fake_adbd on the host via open_eth.
cmake_minimum_required(VERSION 3.16)
set(EXTRA_COMPONENT_DIRS ../../components $ENV{IDF_PATH}/examples/common_components/protocol_examples_common)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(shizukey_qemu_test)
