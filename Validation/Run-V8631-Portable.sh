#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d);trap 'rm -rf "$work"' EXIT
flags=(-std=c++17 -O1 -Wall -Wextra -Werror -pedantic -pthread -Wno-unknown-pragmas -IValidation/PortableFilterStub)
"$CXX" "${flags[@]}" Tests/Portable/test_v8631_fair_recovery.cpp Common/ExtensionFilter.cpp Common/Protocol.cpp -o "$work/test"
"$work/test"
for t in v8_queue v869_deferred v8620_retention_history v8621_host_status v8623_host_file_progress v8630_source_identity; do
 "$CXX" "${flags[@]}" "Tests/Portable/test_${t}.cpp" -o "$work/test";"$work/test"
done
