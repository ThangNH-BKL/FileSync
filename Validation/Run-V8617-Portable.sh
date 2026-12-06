#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
CXX="$CXX" bash Validation/Run-V8616-Portable.sh
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread \
  Tests/Portable/test_v8617_app_root_tree.cpp -o "$scratch/tree"
"$scratch/tree"
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic -fsyntax-only \
  -IValidation/WinApiStub Validation/Compile-V8613-Binding.cpp
python3 Validation/Check-V8617-Source.py
