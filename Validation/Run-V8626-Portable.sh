#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$CXX" -std=c++17 -O2 -Wall -Wextra -Werror -pedantic Tests/Portable/test_v8626_client_server_ip.cpp -o "$work/test"
"$work/test"
python3 Validation/Check-V8626-Source.py
