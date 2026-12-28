# OpenRAC's changes to rac3-decomp

Applied to [rac3-decomp](https://git.openrac.dev/OpenRAC/rac3-decomp) (`games/rac3/decomp`) by `python3 tools/sources.py apply`; how to change them: [docs/SOURCES.md](../../../docs/SOURCES.md).

<!-- patches:begin -->
<!-- Written by tools/sources.py save; do not edit. -->
| Patch | What |
|---|---|
| [0001-fix-the-c-kept-beside-the-original-code-compiles-aga.patch](0001-fix-the-c-kept-beside-the-original-code-compiles-aga.patch) | 16 of the 54 skipped C versions (`#if 0 /* C version */`) no longer compiled: #303 renamed fields and types that they still used by the old names, or declared a function another way. |
<!-- patches:end -->
