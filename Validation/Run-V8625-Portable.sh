#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic Tests/Portable/test_v8625_verification_benchmark.cpp -o "$work/test"
"$work/test"
python3 Validation/Check-V8625-Source.py
