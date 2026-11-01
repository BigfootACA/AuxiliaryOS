#!/bin/bash
# SPDX-License-Identifier: LGPL-3.0-or-later
set -euo pipefail
top=$(cd "$(dirname "$0")/.."&&pwd)
output=${1:?Usage: fsbench-test.sh OUTPUT_DIRECTORY}
mkdir -p "$output"
cc -std=gnu23 -I"$top/include" -I"$top/include/arch" \
    -I"$top/libs/cjson/upstream" "$top/user/fsbench/tests.c" \
    "$top/libs/cjson/upstream/cJSON.c" -pthread \
    -Wl,--wrap=syscall -Wl,--wrap=open -Wl,--wrap=pthread_join \
    -o "$output/fsbench-tests"
"$output/fsbench-tests" "$output/workload"
BUILD_DIR="$output" LOG="$output/self-check.json" "$top/utils/run-fsbench.sh" --self-check
