#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags=(-std=c++17 -O1 -Wall -Wextra -Werror -pedantic -pthread)
"$CXX" "${flags[@]}" Tests/Portable/test_v8630_source_identity.cpp -o "$work/identity"
"$work/identity"
"$CXX" "${flags[@]}" -IValidation/WinApiStub Tests/Portable/test_v8613_binding.cpp -o "$work/parse"
"$work/parse"
for src in Validation/Compile-V8613-Binding.cpp Validation/Compile-V8619-Retention.cpp Tests/test_v8616_binding.cpp; do
 "$CXX" "${flags[@]}" -fsyntax-only -IValidation/WinApiStub -ICommon "$src"
done
python3 Validation/Check-V8630-Source.py
