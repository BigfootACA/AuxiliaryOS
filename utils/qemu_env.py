# SPDX-License-Identifier: LGPL-3.0-or-later
"""Keep the guest CPU selection out of host-tool environments."""

import os


def capture_guest_cpu():
    """Read the guest CPU request and remove qemu-user's variable."""
    cpu = os.environ.get("GUEST_QEMU_CPU") or os.environ.get("QEMU_CPU")
    os.environ.pop("QEMU_CPU", None)
    return cpu


def default_guest_cpu(accel, requested=None):
    return requested or ("host" if accel == "kvm" else "cortex-a710")
