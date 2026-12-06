#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
CXX="${CXX:-g++}"
bash Validation/Run-V8610-Portable.sh
python3 Validation/Check-V8611-Source.py
