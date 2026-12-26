// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of recomp-common: https://github.com/tmcleroy/recomp-common
#include "archive.h"

#include "lzma/7z.h"
#include "lzma/7zAlloc.h"
#include "lzma/7zCrc.h"
#include "lzma/LzmaDec.h"

#include <zlib.h>

#ifdef RECOMP_ARCHIVE_RAR
// (libarchive's, by their full paths: its archive.h has this one's name)
#include RECOMP_LIBARCHIVE_H
#include RECOMP_LIBARCHIVE_ENTRY_H
#endif

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#endif

namespace recomp {

namespace {

#ifdef _WIN32
std::wstring Wide(const std::string &path) {
    const int length = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide.data(), length);
    return wide;
}
#endif

FILE *OpenRead(const std::string &path) {
#ifdef _WIN32
    const std::wstring wide = Wide(path);
    return wide.empty() ? nullptr : _wfopen(wide.c_str(), L"rb");
#else
    return fopen(path.c_str(), "rb");
#endif
}
bool SeekTo(FILE *f, int64_t at, int origin = SEEK_SET) {
#ifdef _WIN32
    return _fseeki64(f, at, origin) == 0;
#else
    return fseeko(f, static_cast<off_t>(at), origin) == 0;
#endif
}
int64_t Tell(FILE *f) {
#ifdef _WIN32
    return _ftelli64(f);
#else
    return static_cast<int64_t>(ftello(f));
#endif
}
bool ReadAt(FILE *f, int64_t at, void *to, size_t size) {
    return SeekTo(f, at) && fread(to, 1, size, f) == size;
}

uint16_t Le16(const uint8_t *p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t Le32(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
uint64_t Le64(const uint8_t *p) {
    return Le32(p) | (static_cast<uint64_t>(Le32(p + 4)) << 32);
}

uint32_t Crc(const std::vector<uint8_t> &data) {
    uLong crc = crc32(0, nullptr, 0);
    for (size_t at = 0; at < data.size();) {
        const uInt part = static_cast<uInt>(std::min<size_t>(data.size() - at, 1u << 30));
        crc = crc32(crc, data.data() + at, part);
        at += part;
    }
    return static_cast<uint32_t>(crc);
}

void *LzmaAlloc(ISzAllocPtr, size_t size) {
    return size ? malloc(size) : nullptr;
}
void LzmaFree(ISzAllocPtr, void *address) {
    free(address);
}
const ISzAlloc kAlloc = {LzmaAlloc, LzmaFree};

// A file as the LZMA SDK reads it
struct FileStream {
    ISeekInStream vt;
    FILE *file = nullptr;

    static SRes Read(ISeekInStreamPtr p, void *buf, size_t *size) {
        FILE *f = reinterpret_cast<const FileStream *>(p)->file;
        const size_t want = *size;
        *size = want ? fread(buf, 1, want, f) : 0;
        return *size == want || !ferror(f) ? SZ_OK : SZ_ERROR_READ;
    }
    static SRes Seek(ISeekInStreamPtr p, Int64 *pos, ESzSeek origin) {
        FILE *f = reinterpret_cast<const FileStream *>(p)->file;
        const int how = origin == SZ_SEEK_CUR ? SEEK_CUR : origin == SZ_SEEK_END ? SEEK_END : SEEK_SET;
        if (!SeekTo(f, *pos, how)) {
            return SZ_ERROR_READ;
        }
        *pos = Tell(f);
        return SZ_OK;
    }
    FileStream() {
        vt.Read = Read;
        vt.Seek = Seek;
    }
};

std::string Utf8(const std::vector<UInt16> &utf16) {
    std::string out;
    for (size_t i = 0; i < utf16.size() && utf16[i]; i++) {
        uint32_t c = utf16[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < utf16.size() && utf16[i + 1] >= 0xDC00 && utf16[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (utf16[++i] - 0xDC00);
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

} // namespace

bool HasArchiveEnding(const std::string &name) {
    return WithoutArchiveEnding(name).size() != name.size();
}

std::string WithoutArchiveEnding(const std::string &name) {
    for (const std::string &ending : ArchiveEndings()) {
        if (name.size() > ending.size()) {
            const std::string tail = name.substr(name.size() - ending.size());
            if (std::equal(tail.begin(), tail.end(), ending.begin(), [](char a, char b) {
                    return std::tolower(static_cast<unsigned char>(a)) == b;
                })) {
                return name.substr(0, name.size() - ending.size());
            }
        }
    }
    return name;
}

std::vector<std::string> ArchivePaths(const std::string &folder, const std::string &name) {
    std::vector<std::string> paths;
    for (const std::string &ending : ArchiveEndings()) {
        paths.push_back(folder.empty() ? name + ending : folder + "/" + name + ending);
    }
    return paths;
}

struct Archive::State {
    // zip: where each entry's local header is, how it is packed
    struct ZipEntry {
        uint64_t packed = 0, offset = 0;
        uint16_t method = 0, flags = 0;
    };
    std::vector<ZipEntry> zip;

    // 7z: the archive's database, kept open with its file, and the last block unpacked
    mutable std::mutex lock;
    FILE *file = nullptr;
    FileStream stream;
    CLookToRead2 look = {};
    CSzArEx db = {};
    bool haveDb = false;
    mutable UInt32 block = 0xFFFFFFFF;
    mutable Byte *unpacked = nullptr;
    mutable size_t unpackedSize = 0;

    // rar: whether it is solid; its reader, open at the header after the `rarNext`th; a solid one's files unpacked on
    // the way to one asked for (by index)
    bool solid = false;
    void *rar = nullptr; // (libarchive's struct archive)
    size_t rarNext = 0;
    std::map<size_t, std::vector<uint8_t>> kept;
    void CloseRar();

    ~State() {
        CloseRar();
        if (unpacked) {
            ISzAlloc_Free(&kAlloc, unpacked);
        }
        if (haveDb) {
            SzArEx_Free(&db, &kAlloc);
        }
        if (look.buf) {
            ISzAlloc_Free(&kAlloc, look.buf);
        }
        if (file) {
            fclose(file);
        }
    }
};

namespace {

bool OpenZip(FILE *f, std::vector<Archive::Entry> &entries, std::vector<Archive::State::ZipEntry> &zip) {
    // The directory is at the end, after a record that says where (and, in a zip64, a second record before that)
    if (!SeekTo(f, 0, SEEK_END)) {
        return false;
    }
    const int64_t size = Tell(f);
    const int64_t tailSize = std::min<int64_t>(size, 65536 + 22);
    std::vector<uint8_t> tail(static_cast<size_t>(tailSize));
    if (tailSize < 22 || !ReadAt(f, size - tailSize, tail.data(), tail.size())) {
        return false;
    }
    int64_t end = -1;
    for (int64_t at = tailSize - 22; at >= 0; at--) {
        if (Le32(&tail[at]) == 0x06054B50) {
            end = at;
            break;
        }
    }
    if (end < 0) {
        return false;
    }
    uint64_t count = Le16(&tail[end + 10]), dirSize = Le32(&tail[end + 12]), dirAt = Le32(&tail[end + 16]);
    if (end >= 20 && Le32(&tail[end - 20]) == 0x07064B50) {
        uint8_t record[56];
        if (ReadAt(f, static_cast<int64_t>(Le64(&tail[end - 12])), record, sizeof(record)) && Le32(record) == 0x06064B50) {
            count = Le64(&record[32]);
            dirSize = Le64(&record[40]);
            dirAt = Le64(&record[48]);
        }
    }
    if (dirSize > static_cast<uint64_t>(size) || dirAt > static_cast<uint64_t>(size) - dirSize) {
        return false;
    }
    std::vector<uint8_t> dir(static_cast<size_t>(dirSize));
    if (!ReadAt(f, static_cast<int64_t>(dirAt), dir.data(), dir.size())) {
        return false;
    }
    size_t at = 0;
    for (uint64_t n = 0; n < count && at + 46 <= dir.size() && Le32(&dir[at]) == 0x02014B50; n++) {
        Archive::State::ZipEntry z;
        Archive::Entry e;
        z.flags = Le16(&dir[at + 8]);
        z.method = Le16(&dir[at + 10]);
        e.crc = Le32(&dir[at + 16]);
        e.hasCrc = true;
        z.packed = Le32(&dir[at + 20]);
        e.size = Le32(&dir[at + 24]);
        z.offset = Le32(&dir[at + 42]);
        const size_t nameLen = Le16(&dir[at + 28]), extraLen = Le16(&dir[at + 30]), commentLen = Le16(&dir[at + 32]);
        if (at + 46 + nameLen + extraLen > dir.size()) {
            break;
        }
        e.name.assign(reinterpret_cast<const char *>(&dir[at + 46]), nameLen);
        // (zip64: the sizes and offset too big for 32 bits are in an extra field, in this order)
        for (size_t x = at + 46 + nameLen; x + 4 <= at + 46 + nameLen + extraLen;) {
            const uint16_t id = Le16(&dir[x]), length = Le16(&dir[x + 2]);
            size_t v = x + 4;
            const size_t fieldEnd = std::min(x + 4 + length, at + 46 + nameLen + extraLen);
            if (id == 0x0001) {
                if (e.size == 0xFFFFFFFF && v + 8 <= fieldEnd) {
                    e.size = Le64(&dir[v]);
                    v += 8;
                }
                if (z.packed == 0xFFFFFFFF && v + 8 <= fieldEnd) {
                    z.packed = Le64(&dir[v]);
                    v += 8;
                }
                if (z.offset == 0xFFFFFFFF && v + 8 <= fieldEnd) {
                    z.offset = Le64(&dir[v]);
                }
            }
            x += 4 + length;
        }
        at += 46 + nameLen + extraLen + commentLen;
        if (!e.name.empty() && e.name.back() == '/') {
            continue; // (a folder)
        }
        e.index = zip.size();
        zip.push_back(z);
        entries.push_back(e);
    }
    return true;
}

bool ReadZip(const std::string &path, const Archive::State::ZipEntry &z, uint64_t size, std::vector<uint8_t> &data) {
    if ((z.flags & 1) || size > (uint64_t(1) << 40) || z.packed > (uint64_t(1) << 40)) {
        return false; // (encrypted)
    }
    FILE *f = OpenRead(path);
    if (!f) {
        return false;
    }
    uint8_t local[30];
    bool ok = ReadAt(f, static_cast<int64_t>(z.offset), local, sizeof(local)) && Le32(local) == 0x04034B50;
    std::vector<uint8_t> packed;
    if (ok) {
        packed.resize(static_cast<size_t>(z.packed));
        ok = ReadAt(f, static_cast<int64_t>(z.offset + 30 + Le16(&local[26]) + Le16(&local[28])), packed.data(), packed.size());
    }
    fclose(f);
    if (!ok) {
        return false;
    }
    if (z.method == 0) {
        data = std::move(packed);
        return data.size() == size;
    }
    data.resize(static_cast<size_t>(size));
    if (z.method == 8) {
        z_stream s = {};
        if (inflateInit2(&s, -MAX_WBITS) != Z_OK) {
            return false;
        }
        int result = Z_OK;
        size_t in = 0, out = 0;
        uint8_t none = 0; // (an empty file: zlib takes no null buffer)
        while (result == Z_OK) {
            const uInt inPart = static_cast<uInt>(std::min<size_t>(packed.size() - in, 1u << 30));
            const uInt outPart = static_cast<uInt>(std::min<size_t>(data.size() - out, 1u << 30));
            s.next_in = packed.empty() ? &none : packed.data() + in;
            s.avail_in = inPart;
            s.next_out = data.empty() ? &none : data.data() + out;
            s.avail_out = outPart;
            result = inflate(&s, Z_NO_FLUSH);
            in += inPart - s.avail_in;
            out += outPart - s.avail_out;
            if (result == Z_OK && inPart == s.avail_in && outPart == s.avail_out) {
                result = Z_BUF_ERROR; // (nothing moved: damaged)
            }
        }
        inflateEnd(&s);
        return result == Z_STREAM_END && out == data.size();
    }
    if (z.method == 14) {
        // (LZMA: a version, the properties' size, the properties, then the stream)
        if (packed.size() < 4 || Le16(&packed[2]) != LZMA_PROPS_SIZE || packed.size() < 4u + LZMA_PROPS_SIZE) {
            return false;
        }
        SizeT outLength = data.size(), inLength = packed.size() - 4 - LZMA_PROPS_SIZE;
        ELzmaStatus status;
        const SRes result = LzmaDecode(data.data(), &outLength, packed.data() + 4 + LZMA_PROPS_SIZE, &inLength, packed.data() + 4,
                                       LZMA_PROPS_SIZE, LZMA_FINISH_ANY, &status, &kAlloc);
        return result == SZ_OK && outLength == data.size();
    }
    return false; // (bzip2, deflate64, zstd...: not supported)
}

// The rar's signatures: RAR 1.5-4's, RAR 5's
const uint8_t kRar4[7] = {'R', 'a', 'r', '!', 0x1A, 0x07, 0x00};
const uint8_t kRar5[8] = {'R', 'a', 'r', '!', 0x1A, 0x07, 0x01, 0x00};

#ifdef RECOMP_ARCHIVE_RAR
// Whether a rar is solid, from its main header (a rar's start, `head`); true when it cannot be told (so its files are
// kept as they are passed: only memory)
bool RarSolid(const uint8_t *head, size_t got) {
    if (got >= 12 && memcmp(head, kRar4, 7) == 0) {
        // (the header's CRC16, its type, 0x73 the main header, its flags: 0x0008 solid)
        return head[9] != 0x73 || (Le16(&head[10]) & 0x0008) != 0;
    }
    if (got < 12 || memcmp(head, kRar5, 8) != 0) {
        return true;
    }
    // (the header's CRC32, then numbers of 7 bits a byte: its size, its type (1, the main header), its flags, the sizes
    // of its extra area and data when its flags say so, then the archive's flags: 0x0004 solid)
    size_t at = 12;
    auto number = [&](uint64_t &value) {
        value = 0;
        for (int shift = 0; at < got && shift < 64; shift += 7) {
            const uint8_t b = head[at++];
            value |= static_cast<uint64_t>(b & 0x7F) << shift;
            if (!(b & 0x80)) {
                return true;
            }
        }
        return false;
    };
    uint64_t size, type, flags, skip, archiveFlags;
    if (!number(size) || !number(type) || type != 1 || !number(flags)) {
        return true;
    }
    if (((flags & 1) && !number(skip)) || ((flags & 2) && !number(skip)) || !number(archiveFlags)) {
        return true;
    }
    return (archiveFlags & 0x0004) != 0;
}

struct archive *OpenRar(const std::string &path) {
    struct archive *a = archive_read_new();
    if (!a) {
        return nullptr;
    }
    archive_read_support_format_rar(a);
    archive_read_support_format_rar5(a);
#ifdef _WIN32
    const int result = archive_read_open_filename_w(a, Wide(path).c_str(), size_t(1) << 16);
#else
    const int result = archive_read_open_filename(a, path.c_str(), size_t(1) << 16);
#endif
    if (result != ARCHIVE_OK) {
        archive_read_free(a);
        return nullptr;
    }
    return a;
}

// A rar's entry that is a file with data (not a folder, a link or a hard link to another of its files)
bool RarFile(struct archive_entry *ae) {
    // (a link's target asked for in each form: one not in this system's character set is not given in its own)
    const bool hardlink = archive_entry_hardlink(ae) || archive_entry_hardlink_utf8(ae) || archive_entry_hardlink_w(ae);
    const bool symlink = archive_entry_symlink(ae) || archive_entry_symlink_utf8(ae) || archive_entry_symlink_w(ae);
    return archive_entry_filetype(ae) == AE_IFREG && !hardlink && !symlink;
}

// The file at the reader's place unpacked whole (with `data` null: its CRC32 and size worked out, nothing kept)
bool RarData(struct archive *a, std::vector<uint8_t> *data, uint32_t *crc, uint64_t *size) {
    static thread_local std::vector<uint8_t> buffer(size_t(1) << 20);
    uLong sum = crc32(0, nullptr, 0);
    uint64_t total = 0;
    if (data) {
        data->clear();
    }
    for (;;) {
        const la_ssize_t got = archive_read_data(a, buffer.data(), buffer.size());
        if (got < 0) {
            return false; // (damaged, a CRC that is not the rar's, encrypted, a method not supported)
        }
        if (got == 0) {
            break;
        }
        if (data) {
            data->insert(data->end(), buffer.begin(), buffer.begin() + got);
        } else {
            sum = crc32(sum, buffer.data(), static_cast<uInt>(got));
        }
        total += static_cast<uint64_t>(got);
        if (total > (uint64_t(1) << 40)) {
            return false;
        }
    }
    if (crc) {
        *crc = static_cast<uint32_t>(sum);
    }
    if (size) {
        *size = total;
    }
    return true;
}

// A rar's list of files, each unpacked to work out its CRC32
bool ListRar(const std::string &path, std::vector<Archive::Entry> &entries) {
    struct archive *a = OpenRar(path);
    if (!a) {
        return false;
    }
    struct archive_entry *ae = nullptr;
    size_t ordinal = 0;
    int result;
    while ((result = archive_read_next_header(a, &ae)) == ARCHIVE_OK || result == ARCHIVE_WARN) {
        const size_t at = ordinal++;
        if (!RarFile(ae)) {
            continue;
        }
        Archive::Entry e;
        const char *name = archive_entry_pathname_utf8(ae);
        if (!name) {
            name = archive_entry_pathname(ae);
        }
        e.name = name ? name : "";
        e.size = archive_entry_size_is_set(ae) && archive_entry_size(ae) > 0 ? static_cast<uint64_t>(archive_entry_size(ae)) : 0;
        e.index = at;
        uint64_t size = 0;
        e.hasCrc = RarData(a, nullptr, &e.crc, &size) && size == e.size;
        if (!e.hasCrc) {
            e.crc = 0;
        }
        entries.push_back(e);
    }
    archive_read_free(a);
    // (the end, or a damaged archive past its first files: those are listed, and the rest is the reads' to report)
    return result == ARCHIVE_EOF || !entries.empty();
}
#endif

} // namespace

void Archive::State::CloseRar() {
#ifdef RECOMP_ARCHIVE_RAR
    if (rar) {
        archive_read_free(static_cast<struct archive *>(rar));
    }
#endif
    rar = nullptr;
    rarNext = 0;
}

bool Archive::Open(const std::string &file) {
    path = file;
    entries.clear();
    kind = Kind::None;
    state = std::make_shared<State>();
    FILE *f = OpenRead(file);
    if (!f) {
        return false;
    }
    uint8_t magic[64] = {};
    const size_t got = fread(magic, 1, sizeof(magic), f);
    if ((got >= 7 && memcmp(magic, kRar4, 7) == 0) || (got >= 8 && memcmp(magic, kRar5, 8) == 0)) {
        fclose(f);
#ifdef RECOMP_ARCHIVE_RAR
        state->solid = RarSolid(magic, got);
        if (ListRar(file, entries)) {
            kind = Kind::Rar;
            return true;
        }
        entries.clear();
#endif
        return false;
    }
    static const uint8_t kSevenZip[6] = {'7', 'z', 0xBC, 0xAF, 0x27, 0x1C};
    if (got >= 6 && memcmp(magic, kSevenZip, 6) == 0) {
        static std::once_flag crcTable;
        std::call_once(crcTable, [] { CrcGenerateTable(); });
        State &s = *state;
        s.file = f;
        s.stream.file = f;
        LookToRead2_CreateVTable(&s.look, False);
        s.look.buf = static_cast<Byte *>(ISzAlloc_Alloc(&kAlloc, size_t(1) << 18));
        if (!s.look.buf) {
            return false;
        }
        s.look.bufSize = size_t(1) << 18;
        s.look.realStream = &s.stream.vt;
        LookToRead2_INIT(&s.look);
        SeekTo(f, 0);
        SzArEx_Init(&s.db);
        s.haveDb = true;
        if (SzArEx_Open(&s.db, &s.look.vt, &kAlloc, &kAlloc) != SZ_OK) {
            return false;
        }
        std::vector<UInt16> name;
        for (UInt32 i = 0; i < s.db.NumFiles; i++) {
            if (SzArEx_IsDir(&s.db, i)) {
                continue;
            }
            Entry e;
            name.assign(SzArEx_GetFileNameUtf16(&s.db, i, nullptr) + 1, 0);
            SzArEx_GetFileNameUtf16(&s.db, i, name.data());
            e.name = Utf8(name);
            e.size = SzArEx_GetFileSize(&s.db, i);
            e.hasCrc = SzBitWithVals_Check(&s.db.CRCs, i);
            e.crc = e.hasCrc ? s.db.CRCs.Vals[i] : 0;
            e.index = i;
            entries.push_back(e);
        }
        kind = Kind::SevenZip;
        return true;
    }
    const bool ok = OpenZip(f, entries, state->zip);
    fclose(f);
    if (ok) {
        kind = Kind::Zip;
    }
    return ok;
}

bool Archive::Read(const Entry &e, std::vector<uint8_t> &data) const {
    if (!state) {
        return false;
    }
    if (kind == Kind::Zip) {
        if (e.index >= state->zip.size() || !ReadZip(path, state->zip[e.index], e.size, data)) {
            return false;
        }
    } else if (kind == Kind::SevenZip) {
        State &s = *state;
        std::lock_guard<std::mutex> hold(s.lock);
        size_t offset = 0, size = 0;
        if (SzArEx_Extract(&s.db, &s.look.vt, static_cast<UInt32>(e.index), &s.block, &s.unpacked, &s.unpackedSize, &offset, &size,
                           &kAlloc, &kAlloc) != SZ_OK) {
            return false;
        }
        data.assign(s.unpacked + offset, s.unpacked + offset + size);
    } else if (kind == Kind::Rar) {
#ifdef RECOMP_ARCHIVE_RAR
        State &s = *state;
        std::lock_guard<std::mutex> hold(s.lock);
        const auto kept = s.kept.find(e.index);
        if (kept != s.kept.end()) {
            data = kept->second;
        } else {
            // (read on from where the reader is, else from the start; a solid rar's files kept on the way)
            if (!s.rar || s.rarNext > e.index) {
                s.CloseRar();
                s.rar = OpenRar(path);
                if (!s.rar) {
                    return false;
                }
            }
            struct archive *a = static_cast<struct archive *>(s.rar);
            for (;;) {
                struct archive_entry *ae = nullptr;
                const int result = archive_read_next_header(a, &ae);
                if (result != ARCHIVE_OK && result != ARCHIVE_WARN) {
                    s.CloseRar();
                    return false;
                }
                const size_t at = s.rarNext++;
                if (at == e.index) {
                    if (!RarData(a, &data, nullptr, nullptr)) {
                        s.CloseRar();
                        return false;
                    }
                    break;
                }
                if (s.solid && RarFile(ae)) {
                    std::vector<uint8_t> passed;
                    if (!RarData(a, &passed, nullptr, nullptr)) {
                        s.CloseRar();
                        return false;
                    }
                    s.kept[at] = std::move(passed);
                }
            }
        }
#else
        return false;
#endif
    } else {
        return false;
    }
    return data.size() == e.size && (!e.hasCrc || Crc(data) == e.crc);
}

namespace {

// A zip's stored or deflated file, read from the archive as asked
struct ZipFile : ArchiveFile {
    FILE *file = nullptr;
    uint64_t start = 0, packed = 0;
    bool deflated = false;
    z_stream z = {};
    bool begun = false;
    uint64_t at = 0, readPacked = 0; // (unpacked so far; read of the packed data so far)
    std::vector<uint8_t> in = std::vector<uint8_t>(1 << 16);

    ~ZipFile() override {
        if (begun) {
            inflateEnd(&z);
        }
        if (file) {
            fclose(file);
        }
    }
    bool Begin() {
        if (begun) {
            inflateEnd(&z);
        }
        z = {};
        begun = inflateInit2(&z, -MAX_WBITS) == Z_OK;
        at = readPacked = 0;
        return begun;
    }
    // Unpacks `count` bytes on into `out` (null: passed over)
    bool Unpack(uint8_t *out, uint64_t count) {
        std::vector<uint8_t> scratch;
        while (count > 0) {
            const size_t step = static_cast<size_t>(std::min<uint64_t>(count, 1 << 20));
            uint8_t *to = out;
            if (!to) {
                scratch.resize(step);
                to = scratch.data();
            }
            z.next_out = to;
            z.avail_out = static_cast<uInt>(step);
            while (z.avail_out > 0) {
                // (all the packed data read, inflate may still have more to give: a long match at the end)
                const size_t want = static_cast<size_t>(std::min<uint64_t>(in.size(), packed - readPacked));
                if (z.avail_in == 0 && want > 0) {
                    if (!ReadAt(file, static_cast<int64_t>(start + readPacked), in.data(), want)) {
                        return false;
                    }
                    readPacked += want;
                    z.next_in = in.data();
                    z.avail_in = static_cast<uInt>(want);
                }
                const uInt before = z.avail_out;
                const int result = inflate(&z, Z_NO_FLUSH);
                if (result == Z_STREAM_END ? z.avail_out != 0 : result != Z_OK || (z.avail_in == 0 && want == 0 && z.avail_out == before)) {
                    return false; // (ended early, damaged, or nothing more to give)
                }
            }
            at += step;
            count -= step;
            if (out) {
                out += step;
            }
        }
        return true;
    }
    static bool ReadAt(FILE *f, int64_t where, uint8_t *out, size_t count) {
        return recomp::ReadAt(f, where, out, count);
    }
    bool ReadAt(uint64_t where, uint8_t *out, size_t count) override {
        if (where > size || count > size - where) {
            return false;
        }
        if (!deflated) {
            return ReadAt(file, static_cast<int64_t>(start + where), out, count);
        }
        if ((!begun || where < at) && !Begin()) {
            return false;
        }
        return Unpack(nullptr, where - at) && Unpack(out, count);
    }
};

// Any other: unpacked whole at the first read (a 7z's: its block, taken from the archive rather than copied, so a
// file of a GB needs a GB, not two)
struct WholeFile : ArchiveFile {
    Archive archive;
    Archive::Entry entry;
    std::vector<uint8_t> data; // (a zip's)
    Byte *block = nullptr;     // (a 7z's: its block, the file at `offset` in it)
    size_t offset = 0;
    bool tried = false, ok = false;

    ~WholeFile() override {
        if (block) {
            ISzAlloc_Free(&kAlloc, block);
        }
    }
    bool Load() {
        if (archive.kind != Archive::Kind::SevenZip) {
            return archive.Read(entry, data) && data.size() == size;
        }
        Archive::State &s = *archive.state;
        std::lock_guard<std::mutex> hold(s.lock);
        size_t got = 0;
        if (SzArEx_Extract(&s.db, &s.look.vt, static_cast<UInt32>(entry.index), &s.block, &s.unpacked, &s.unpackedSize, &offset, &got,
                           &kAlloc, &kAlloc) != SZ_OK || got != size) {
            return false;
        }
        block = s.unpacked;
        s.unpacked = nullptr;
        s.unpackedSize = 0;
        s.block = 0xFFFFFFFF;
        return true;
    }
    bool ReadAt(uint64_t where, uint8_t *out, size_t count) override {
        if (!tried) {
            tried = true;
            ok = Load();
        }
        if (!ok || where > size || count > size - where) {
            return false;
        }
        if (count) {
            memcpy(out, block ? block + offset + where : data.data() + where, count);
        }
        return true;
    }
};

} // namespace

std::unique_ptr<ArchiveFile> Archive::OpenFile(const Entry &e) const {
    if (!state) {
        return nullptr;
    }
    if (kind == Kind::Zip) {
        if (e.index >= state->zip.size()) {
            return nullptr;
        }
        const State::ZipEntry &z = state->zip[e.index];
        if (!(z.flags & 1) && (z.method == 0 || z.method == 8)) {
            auto file = std::make_unique<ZipFile>();
            file->file = OpenRead(path);
            uint8_t local[30];
            if (!file->file || !ReadAt(file->file, static_cast<int64_t>(z.offset), local, sizeof(local)) || Le32(local) != 0x04034B50) {
                return nullptr;
            }
            file->start = z.offset + 30 + Le16(&local[26]) + Le16(&local[28]);
            file->packed = z.packed;
            file->deflated = z.method == 8;
            file->size = e.size;
            return file;
        }
    } else if (kind != Kind::SevenZip && kind != Kind::Rar) {
        return nullptr;
    }
    auto file = std::make_unique<WholeFile>();
    file->archive = *this;
    file->entry = e;
    file->size = e.size;
    return file;
}

void Archive::Forget() const {
    if (state && kind == Kind::SevenZip) {
        std::lock_guard<std::mutex> hold(state->lock);
        if (state->unpacked) {
            ISzAlloc_Free(&kAlloc, state->unpacked);
        }
        state->unpacked = nullptr;
        state->unpackedSize = 0;
        state->block = 0xFFFFFFFF;
    }
    if (state && kind == Kind::Rar) {
        // (the reader stays where it is: the next file read is most often the next one in the rar)
        std::lock_guard<std::mutex> hold(state->lock);
        state->kept.clear();
    }
}

} // namespace recomp
