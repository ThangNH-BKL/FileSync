#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
CXX="$CXX" bash Validation/Run-V869-Portable.sh
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic -pthread \
  Tests/Portable/test_v8610_host_ui.cpp -o "$work/v8610_ui"
"$work/v8610_ui"
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic \
  Validation/PortableServerHostActions.cpp -o "$work/v8610_layout"
"$work/v8610_layout"
python3 Validation/Check-V8610-Source.py
