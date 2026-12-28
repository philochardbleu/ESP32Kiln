#!/bin/sh
# Tests of sensor decoding and heating supervision - runs on a PC, needs only g++
cd "$(dirname "$0")" && g++ -std=c++11 -Wall -Wextra -o /tmp/esp32kiln_test sensor_test.cpp && /tmp/esp32kiln_test
