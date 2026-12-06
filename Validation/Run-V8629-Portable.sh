#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O1 -Wall -Wextra -Werror -pedantic -Wno-unknown-pragmas -pthread -IValidation/PortableFilterStub Tests/Portable/test_v8629_skip_log.cpp Common/ExtensionFilter.cpp Common/Protocol.cpp -o "$work/skiplog"
"$work/skiplog"
python3 Validation/Check-V8629-Source.py
