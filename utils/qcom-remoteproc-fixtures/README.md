# Qualcomm remoteproc DT fixtures

`utils/qcom-remoteproc-fixtures.sh OUT [SOURCE_TREE]` expands the mandated
upstream machine descriptions and compiles the result into `OUT`. It never
modifies `SOURCE_TREE`, which defaults to `LINUX_SRC` or `/mnt/linux-mainline`.
Missing fixture sources are reported as `SKIP` and omitted from the archive.

The build invokes the script for the current output tree and installs available
DTBs below `/tests/qcom-remoteproc/` in `test-initramfs.cpio`. The
`qcom-rproc-binding` self test reads those files through libfdt. It checks the
actual compatible strings selected by the driver registry, enabled state,
memory-region, and interrupt/clock/power-domain description for Q6V5 devices.
Every remoteproc
node in every listed fixture must match an expectation. It does not map MMIO
or execute SCM.

The fixture set deliberately includes implementations that are not yet present:
WCNSS/Pronto on MSM8916 and SOCCP on Glymur. The
test reports these as explicit missing support rather than treating them as
passing.
