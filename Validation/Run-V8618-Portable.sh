#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
CXX="$CXX" bash Validation/Run-V8617-Portable.sh
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
"$CXX" -std=c++17 -O2 -pthread -Wall -Wextra -Werror -pedantic -Wno-unknown-pragmas \
 -IValidation/PortableFilterStub Tests/Portable/test_v8618_log_folder.cpp Common/ExtensionFilter.cpp -o "$scratch/log_folder"
"$scratch/log_folder"
python3 Validation/Check-V8618-Source.py
