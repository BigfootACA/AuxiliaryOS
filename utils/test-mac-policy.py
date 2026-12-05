#!/usr/bin/env python3
"""Assert that the production MAC policy contains no test fixture types."""
import pathlib
import sys

data = pathlib.Path(sys.argv[1]).read_bytes()
if b"test_" in data:
    raise SystemExit("production MAC policy contains a test fixture name")
