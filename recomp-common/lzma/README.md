# LZMA SDK 26.06 (the 7z decoder)

The files of Igor Pavlov's LZMA SDK 26.06 (https://www.7-zip.org/sdk.html, `lzma2606.7z`, from
https://github.com/ip7z/7zip/releases/tag/26.06) that `archive.cpp` needs to read a .7z, from its
`C/` folder, unchanged. The LZMA SDK is in the public domain. Compiled with `Z7_PPMD_SUPPORT` and `Z7_EXTRACT_ONLY`
(`archive.cmake`).
