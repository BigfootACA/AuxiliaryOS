#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Exercise bootloader image budget boundaries with sparse image files."""

from pathlib import Path
import subprocess
import sys
import tempfile


def main():
    output = Path(sys.argv[1])
    output.mkdir(parents=True, exist_ok=True)
    checker = Path(__file__).with_name("check-kernel-image-size.py")
    limit = 0x03180000
    reserve = 4 * 1024 * 1024
    source = "ABL LinuxLoader: TagsAddress - KernelLoadAddress"
    with tempfile.TemporaryDirectory(prefix="image-size-", dir=output) as temp:
        directory = Path(temp)
        config = directory / "auto.conf"
        image = directory / "kernel.kern"

        def check(size, maximum, headroom, expected):
            config.write_text(
                f"CONFIG_KERNEL_IMAGE_MAX_SIZE={maximum:#x}\n"
                f"CONFIG_KERNEL_IMAGE_HEADROOM={headroom}\n"
                f'CONFIG_KERNEL_IMAGE_LIMIT_SOURCE="{source}"\n')
            with image.open("wb") as stream:
                stream.truncate(size)
            result = subprocess.run(
                [sys.executable, "-B", str(checker), str(image), str(config)],
                capture_output=True, text=True)
            assert result.returncode == expected, result.stdout + result.stderr
            if maximum:
                message = result.stdout + result.stderr
                assert source in message, message
                assert f"limit {maximum}" in message, message
                assert f"reserve {headroom}" in message, message

        for size in (limit - reserve - 1, limit - reserve):
            check(size, limit, reserve, 0)
        for size in (limit - reserve + 1, limit, limit + 1, 56303119):
            check(size, limit, reserve, 1)
        check(limit + 1, 0, reserve, 0)
        check(1, limit, limit, 1)
        check(1, limit, limit + 1, 1)
    print("PASS: image budget boundaries, reserve, limit source and disabled check")


if __name__ == "__main__":
    main()
