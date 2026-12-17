#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
out=$(mktemp)
trap 'rm -f "$out"' EXIT
g++ -std=c++17 -Itools/host_tests -Iinclude -Ilib/RTCMemory \
    tools/host_tests/test.cpp lib/RTCMemory/RTCMemory.cpp -o "$out"
"$out"
