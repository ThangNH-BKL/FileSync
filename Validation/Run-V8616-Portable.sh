#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX="${CXX:-g++}"
CXX="$CXX" bash Validation/Run-V8615-Portable.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O1 -g -Wall -Wextra -Werror -pedantic \
  Tests/Portable/test_v8616_binding_dir.cpp -o "$work/binding_dir"
"$work/binding_dir"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -fsyntax-only \
  -IValidation/WinApiStub Validation/Compile-V8613-Binding.cpp
python3 Validation/Check-V8616-Source.py
