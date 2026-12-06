#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
: "${CXX:=g++}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
bash Validation/Run-V866-Portable.sh
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -pthread -O1 -g \
  Tests/Portable/test_v869_deferred.cpp -o "$work/test_v869_deferred"
"$work/test_v869_deferred"
python3 Validation/Check-V869-Source.py
