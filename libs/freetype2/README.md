# FreeType 2

This directory wraps the FreeType 2.14.1 submodule used by the AuxiliaryOS
LVGL userspace library.  The submodule is pinned to upstream tag `VER-2-14-1`
(commit `526ec5c47b9ebccc4754c85ac0c0cdf7c85a5e9b`).

Only the base, TrueType, SFNT, and smooth rasterizer modules are built.  The
source remains under the FreeType License; see `LICENSE.TXT` and
`docs/FTL.TXT`.
