#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-or-later
import os
from pathlib import Path
import subprocess
import tempfile

root=Path(__file__).resolve().parent.parent
source=(root/"kernel/uefi/execution/service-image.c").read_text()
start=source.index("static efi_status finish_image(")
end=source.index("\n#endif",start)
with tempfile.TemporaryDirectory(prefix="efi-finish-",dir=os.environ["O"]) as directory:
    directory=Path(directory)
    body=directory/"finish-image.inc"
    body.write_text(source[start:end])
    binary=directory/"selftest"
    subprocess.run([os.environ.get("HOSTCC","gcc"),"-std=gnu11","-fshort-wchar","-O2","-Wall","-Wextra","-Werror",
        "-idirafter",str(root/"include"),"-idirafter",str(root/"include/stdc"),
        f'-DEFI_FINISH_IMAGE_SOURCE="{body}"',str(root/"utils/test-efi-image-finish.c"),
        "-o",str(binary)],check=True)
    subprocess.run([str(binary)],check=True)
