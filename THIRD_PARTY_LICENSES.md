# Third-Party Licenses

Serpent itself is licensed under the GNU General Public License v3.0 (see [LICENSE](LICENSE)). The release binaries include or link against the following third-party components:

## Magisk (`magiskboot` v31.1)

- **Upstream**: https://github.com/topjohnwu/Magisk
- **Version**: `v31.1`
- **Bundled binary**: `stage1/bin/magiskboot` (extracted from `lib/arm64-v8a/libmagiskboot.so` in `Magisk-v31.1.apk`, SHA-256 `97e9ec75731103d31c9e1effca7a50c6444309ce8f78c2ec27e9fe721da4bb54`)
- **Copyright**: Copyright (C) topjohnwu and Magisk contributors
- **License**: GNU General Public License v3.0 (full text in [LICENSE](LICENSE))
- **Corresponding source**:
  - Tag: https://github.com/topjohnwu/Magisk/releases/tag/v31.1
  - Source archive: https://github.com/topjohnwu/Magisk/archive/refs/tags/v31.1.tar.gz

## Android NDK (Bionic `libc` & LLVM `compiler-rt`)

- **Upstream**: https://developer.android.com/ndk / https://android.googlesource.com/platform/bionic
- **Usage**: Statically linked into `stage1/bin/gpt_rename`, `stage2/bin/devinfotool`, and `stage2/bin/bcb`
- **License**:
  - Bionic `libc`: BSD-2-Clause, BSD-3-Clause, and Apache License 2.0
  - LLVM `compiler-rt`: Apache License 2.0 with LLVM Exception

## Device Runtime Libraries (Not Distributed)

Serpent does **not** bundle or redistribute `qseecomd`, `/vendor/lib64/*`, `/system/lib64/*`, `/apex/*`, or `libpng.so`. Those files are read directly from the user's own device at runtime.
