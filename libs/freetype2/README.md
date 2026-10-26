# FreeType 2

This directory wraps the FreeType 2.14.1 submodule used by the AuxiliaryOS
LVGL userspace library.  The submodule is pinned to upstream tag `VER-2-14-1`
(commit `526ec5c47b9ebccc4754c85ac0c0cdf7c85a5e9b`); the gitlink is the
authoritative pin and `.gitmodules` records only the upstream URL.  The same
pin is listed in `libs/VERSIONS`.

Only the base, TrueType, SFNT, and smooth rasterizer modules are built.  The
upstream `include/` and `src/` trees are compiled through
`FT_CONFIG_OPTIONS_H=lvgl/src/libs/freetype/ftoption.h` and
`FT_CONFIG_MODULES_H=lvgl/src/libs/freetype/ftmodule.h`; the LVGL wrapper
selects the module set.  The source remains under the FreeType License; see
`LICENSE.TXT` and `docs/FTL.TXT`.
