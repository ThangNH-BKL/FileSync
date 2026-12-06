#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX="${CXX:-g++}"
bash Validation/Run-V8611-Portable.sh
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -O1 \
 Tests/Portable/test_v8612_ui_and_identity.cpp -o "$work/v8612_identity"
"$work/v8612_identity"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -O1 \
 -IValidation/WinApiStub Tests/Portable/test_v8612_win_instance_mock.cpp -o "$work/v8612_instance_mock"
"$work/v8612_instance_mock"
"$CXX" -std=c++17 -Wall -Wextra -Werror -pedantic -fsyntax-only \
 -IValidation/WinApiStub Validation/Compile-WinSingleInstance.cpp
python3 Validation/Check-V8612-Source.py
