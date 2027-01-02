#!/bin/sh
# Tests of sensor decoding, heating supervision and program files - runs on a PC, needs only g++
cd "$(dirname "$0")" || exit 1
for t in sensor profile; do
  g++ -std=c++11 -Wall -Wextra -o /tmp/esp32kiln_$t ${t}_test.cpp && /tmp/esp32kiln_$t || exit 1
done
