#!/bin/sh
# SPDX-License-Identifier: LGPL-3.0-or-later
# Optional camera-path test.  Needs chromium, ffmpeg and the frames from run.sh.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${OUT:-"$here/out"}
node "$here/browser_test.js" "$out"
