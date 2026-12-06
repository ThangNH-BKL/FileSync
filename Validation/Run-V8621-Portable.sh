#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
CXX="$CXX" bash Validation/Run-V8620-Portable.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread Tests/Portable/test_v8621_host_status.cpp -o "$work/host_status"
"$work/host_status"
python3 Validation/Check-V8621-Source.py
