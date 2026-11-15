#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
"""Check the uncompressed image against the configured bootloader budget."""

import argparse
from pathlib import Path
import sys


def check_image(image, config):
    values = {}
    for line in config.read_text().splitlines():
        if line.startswith("CONFIG_") and "=" in line:
            key, value = line.split("=", 1)
            values[key] = value
    limit = int(values.get("CONFIG_KERNEL_IMAGE_MAX_SIZE", "0"), 0)
    if not limit:
        return
    reserve = int(values.get("CONFIG_KERNEL_IMAGE_HEADROOM", "0"), 0)
    source = values.get("CONFIG_KERNEL_IMAGE_LIMIT_SOURCE", '"unspecified"')
    size = image.stat().st_size
    budget = limit - reserve
    details = (f"{size} bytes, budget {budget} bytes "
               f"(limit {limit}, reserve {reserve}); source: {source}")
    if reserve < 0 or budget <= 0:
        raise ValueError("invalid kernel image budget: " + details)
    if size > budget:
        raise ValueError("uncompressed kernel image exceeds bootloader budget: "
                         + details)
    print("kernel image size: " + details)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("image", type=Path)
    parser.add_argument("config", type=Path)
    args = parser.parse_args()
    try:
        check_image(args.image, args.config)
    except (OSError, ValueError) as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
