# Qualcomm remoteproc DT fixtures

`utils/qcom-remoteproc-fixtures.sh OUT [SOURCE_TREE]` expands the mandated
upstream machine descriptions and compiles the result into `OUT`. It never
modifies `SOURCE_TREE`, and `SOURCE_TREE` defaults to `/mnt/linux-mainline`.

The build invokes the script for the current output tree and installs the four
DTBs below `/tests/qcom-remoteproc/` in `test-initramfs.cpio`. The
`qcom-rproc-binding` self test reads those files through libfdt. It checks the
actual compatible strings selected by the driver registry, enabled state,
memory-region count, and interrupt/clock/power-domain description. It does not
map MMIO or execute SCM.

The fixture set deliberately includes implementations that are not yet present:
WCNSS/Pronto on MSM8916, GLINK-RPM clients on SDM660, and SOCCP on Glymur. The
test reports these as explicit missing support rather than treating them as
passing.
