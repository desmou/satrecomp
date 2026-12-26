// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
//
// The archives a player's ROM sets come in: .zip (stored, deflated or LZMA, zip64 too) and .7z (LZMA, LZMA2,
// PPMd, BCJ/BCJ2/ARM/Delta filters; solid or not), the two that MAME, FinalBurn Neo and RetroArch read, and .rar
// (RAR 2.9-4 and RAR 5, solid or not; not encrypted or in parts), the one ROM packs from other sites come in. Which
// one a file is comes from its first bytes, not its name. Only read, never changed. Each zip or 7z entry carries the
// CRC32 its archive records, so a set's files can be found by checksum without unpacking anything; Read unpacks one
// and checks it against that CRC. A solid 7z's block is unpacked once and kept for the next Read.
// A rar's CRC32s are worked out as it is opened (libarchive does not give the rar's own, though it checks them as it
// unpacks), so opening a rar unpacks it once; a solid rar's files are then kept as they are unpacked on the way to
// the one asked for, so reading a whole set unpacks it once more, not once a file.
//
// The 7z decoder is Igor Pavlov's LZMA SDK (public domain, lzma/); deflate is zlib's; rar is libarchive's (BSD,
// its own decoder, not RarLab's unRAR: archive.cmake downloads it). Build: archive.cmake (the target recomp_archive,
// with rar unless RECOMP_ARCHIVE_RAR is OFF), or archive.cpp and lzma/*.c with Z7_PPMD_SUPPORT and Z7_EXTRACT_ONLY
// defined (and for rar RECOMP_ARCHIVE_RAR, with RECOMP_LIBARCHIVE_H and RECOMP_LIBARCHIVE_ENTRY_H the quoted paths of
// libarchive's archive.h and archive_entry.h, which share this file's name).
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace recomp {

// The endings a ROM set's archive is looked for with beside a folder or another set, in this order
inline const std::vector<std::string> &ArchiveEndings() {
    static const std::vector<std::string> endings = {".zip", ".7z", ".rar"};
    return endings;
}
// Whether `name` ends in one of them (any case)
bool HasArchiveEnding(const std::string &name);
// `name` without such an ending ("mvsc.7z" -> "mvsc"); `name` as it is otherwise
std::string WithoutArchiveEnding(const std::string &name);
// <folder>/<name><ending> for each ending, in order (folder "" : just the names)
std::vector<std::string> ArchivePaths(const std::string &folder, const std::string &name);

// One file of an archive read a piece at a time (Archive::OpenFile), for a file too big to hold whole (a disc's
// track): a zip's stored or deflated file read from the archive as asked (deflated: unpacked from its start as far as
// asked, and from its start again when asked for an earlier place, so reads that mostly go forward are cheap); any
// other (a 7z's or rar's, a zip's LZMA one) unpacked whole at the first read. Not checked against its CRC.
class ArchiveFile {
public:
    virtual ~ArchiveFile() = default;
    virtual bool ReadAt(uint64_t at, uint8_t *out, size_t size) = 0;
    uint64_t size = 0;
};

class Archive {
public:
    struct Entry {
        std::string name; // as the archive has it, folders and all ("a/b.bin"), UTF-8
        uint64_t size = 0;
        uint32_t crc = 0;
        bool hasCrc = false; // (a 7z may leave it out; a rar's file that does not unpack has none; a zip always has it)
        size_t index = 0;    // (where it is in the archive)
    };
    enum class Kind { None, Zip, SevenZip, Rar };

    // Reads the archive's list of files (the folders in it left out, and a rar's links). False if `file` cannot be
    // read or is not a zip, 7z or rar (or a rar built without RECOMP_ARCHIVE_RAR, or one whose names are encrypted).
    // `path` (a UTF-8 path; Windows too) is kept for messages.
    bool Open(const std::string &file);
    // One file unpacked, checked against its CRC32. False if it cannot be unpacked (a method not supported: zip's
    // bzip2, deflate64 or zstd; an encrypted file; a damaged archive) or is not what the archive says (a rar: its
    // own CRC, as libarchive checks it).
    bool Read(const Entry &e, std::vector<uint8_t> &data) const;
    // One file to read a piece at a time (ArchiveFile); null if it cannot be opened
    std::unique_ptr<ArchiveFile> OpenFile(const Entry &e) const;
    // Lets go of a solid 7z block kept from the last Read (a solid rar: the files kept, and its open reader)
    void Forget() const;

    std::string path;
    std::vector<Entry> entries;
    Kind kind = Kind::None;

    struct State; // (archive.cpp's: the zip's offsets, the 7z's open file and last block, or the rar's reader; shared by copies)
    std::shared_ptr<State> state;
};

} // namespace recomp
