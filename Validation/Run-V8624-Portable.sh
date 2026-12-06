#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread Tests/Portable/test_v8624_fast_unchanged.cpp -o "$work/verify"
"$work/verify"
python3 Validation/Check-V8624-Source.py
