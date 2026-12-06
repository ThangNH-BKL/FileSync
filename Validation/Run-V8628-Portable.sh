#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX=${CXX:-g++}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
flags=(-std=c++17 -O1 -Wall -Wextra -Werror -pedantic -pthread)
"$CXX" "${flags[@]}" Tests/Portable/test_v8628_client_report.cpp -o "$work/report"
"$work/report"
"$CXX" "${flags[@]}" -Wno-unknown-pragmas -IValidation/PortableFilterStub Tests/Portable/test_v8618_log_folder.cpp Common/ExtensionFilter.cpp -o "$work/filter"
"$work/filter"
for t in v8624_fast_unchanged v8625_verification_benchmark v8626_client_server_ip v8627_default_token v8623_host_file_progress; do
 "$CXX" "${flags[@]}" "Tests/Portable/test_${t}.cpp" -o "$work/test"
 "$work/test"
done
for v in 8618 8624 8625 8626 8627; do python3 "Validation/Check-V${v}-Source.py"; done
python3 Validation/Check-V8628-Source.py
