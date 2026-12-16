// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// The CD drive's host interface, as far as the games still use it. Files, movie data and CD music are mostly
// read by the port itself (games/<id>/src: the game's library routines replaced); what is left are the
// commands a CD library gives when it starts: status, table of contents, set-up of the buffer's filters,
// seeks; and data sectors read into the buffer and taken through the data port, for library code that has
// not been replaced (Fighters Megamix's second program reads the disc's directory that way). The buffer has
// its partitions, and the selector's filters send each sector to one by their frame address ranges (Virtual On
// keeps files it loaded in partitions of their own and reads them later); a mode 2 sector's subheader conditions
// are not looked at. As the drive starts, every sector goes to partition 0.
//
// CD music. A play from the start of an audio track (by its track and index, as Virtual On's CD library asks for
// it) is the music player's (runtime/music.h, which a game's lifted CD routines use too): it plays the tracks
// into the sound chip's CD audio input, as many times as the play's mode says (15: until stopped), and the drive
// reads no sectors for them. The status reports where the music is; a seek pauses it ("no change") or stops it;
// a play with "no change" as its start goes on from the pause.
#include "machine.h"
#include "lift.h"
#include "music.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <iterator>

namespace satrecomp::machine {

namespace {
    // Interrupt request bits (HIRQ)
    enum : uint16 {
        kCMOK = 0x0001, // command accepted, response ready
        kDRDY = 0x0002, // data ready at the data port
        kCSCT = 0x0004, // a sector was read
        kBFUL = 0x0008, // the buffer is full
        kPEND = 0x0010, // the end of what was to be played
        kDCHG = 0x0020, // the disc was changed
        kESEL = 0x0040, // selector set-up done
        kEHST = 0x0080, // data transfer ended
        kEFLS = 0x0200, // file system command done
        kSCDQ = 0x0400, // subcode read
    };
    constexpr uint32 kBufferSectors = 200;
    // A sector length's bytes (command 60), and where they start in the whole sector (2352 bytes: sync, header,
    // a mode 2 sector's subheader, its data): 2048 is the data alone, after the header (mode 1) or the subheader
    // (mode 2: the header's last byte says which)
    constexpr uint32 kSectorBytes[4] = {2048, 2336, 2340, 2352};
    uint32 SectorStart(uint8 length, const uint8 *whole) {
        static constexpr uint32 kStart[4] = {0, 16, 12, 0};
        return length == 0 ? (whole[15] == 1 ? 16u : 24u) : kStart[length];
    }
} // namespace

void Machine::CdReset() {
    m_cd = {};
    for (uint8 i = 0; i < 24; i++) {
        m_cd.filters[i].toTrue = i;
    }
    m_cd.periodicDue = m_now + m_clock / 75;
}

uint16 Machine::CdRead(uint32 address) {
    auto &cd = m_cd;
    if (address < 0x90000 || address >= 0x98000 || (address & 0xFFFF) < 0x08) { // the data port (0x25818000, 0x25898000)
        if (cd.transferOffset >= cd.transferSize) {
            return 0xFFFF;
        }
        const uint32 offset = cd.transferOffset++;
        if (cd.transferSectors == 0) {
            return cd.transfer[offset];
        }
        // (a sector's data, read from the disc when the transfer comes to it)
        static uint8 sector[2048];
        static uint32 sectorFAD = 0xFFFFFFFF;
        if (cd.transferPool[offset / cd.sectorWords] != 0xFF) { // (a sector the game put there, as long as the get length says)
            const uint8 *whole = cd.pool[cd.transferPool[offset / cd.sectorWords]];
            const uint8 *data = whole + SectorStart(cd.getLength, whole) + (offset % cd.sectorWords) * 2;
            return static_cast<uint16>((data[0] << 8) | data[1]);
        }
        const uint32 fad = cd.transferFAD[offset / 1024];
        if (fad != sectorFAD) {
            sectorFAD = fad;
            if (!satrecomp::ReadDiscSector(fad, sector)) {
                std::fill(std::begin(sector), std::end(sector), 0);
            }
        }
        const uint32 at = (offset % 1024) * 2;
        return static_cast<uint16>((sector[at] << 8) | sector[at + 1]);
    }
    switch (address & 0x3C) {
    case 0x08: return cd.HIRQ;
    case 0x0C: return cd.HIRQMask;
    case 0x18: return cd.CR[0];
    case 0x1C: return cd.CR[1];
    case 0x20: return cd.CR[2];
    case 0x24:
        cd.responseTaken = true; // (from now on the drive reports its status by itself again)
        return cd.CR[3];
    default: return 0;
    }
}

void Machine::CdWrite(uint32 address, uint16 value) {
    auto &cd = m_cd;
    if (address < 0x90000 || address >= 0x98000 || (address & 0xFFFF) < 0x08) { // the data port: a sector being put
        if (cd.putting && cd.transferOffset < cd.transferSize) {
            const uint32 offset = cd.transferOffset++;
            uint8 *whole = cd.pool[cd.putPool[offset / cd.sectorWords]];
            uint8 *data = whole + SectorStart(cd.putLength, whole) + (offset % cd.sectorWords) * 2;
            data[0] = static_cast<uint8>(value >> 8);
            data[1] = static_cast<uint8>(value);
        }
        return;
    }
    switch (address & 0x3C) {
    case 0x08: cd.HIRQ &= value; break; // (writing 0 to a bit clears it)
    case 0x0C: cd.HIRQMask = value; break;
    case 0x18: cd.command[0] = value; break;
    case 0x1C: cd.command[1] = value; break;
    case 0x20: cd.command[2] = value; break;
    case 0x24:
        cd.command[3] = value;
        CdCommand();
        break;
    default: break;
    }
}

// The usual response: status, what is under the pickup (track 1's control bits, track and index), where
void Machine::CdReport(uint8 status) {
    auto &cd = m_cd;
    if (cd.music) { // (where the music is)
        for (const Disc::Track &t : m_disc.tracks) {
            if (t.number == music::CurrentTrack()) {
                cd.fad = t.startFAD + music::CurrentSector();
            }
        }
    }
    if (cd.status == 0x02) { // (stopped: no position)
        cd.CR[0] = static_cast<uint16>((status << 8) | 0xFF);
        cd.CR[1] = cd.CR[2] = cd.CR[3] = 0xFFFF;
        return;
    }
    uint8 track = 1, control = 0x41;
    for (const Disc::Track &t : m_disc.tracks) {
        if (cd.fad >= t.startFAD) {
            track = t.number;
            control = static_cast<uint8>((t.control << 4) | 1);
        }
    }
    cd.CR[0] = static_cast<uint16>((status << 8) | 0x80);
    cd.CR[1] = static_cast<uint16>((control << 8) | track);
    cd.CR[2] = static_cast<uint16>(0x0100 | ((cd.fad >> 16) & 0xFF));
    cd.CR[3] = static_cast<uint16>(cd.fad);
}

void Machine::CdCommand() {
    auto &cd = m_cd;
    const uint8 command = cd.command[0] >> 8;
    cdCommands[command]++;
    ++g_activity;
    uint16 flags = kCMOK;
    switch (command) {
    case 0x00: CdReport(cd.status); break; // status
    case 0x02: { // table of contents: 102 long words at the data port
        std::fill(std::begin(cd.transfer), std::end(cd.transfer), 0xFFFF);
        cd.transferSize = 204;
        cd.transferSectors = 0;
        auto entry = [&](size_t index, uint32 value) {
            cd.transfer[index * 2] = static_cast<uint16>(value >> 16);
            cd.transfer[index * 2 + 1] = static_cast<uint16>(value);
        };
        uint8 first = 1, last = 1, firstControl = 0x41, lastControl = 0x41;
        for (size_t i = 0; i < m_disc.tracks.size(); i++) {
            const Disc::Track &t = m_disc.tracks[i];
            const uint8 control = static_cast<uint8>((t.control << 4) | 1);
            if (t.number >= 1 && t.number <= 99) {
                entry(t.number - 1u, (static_cast<uint32>(control) << 24) | t.startFAD);
            }
            if (i == 0) {
                first = t.number;
                firstControl = control;
            }
            last = t.number;
            lastControl = control;
        }
        entry(99, (static_cast<uint32>(firstControl) << 24) | (static_cast<uint32>(first) << 16));
        entry(100, (static_cast<uint32>(lastControl) << 24) | (static_cast<uint32>(last) << 16));
        entry(101, (static_cast<uint32>(lastControl) << 24) | m_disc.leadOutFAD);
        cd.transferOffset = 0;
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = 204;
        cd.CR[2] = cd.CR[3] = 0;
        flags |= kDRDY;
        break;
    }
    case 0x03: // session information
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = 0;
        cd.CR[2] = 0x0100;
        cd.CR[3] = 0;
        break;
    case 0x04: // initialise
        CdReport(cd.status);
        flags |= kESEL;
        break;
    case 0x06: // end of a data transfer: how much was taken (or put: the sectors put go into their partition now)
        if (cd.putting) {
            cd.putting = false;
            for (uint32 i = 0; i < cd.transferSize / cd.sectorWords && cd.buffered < kBufferSectors; i++) {
                cd.bufferFAD[cd.buffered] = 0;
                cd.bufferPart[cd.buffered] = cd.putPartition;
                cd.bufferPool[cd.buffered++] = cd.putPool[i];
            }
            if (cd.buffered >= kBufferSectors) {
                cd.HIRQ |= kBFUL;
            }
        }
        if (cd.transferSize == 0) {
            cd.CR[0] = static_cast<uint16>((cd.status << 8) | 0xFF);
            cd.CR[1] = 0xFFFF;
        } else {
            cd.CR[0] = static_cast<uint16>((cd.status << 8) | ((cd.transferOffset >> 16) & 0xFF));
            cd.CR[1] = static_cast<uint16>(cd.transferOffset);
        }
        cd.CR[2] = cd.CR[3] = 0;
        cd.transferSize = 0;
        cd.transferOffset = 0;
        cd.transferSectors = 0;
        flags |= kEHST;
        break;
    case 0x10: { // play from a frame address, for a number of sectors (or audio tracks: CD music, above)
        const uint32 start = ((cd.command[0] & 0xFF) << 16) | cd.command[1];
        const uint32 end = ((cd.command[2] & 0xFF) << 16) | cd.command[3];
        const uint8 mode = static_cast<uint8>(cd.command[2] >> 8);
        // (a track and index: the start of an audio track; or the start of one by its frame address)
        int track = 0;
        for (const Disc::Track &t : m_disc.tracks) {
            const bool byTrack = start != 0 && !(start & 0x800000) && (start >> 8) == t.number;
            const bool byAddress = start != 0xFFFFFF && (start & 0x800000) && (start & 0x7FFFFF) == t.startFAD;
            if ((byTrack || byAddress) && t.control == 0 && music::IsAudioTrack(t.number)) {
                track = t.number;
                cd.fad = t.startFAD;
            }
        }
        if (track) {
            // (to the end of the track the end position names, or of the first one)
            const int last = (end & 0x800000) || end == 0 || end == 0xFFFFFF ? track : std::max<int>(track, end >> 8);
            music::Play(track, last, mode == 0xFF ? 0 : mode & 0x0F);
            cd.music = true;
            cd.reading = false;
            cd.status = 0x03;
            CdReport(0x04);
            break;
        }
        if (start == 0xFFFFFF && cd.music && music::GetState() == music::State::Paused) {
            music::Resume();
            cd.status = 0x03;
            CdReport(cd.status);
            break;
        }
        if (cd.music) {
            music::Stop();
            cd.music = false;
        }
        if (start != 0xFFFFFF) {
            cd.fad = start & 0x7FFFFF;
        }
        cd.playEnd = (end & 0x800000) ? cd.fad + (end & 0x7FFFFF) : m_disc.leadOutFAD;
        cd.status = 0x03;
        cd.reading = true;
        CdReport(0x04); // (it says "seeking" first)
        break;
    }
    case 0x11: { // seek: to a frame address and pause, or stop, or pause where it is
        const uint32 target = ((cd.command[0] & 0xFF) << 16) | cd.command[1];
        cd.reading = false;
        if (cd.music) {
            if (target == 0xFFFFFF) {
                music::Pause(); // (a play from "no change" goes on)
                cd.status = 0x01;
                CdReport(cd.status);
                break;
            }
            music::Stop();
            cd.music = false;
        }
        if (target == 0xFFFFFF) {
            cd.status = 0x01;
        } else if (target & 0x800000) {
            cd.fad = target & 0x7FFFFF;
            cd.status = 0x01;
        } else if (target == 0) {
            cd.status = 0x02;
        } else {
            cd.status = 0x01;
        }
        CdReport(cd.status);
        break;
    }
    case 0x30: // which filter the drive's sectors go to
        cd.deviceFilter = static_cast<uint8>(cd.command[2] >> 8);
        CdReport(cd.status);
        flags |= kESEL;
        break;
    case 0x40: { // a filter's range of frame addresses (Shining the Holy Ark's movie player sets one)
        const uint8 filter = static_cast<uint8>(cd.command[2] >> 8);
        if (filter < 24) {
            cd.filters[filter].start = (static_cast<uint32>(cd.command[0] & 0xFF) << 16) | cd.command[1];
            cd.filters[filter].range = (static_cast<uint32>(cd.command[2] & 0xFF) << 16) | cd.command[3];
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    }
    case 0x44: { // a filter's mode (bit 7: its conditions cleared)
        const uint8 filter = static_cast<uint8>(cd.command[2] >> 8);
        if (filter < 24) {
            const uint8 mode = static_cast<uint8>(cd.command[0] & 0xFF);
            if (mode & 0x80) {
                cd.filters[filter].start = cd.filters[filter].range = 0;
                cd.filters[filter].mode = 0;
            } else {
                cd.filters[filter].mode = mode;
            }
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    }
    case 0x46: { // a filter's outputs: the partition for a sector that meets it (bit 0), the next filter for one that doesn't (bit 1)
        const uint8 filter = static_cast<uint8>(cd.command[2] >> 8);
        if (filter < 24) {
            if (cd.command[0] & 0x01) {
                cd.filters[filter].toTrue = static_cast<uint8>(cd.command[1] >> 8);
            }
            if (cd.command[0] & 0x02) {
                cd.filters[filter].toFalse = static_cast<uint8>(cd.command[1]);
            }
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    }
    case 0x42: // a filter's subheader conditions (only a mode 2 sector has a subheader)
    case 0x60: // the sector lengths, for getting sectors and for putting them (0xFF: as it was)
        if (command == 0x60 && (cd.command[0] & 0xFF) < 4) {
            cd.getLength = static_cast<uint8>(cd.command[0] & 0xFF);
        }
        if (command == 0x60 && (cd.command[1] >> 8) < 4) {
            cd.putLength = static_cast<uint8>(cd.command[1] >> 8);
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    case 0x48: { // reset the selector: with no flags one partition emptied; else what the flags name
        const uint8 what = static_cast<uint8>(cd.command[0] & 0xFF);
        if (what == 0 || (what & 0x04)) {
            const uint8 partition = static_cast<uint8>(cd.command[2] >> 8);
            uint32 kept = 0;
            for (uint32 i = 0; i < cd.buffered; i++) {
                if (what == 0 && cd.bufferPart[i] != partition) {
                    cd.bufferFAD[kept] = cd.bufferFAD[i];
                    cd.bufferPool[kept] = cd.bufferPool[i];
                    cd.bufferPart[kept++] = cd.bufferPart[i];
                }
            }
            cd.buffered = kept;
            cd.HIRQ &= ~kBFUL;
            CdResumeIfRoom();
        }
        for (uint8 i = 0; i < 24; i++) {
            if (what & 0x80) {
                cd.filters[i].toFalse = 0xFF;
            }
            if (what & 0x40) {
                cd.filters[i].toTrue = i;
            }
            if (what & 0x10) {
                cd.filters[i].start = cd.filters[i].range = 0;
                cd.filters[i].mode = 0;
            }
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    }
    case 0x50: // buffer size: free sectors, filters, sectors in all
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = static_cast<uint16>(kBufferSectors - cd.buffered);
        cd.CR[2] = 0x1800;
        cd.CR[3] = kBufferSectors;
        break;
    case 0x51: { // sectors in a buffer partition
        const uint8 partition = static_cast<uint8>(cd.command[2] >> 8);
        uint32 count = 0;
        for (uint32 i = 0; i < cd.buffered; i++) {
            count += cd.bufferPart[i] == partition;
        }
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = cd.CR[2] = 0;
        cd.CR[3] = static_cast<uint16>(count);
        break;
    }
    case 0x52: { // calculate the actual size of sectors: offset, partition, count
        uint32 positions[kBufferSectors];
        cd.actualSize = CdSectorRange(positions) * 1024;
        CdReport(cd.status);
        flags |= kESEL;
        break;
    }
    case 0x53: // the actual size (words)
        cd.CR[0] = static_cast<uint16>((cd.status << 8) | ((cd.actualSize >> 16) & 0xFF));
        cd.CR[1] = static_cast<uint16>(cd.actualSize);
        cd.CR[2] = cd.CR[3] = 0;
        break;
    case 0x54: { // a sector's information: its frame address, file and channel, submode and coding
        uint32 positions[kBufferSectors];
        const uint32 fad = CdSectorRange(positions) ? cd.bufferFAD[positions[0]] : 0;
        cd.CR[0] = static_cast<uint16>((cd.status << 8) | ((fad >> 16) & 0xFF));
        cd.CR[1] = static_cast<uint16>(fad);
        cd.CR[2] = cd.CR[3] = 0;
        flags |= kESEL;
        break;
    }
    case 0x61: // sectors' data to the data port
    case 0x62: // sectors deleted from the buffer
    case 0x63: { // both
        uint32 positions[kBufferSectors];
        const uint32 count = CdSectorRange(positions);
        if (command != 0x62) {
            bool put = count > 0;
            for (uint32 i = 0; i < count; i++) {
                cd.transferFAD[i] = cd.bufferFAD[positions[i]];
                cd.transferPool[i] = cd.bufferPool[positions[i]];
                put = put && cd.transferPool[i] != 0xFF;
            }
            // (the disc's sectors are their 2048 bytes of data whatever the get length: only those the game put
            // come as long as it says)
            cd.sectorWords = static_cast<uint16>(put ? kSectorBytes[cd.getLength] / 2 : 1024);
            cd.transferSectors = count;
            cd.transferSize = count * cd.sectorWords;
            cd.transferOffset = 0;
            flags |= kDRDY;
        }
        if (command != 0x61) {
            CdTakeOut(positions, count);
            cd.HIRQ &= ~kBFUL;
            CdResumeIfRoom();
            if (command == 0x62) {
                flags |= kEHST;
            }
        }
        CdReport(cd.status);
        break;
    }
    case 0x64: { // put sector data: the game's own sectors, through the data port, into a partition
        const uint32 wanted = std::min<uint32>(cd.command[3], kBufferSectors - cd.buffered);
        cd.putting = true;
        cd.putPartition = static_cast<uint8>(cd.command[2] >> 8);
        cd.transferSectors = 0;
        cd.transferSize = cd.transferOffset = 0;
        cd.sectorWords = static_cast<uint16>(kSectorBytes[cd.putLength] / 2);
        for (uint32 i = 0; i < wanted; i++) {
            const uint8 place = CdFreePool();
            if (place == 0xFF) {
                break;
            }
            cd.putPool[i] = place;
            std::fill(std::begin(cd.pool[place]), std::end(cd.pool[place]), 0);
            cd.pool[place][15] = 2; // (a sector of data alone: mode 2, as a put of 2048 bytes has no header)
            cd.transferSize += cd.sectorWords; // (so that the next CdFreePool sees this place taken)
        }
        CdReport(cd.status);
        flags |= kDRDY;
        break;
    }
    case 0x75: // abort file
        CdReport(cd.status);
        flags |= kEFLS;
        break;
    case 0xE0: // authenticate the disc
        cd.CR[0] = static_cast<uint16>((cd.status << 8) | 0xFF);
        cd.CR[1] = cd.CR[2] = cd.CR[3] = 0xFFFF;
        flags |= kEFLS;
        break;
    default: {
        static bool reported[256];
        if (!reported[command]) {
            reported[command] = true;
            fprintf(stderr, "CD drive: command %02X is not one this machine knows (%04X %04X %04X %04X)\n", command, cd.command[0],
                    cd.command[1], cd.command[2], cd.command[3]);
        }
        CdReport(cd.status);
        break;
    }
    }
    cd.HIRQ |= flags;
    cd.responseTaken = false;
    // Debugging aid (SATRECOMP_CD_TRACE=1): every command and the response
    static const bool trace = getenv("SATRECOMP_CD_TRACE") != nullptr;
    if (trace) {
        fprintf(stderr, "cd cmd %04X %04X %04X %04X -> %04X %04X %04X %04X (HIRQ %04X)\n", cd.command[0], cd.command[1], cd.command[2],
                cd.command[3], cd.CR[0], cd.CR[1], cd.CR[2], cd.CR[3], cd.HIRQ);
    }
}

// 150 times a second while the drive reads (data is read at double speed): a sector goes into the buffer,
// until that is full or the end of what was asked for is reached
void Machine::CdPeriodic() {
    auto &cd = m_cd;
    cd.periodicDue += m_clock / 150;
    cd.HIRQ |= kSCDQ; // (with every periodic report, the drive stopped too: Fighters Megamix's file library waits for it)
    if (cd.music && music::GetState() == music::State::Stopped) {
        cd.music = false; // (the music played to its end: the drive pauses there)
        cd.status = 0x01;
        cd.HIRQ |= kPEND;
    }
    if (cd.responseTaken) {
        CdReport(cd.status | 0x20); // the periodic report (marked as one)
    }
    if (!cd.reading) {
        return;
    }
    if (cd.fad >= cd.playEnd) {
        cd.reading = false;
        cd.status = 0x01;
        cd.HIRQ |= kPEND;
        ++g_activity;
        return;
    }
    // (through the selector's filters to a partition; a sector no filter takes is dropped)
    uint8 filter = cd.deviceFilter;
    for (int hops = 0; filter < 24 && hops < 24; hops++) {
        const auto &f = cd.filters[filter];
        if (!(f.mode & 0x40) || (cd.fad >= f.start && cd.fad - f.start < f.range)) {
            if (f.toTrue < 24) {
                cd.bufferPart[cd.buffered] = f.toTrue;
                cd.bufferPool[cd.buffered] = 0xFF;
                cd.bufferFAD[cd.buffered++] = cd.fad;
            }
            break;
        }
        filter = f.toFalse;
    }
    cd.fad++;
    cd.HIRQ |= kCSCT;
    if (cd.fad >= cd.playEnd) {
        // (the last sector asked for: the drive pauses there at once, as Ymir's does; Fighters Megamix's movie
        // player looks at the status straight after taking that sector)
        cd.reading = false;
        cd.status = 0x01;
        cd.HIRQ |= kPEND;
    } else if (cd.buffered >= kBufferSectors) {
        cd.reading = false; // (it waits there, still "playing", until the buffer is emptied)
        cd.HIRQ |= kBFUL;
    }
    ++g_activity;
}

// The sectors a command names: CR2 the first (0xFFFF: the last one), CR3's high byte the partition, CR4 how many
// (0xFFFF: to the end), as positions in the buffer, oldest first; returns how many
uint32 Machine::CdSectorRange(uint32 *positions) {
    auto &cd = m_cd;
    const uint32 offset = cd.command[1], wanted = cd.command[3];
    const uint8 partition = static_cast<uint8>(cd.command[2] >> 8);
    uint32 inPartition = 0;
    for (uint32 i = 0; i < cd.buffered; i++) {
        if (cd.bufferPart[i] == partition) {
            positions[inPartition++] = i;
        }
    }
    const uint32 first = offset == 0xFFFF ? (inPartition ? inPartition - 1 : 0) : std::min<uint32>(offset, inPartition);
    const uint32 count = wanted == 0xFFFF ? inPartition - first : std::min<uint32>(wanted, inPartition - first);
    std::copy(positions + first, positions + first + count, positions);
    return count;
}

// Those sectors taken out of the buffer, the others kept in their order
void Machine::CdTakeOut(const uint32 *positions, uint32 count) {
    auto &cd = m_cd;
    uint32 kept = 0, next = 0;
    for (uint32 i = 0; i < cd.buffered; i++) {
        if (next < count && positions[next] == i) {
            next++;
            continue;
        }
        cd.bufferFAD[kept] = cd.bufferFAD[i];
        cd.bufferPool[kept] = cd.bufferPool[i];
        cd.bufferPart[kept++] = cd.bufferPart[i];
    }
    cd.buffered = kept;
}

uint8 Machine::CdFreePool() const {
    const auto &cd = m_cd;
    bool used[kBufferSectors] = {};
    for (uint32 i = 0; i < cd.buffered; i++) {
        if (cd.bufferPool[i] != 0xFF) {
            used[cd.bufferPool[i]] = true;
        }
    }
    for (uint32 i = 0; i < cd.transferSectors; i++) {
        if (cd.transferPool[i] != 0xFF) {
            used[cd.transferPool[i]] = true;
        }
    }
    if (cd.putting) {
        for (uint32 i = 0; i < cd.transferSize / cd.sectorWords; i++) {
            used[cd.putPool[i]] = true;
        }
    }
    for (uint8 i = 0; i < kBufferSectors; i++) {
        if (!used[i]) {
            return i;
        }
    }
    return 0xFF;
}

// A play that stopped with the buffer full (still "playing") goes on when sectors are taken out of it, as the
// drive does: Fighters Megamix's movie player reads ahead until the buffer is full, then takes sectors as it
// shows the movie
void Machine::CdResumeIfRoom() {
    auto &cd = m_cd;
    if (cd.status == 0x03 && !cd.reading && cd.fad < cd.playEnd && cd.buffered < kBufferSectors) {
        cd.reading = true;
    }
}

} // namespace satrecomp::machine
