#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
CXX="$CXX" bash Validation/Run-V8618-Portable.sh
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread \
 Tests/Portable/test_v8619_retention.cpp -o "$work/retention"
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread \
 -IValidation/WinApiStub Tests/Portable/test_v8619_delete_mock.cpp -o "$work/delete_mock"
"$work/delete_mock"
"$work/retention"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -fsyntax-only \
 -IValidation/WinApiStub Validation/Compile-V8619-Retention.cpp
python3 Validation/Check-V8619-Source.py
