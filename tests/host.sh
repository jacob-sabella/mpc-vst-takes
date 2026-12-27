#!/bin/sh
# Runs the built native plugin through the VST2 ABI (after build.sh) and leaves its screen in build/screen.txt.
set -e
cd "$(dirname "$0")/.."
SDK=${MPC_SDK:-vendor/mpc-plugin-builder-sdk}
${CXX:-g++} -std=c++17 -O1 -I"$SDK/framework" tests/host_test.cpp -U_GNU_SOURCE -o build/host_test -rdynamic -ldl
build/host_test build/native/takes.so build/screen.txt
