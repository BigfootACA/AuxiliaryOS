# Synthetic OF fixtures

`make O=... fdt-shape-fixtures` generates DTS and DTB files in the output
directory. The test initramfs packages the DTBs under `/fdt-shape/`.
No vendor DTB or generated source belongs in the repository.

| Profile | Nodes | Properties | Phandles | `/soc` children | Max depth |
| --- | ---: | ---: | ---: | ---: | ---: |
| small | 300 | 1600 | 80 | 30 | 6 |
| medium | 2655 | 12500 | 1073 | 282 | 6 |
| large | 5310 | 24511 | 2147 | 564 | 6 |

Generation uses a fixed random seed. The trees exercise inherited cell widths,
interrupt parents, Linux and standard phandles, disabled and enabled nodes,
multiple compatible strings, aliases, and phandle argument lists.

`driver_selftest=of-api-conformance,fdt-scan-bench kernel_only_test` runs both
blob backends through the common API and measures the largest fixture. The
benchmark reports the blob scan before indexing and the indexed scan, relative
to a full libfdt traversal in the same guest. Its node-count scaling check uses
the medium and large trees to reject quadratic construction.
