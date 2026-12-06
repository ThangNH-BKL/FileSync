#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++};work=$(mktemp -d);trap 'rm -rf "$work"' EXIT
flags=(-std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread)
"$CXX" "${flags[@]}" Tests/Portable/test_v8633_client_health.cpp -o "$work/health"
"$work/health"
python3 Validation/Check-V8633-Source.py
