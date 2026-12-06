#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
copy_test_work=$(mktemp -d)
trap 'rm -rf "$copy_test_work"' EXIT
copy_test_flags=(-std=c++17 -O2 -Wall -Wextra -Werror -pedantic -pthread)
"$CXX" "${copy_test_flags[@]}" Tests/Portable/test_v86331_exe_copy.cpp -o "$copy_test_work/exe_copy"
"$copy_test_work/exe_copy"
"$CXX" "${copy_test_flags[@]}" Tests/Portable/test_v8633_client_health.cpp -o "$copy_test_work/health"
"$copy_test_work/health"
# These are real portable production-policy/health tests, not Windows API mocks.
# Native Win32/MFC/SMB behavior still needs the Windows acceptance checklist.
