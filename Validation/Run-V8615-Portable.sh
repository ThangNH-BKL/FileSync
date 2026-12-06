#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX="${CXX:-g++}"
CXX="$CXX" bash Validation/Run-V8614-Portable.sh
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic \
  Tests/Portable/test_v8615_root_plan.cpp -o "$work/root_plan"
"$work/root_plan"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -fsyntax-only \
  -IValidation/WinApiStub Validation/Compile-V8613-Binding.cpp
python3 Validation/Check-V8615-Source.py
