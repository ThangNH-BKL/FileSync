#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++};work=$(mktemp -d);trap 'rm -rf "$work"' EXIT
flags=(-std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread)
"$CXX" "${flags[@]}" Tests/Portable/test_v8632_segmented_queue.cpp -o "$work/test"
"$work/test"
if [[ ${1:-} == --million ]]; then "$work/test" 1000000; fi
python3 Validation/Check-V8632-Source.py
