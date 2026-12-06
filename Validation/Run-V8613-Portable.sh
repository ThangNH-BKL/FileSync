#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX="${CXX:-g++}"
CXX="$CXX" bash Validation/Run-V8612-Portable.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic \
    Tests/Portable/test_v8613_layout.cpp -o "$work/layout"
"$work/layout"
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic \
 -IValidation/WinApiStub Tests/Portable/test_v8613_binding.cpp -o "$work/binding"
"$work/binding"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -fsyntax-only \
    -IValidation/WinApiStub Validation/Compile-V8613-Binding.cpp
python3 Validation/Check-V8613-Source.py
