#!/usr/bin/env bash
# Run in Linux/WSL from a clean checkout. No Windows GUI or live network.
set -euo pipefail
cd "$(dirname "$0")/.."
root="$(mktemp -d)"
trap 'rm -rf -- "$root"' EXIT
export TMPDIR="$root"
compiler="${CXX:-g++}"
flags=(-std=c++17 -ICommon -pthread -O1 -Wall -Wextra -Wno-unknown-pragmas)
count=0
for unit in Tests/Portable/*.cpp Tests/v5/*.cpp; do
    name="$(basename "$unit" .cpp)"
    extra=()
    case "$unit" in
        Tests/v5/*) extra=(Common/ByteRangeDelta.cpp Common/V5Wire.cpp) ;;
        *skip_log.cpp|*fair_recovery.cpp) extra=(-IValidation/PortableFilterStub Common/ExtensionFilter.cpp Common/Protocol.cpp) ;;
        *log_folder.cpp) extra=(-IValidation/PortableFilterStub Common/ExtensionFilter.cpp) ;;
        *instance_mock.cpp|*delete_mock.cpp|*8613_binding.cpp) extra=(-IValidation/WinApiStub) ;;
    esac
    printf 'Running %s\n' "$name"
    "$compiler" "${flags[@]}" "$unit" "${extra[@]}" -o "$root/$name"
    (cd "$root" && "./$name")
    count=$((count+1))
done
echo "PASS $count executables"
if [[ "${1:-}" == "--million" ]]; then
    (cd "$root" && ./test_v8632_segmented_queue 1000000)
fi
