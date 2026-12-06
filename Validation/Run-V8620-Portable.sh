#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
CXX="$CXX" bash Validation/Run-V8619-Portable.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread Tests/Portable/test_v8620_retention_history.cpp -o "$work/history"
"$work/history"
python3 Validation/Check-V8620-Source.py
