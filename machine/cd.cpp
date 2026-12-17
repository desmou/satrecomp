// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Tommy McLeroy. Part of satrecomp: https://github.com/tmcleroy/satrecomp
// The CD drive's host interface, as far as the games still use it. Files, movie data and CD music are mostly
// read by the port itself (games/<id>/src: the game's library routines replaced); what is left are the
// commands a CD library gives when it starts: status, table of contents, set-up of the buffer's filters,
// seeks; and data sectors read into the buffer and taken through the data port, for library code that has
// not been replaced (Fighters Megamix's second program reads the disc's directory that way). The selector is
// there as the drive has it: the drive's sectors go through filters into partitions of the buffer (Deep Fear
// reads files into one partition while it streams into others), and a game can put sectors of its own into a
// partition through the data port (Virtual On keeps files it loaded in partitions of their own and reads them
// later).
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
    const uint8 disc = m_cd.disc; // (a reset leaves the disc in the drive as it is)
    m_cd = {};
    m_cd.disc = disc;
    CdResetFilters();
    m_cd.periodicDue = m_now + m_clock / 75;
}

// Every filter passes everything to the partition of its own number, and the drive's sectors go to filter 0: so a
// game that never sets the selector up has every sector in partition 0
void Machine::CdResetFilters() {
    for (uint8 i = 0; i < 24; i++) {
        m_cd.filters[i] = {};
        m_cd.filters[i].trueConnection = i;
        m_cd.filters[i].falseConnection = 0xFF;
    }
    m_cd.deviceConnection = 0;
}

void Machine::SetDiscs(std::vector<Disc> discs) {
    m_discs = std::move(discs);
    if (m_discs.empty()) {
        m_discs.emplace_back();
    }
    m_cd.disc = std::min<uint8>(m_cd.disc, static_cast<uint8>(m_discs.size() - 1));
    m_disc = m_discs[m_cd.disc];
}

void Machine::LeaveForCdPlayer() {
    VdpReset();
    m_sound->Reset();
    m_soundCpuEnabled = false;
    slaveEnabled = false;
}

void Machine::ChangeDisc(uint8 index) {
    auto &cd = m_cd;
    if (index >= m_discs.size()) {
        return;
    }
    // The tray opens: what was being read is lost, and the drive reports "open" and that the disc was changed
    cd.discNext = index;
    cd.tray = 1;
    cd.trayDue = m_now + m_clock;
    cd.status = 0x06;
    cd.reading = false;
    cd.buffered = 0;
    cd.transferSize = cd.transferOffset = cd.transferSectors = 0;
    cd.putting = false;
    if (cd.music) { // (the other disc's music is not this one's)
        music::Stop();
        cd.music = false;
    }
    cd.HIRQ |= kDCHG;
    ++g_activity;
}

uint32 Machine::CdPartitionCount(uint8 partition) const {
    return static_cast<uint32>(std::count(m_cd.bufferPartition, m_cd.bufferPartition + m_cd.buffered, partition));
}

// Sectors taken out of the buffer (indices into it, in order): the rest close up, in order
void Machine::CdRemove(const uint32 *indices, uint32 count) {
    auto &cd = m_cd;
    uint32 to = 0, next = 0;
    for (uint32 from = 0; from < cd.buffered; from++) {
        if (next < count && indices[next] == from) {
            next++;
            continue;
        }
        cd.bufferFAD[to] = cd.bufferFAD[from];
        cd.bufferPartition[to] = cd.bufferPartition[from];
        cd.bufferPool[to] = cd.bufferPool[from];
        to++;
    }
    cd.buffered = to;
}

void Machine::PutDiscIn(uint8 index) {
    if (index >= m_discs.size()) {
        return;
    }
    m_cd.disc = m_cd.discNext = index;
    m_cd.tray = 0;
    m_disc = m_discs[index];
    ++g_activity;
}

void Machine::PlaceDiscs(uint8 in, uint8 next) {
    if (in >= m_discs.size() || next >= m_discs.size()) {
        return;
    }
    m_cd.disc = in;
    m_cd.discNext = next;
    m_disc = m_discs[in];
    ++g_activity;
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
        static uint8 sectorDisc = 0;
        if (cd.transferPool[offset / cd.sectorWords] != 0xFF) { // (a sector the game put there, as long as the get length says)
            const uint8 *whole = cd.pool[cd.transferPool[offset / cd.sectorWords]];
            const uint8 *data = whole + SectorStart(cd.getLength, whole) + (offset % cd.sectorWords) * 2;
            return static_cast<uint16>((data[0] << 8) | data[1]);
        }
        const uint32 fad = cd.transferFAD[offset / 1024];
        if (fad != sectorFAD || cd.disc != sectorDisc) {
            sectorFAD = fad;
            sectorDisc = cd.disc;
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
    if (cd.status == 0x02 || cd.status == 0x06) { // (stopped, or the tray open: no position)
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
                cd.bufferPartition[cd.buffered] = cd.putPartition;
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
        if (cd.tray) { // (nothing to play while the disc is being changed)
            CdReport(cd.status);
            break;
        }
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
            const int lastTrack = (end & 0x800000) || end == 0 || end == 0xFFFFFF ? track : std::max<int>(track, end >> 8);
            music::Play(track, lastTrack, mode == 0xFF ? 0 : mode & 0x0F);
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
        const uint32 first = start != 0xFFFFFF ? start & 0x7FFFFF : cd.fad;
        const uint32 last = (end & 0x800000) ? first + (end & 0x7FFFFF) : m_disc.leadOutFAD; // (the sector after the play)
        // The play mode's top bit (0xFF: "as it was"): the pickup stays where it is when that is inside the new range,
        // so a play can be made longer without its sectors read again (Deep Fear lengthens its music's play as it
        // goes); without it, or outside the range, the play starts at its first sector
        if (!(mode & 0x80) || cd.fad < first || cd.fad > last) {
            cd.fad = first;
        }
        cd.playEnd = last;
        cd.status = 0x03;
        cd.reading = true;
        CdReport(0x04); // (it says "seeking" first)
        break;
    }
    case 0x11: { // seek: to a frame address and pause, or stop, or pause where it is
        const uint32 target = ((cd.command[0] & 0xFF) << 16) | cd.command[1];
        cd.reading = false;
        if (cd.tray) {
            CdReport(cd.status);
            break;
        }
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
        cd.deviceConnection = static_cast<uint8>(cd.command[2] >> 8);
        CdReport(cd.status);
        flags |= kESEL;
        break;
    case 0x31:
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = 0;
        cd.CR[2] = static_cast<uint16>(cd.deviceConnection << 8);
        cd.CR[3] = 0;
        break;
    case 0x40: case 0x42: case 0x44: case 0x46: { // a filter's range of frame addresses, subheader conditions, mode, outputs
        const uint8 number = static_cast<uint8>(cd.command[2] >> 8);
        if (number < 24) {
            auto &f = cd.filters[number];
            const uint8 low = static_cast<uint8>(cd.command[0]);
            if (command == 0x40) {
                f.start = (static_cast<uint32>(low) << 16) | cd.command[1];
                f.count = ((cd.command[2] & 0xFFu) << 16) | cd.command[3];
            } else if (command == 0x42) {
                f.channel = low;
                f.submodeMask = static_cast<uint8>(cd.command[1] >> 8);
                f.codingMask = static_cast<uint8>(cd.command[1]);
                f.file = static_cast<uint8>(cd.command[2]);
                f.submodeValue = static_cast<uint8>(cd.command[3] >> 8);
                f.codingValue = static_cast<uint8>(cd.command[3]);
            } else if (command == 0x44) {
                if (low & 0x80) { // (its conditions and mode cleared)
                    const uint8 t = f.trueConnection, fc = f.falseConnection;
                    f = {};
                    f.trueConnection = t;
                    f.falseConnection = fc;
                } else {
                    f.mode = low;
                }
            } else {
                if (low & 1) {
                    f.trueConnection = static_cast<uint8>(cd.command[1] >> 8);
                }
                if (low & 2) {
                    f.falseConnection = static_cast<uint8>(cd.command[1]);
                }
            }
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    }
    case 0x41: case 0x43: case 0x45: case 0x47: { // ... and as they are
        const uint8 number = static_cast<uint8>(cd.command[2] >> 8);
        auto f = cd.filters[0];
        f = {};
        if (number < 24) {
            f = cd.filters[number];
        }
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = 0;
        cd.CR[2] = static_cast<uint16>(number << 8);
        cd.CR[3] = 0;
        if (command == 0x41) {
            cd.CR[0] |= (f.start >> 16) & 0xFF;
            cd.CR[1] = static_cast<uint16>(f.start);
            cd.CR[2] |= (f.count >> 16) & 0xFF;
            cd.CR[3] = static_cast<uint16>(f.count);
        } else if (command == 0x43) {
            cd.CR[0] |= f.channel;
            cd.CR[1] = static_cast<uint16>((f.submodeMask << 8) | f.codingMask);
            cd.CR[2] |= f.file;
            cd.CR[3] = static_cast<uint16>((f.submodeValue << 8) | f.codingValue);
        } else if (command == 0x45) {
            cd.CR[0] |= f.mode;
        } else {
            cd.CR[1] = static_cast<uint16>((f.trueConnection << 8) | f.falseConnection);
        }
        break;
    }
    case 0x60: // the sector lengths, for getting sectors and for putting them (0xFF: as it was)
        if ((cd.command[0] & 0xFF) < 4) {
            cd.getLength = static_cast<uint8>(cd.command[0] & 0xFF);
        }
        if ((cd.command[1] >> 8) < 4) {
            cd.putLength = static_cast<uint8>(cd.command[1] >> 8);
        }
        CdReport(cd.status);
        flags |= kESEL;
        break;
    case 0x48: { // reset the selector: with no flags, one partition emptied; else what the flags name
        const uint8 reset = static_cast<uint8>(cd.command[0]);
        if (reset == 0) {
            const uint8 partition = static_cast<uint8>(cd.command[2] >> 8);
            uint32 indices[kBufferSectors], count = 0;
            for (uint32 i = 0; i < cd.buffered; i++) {
                if (cd.bufferPartition[i] == partition) {
                    indices[count++] = i;
                }
            }
            CdRemove(indices, count);
        } else {
            if (reset & 0x04) { // every partition emptied
                cd.buffered = 0;
            }
            for (uint8 i = 0; i < 24; i++) {
                auto &f = cd.filters[i];
                if (reset & 0x10) { // the filters' conditions
                    const uint8 t = f.trueConnection, fc = f.falseConnection;
                    f = {};
                    f.trueConnection = t;
                    f.falseConnection = fc;
                }
                if (reset & 0x40) { // their true outputs
                    f.trueConnection = i;
                }
                if (reset & 0x80) { // their false outputs
                    f.falseConnection = 0xFF;
                }
            }
        }
        if (reset == 0 || (reset & 0x04)) {
            cd.HIRQ &= ~kBFUL;
            CdResumeIfRoom();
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
    case 0x51: // sectors in a buffer partition
        cd.CR[0] = static_cast<uint16>(cd.status << 8);
        cd.CR[1] = cd.CR[2] = 0;
        cd.CR[3] = static_cast<uint16>(CdPartitionCount(static_cast<uint8>(cd.command[2] >> 8)));
        break;
    case 0x52: { // calculate the actual size of sectors: offset, partition, count
        uint32 indices[kBufferSectors];
        cd.actualSize = CdSectorRange(indices) * 1024;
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
        // (one sector of a partition, at CR2's offset, 0xFFFF the last; CR4 is not a count here: Deep Fear's file
        // library gives 0)
        const uint8 partition = static_cast<uint8>(cd.command[2] >> 8);
        const uint32 in = CdPartitionCount(partition);
        const uint32 wanted = cd.command[1] == 0xFFFF ? (in ? in - 1 : 0) : cd.command[1];
        uint32 fad = 0;
        for (uint32 i = 0, k = 0; i < cd.buffered; i++) {
            if (cd.bufferPartition[i] == partition && k++ == wanted) {
                fad = cd.bufferFAD[i];
                break;
            }
        }
        cd.CR[0] = static_cast<uint16>((cd.status << 8) | ((fad >> 16) & 0xFF));
        cd.CR[1] = static_cast<uint16>(fad);
        cd.CR[2] = cd.CR[3] = 0;
        flags |= kESEL;
        break;
    }
    case 0x61: // sectors' data to the data port
    case 0x62: // sectors deleted from the buffer
    case 0x63: { // both
        uint32 indices[kBufferSectors];
        const uint32 count = CdSectorRange(indices);
        if (command != 0x62) {
            bool put = count > 0;
            for (uint32 i = 0; i < count; i++) {
                cd.transferFAD[i] = cd.bufferFAD[indices[i]];
                cd.transferPool[i] = cd.bufferPool[indices[i]];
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
            CdRemove(indices, count);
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
    if (cd.tray && m_now >= cd.trayDue) {
        if (cd.tray == 1) { // (ChangeDisc) the other disc is in and the tray closes: the drive reads it
            cd.disc = cd.discNext;
            m_disc = m_discs[cd.disc];
            cd.status = 0x00;
            cd.tray = 2;
            cd.trayDue = m_now + m_clock / 2;
        } else { // ... and is ready, paused at its start, as after power on
            cd.status = 0x01;
            cd.fad = 150;
            cd.tray = 0;
        }
        ++g_activity;
    }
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
    // (through the selector: from the filter the drive is connected to, on through false outputs, to the partition
    // of the first filter that passes it; or nowhere, and it is left out)
    uint8 filter = cd.deviceConnection, partition = 0xFF;
    for (int hops = 0; filter < 24 && hops < 24; hops++) {
        const auto &f = cd.filters[filter];
        bool subheader = true; // (a Mode 1 sector's file, channel, submode and coding are all 0)
        if (f.mode & 0x01) subheader = subheader && f.file == 0;
        if (f.mode & 0x02) subheader = subheader && f.channel == 0;
        if (f.mode & 0x04) subheader = subheader && f.submodeValue == 0;
        if (f.mode & 0x08) subheader = subheader && f.codingValue == 0;
        if ((f.mode & 0x10) && (f.mode & 0x0F)) subheader = !subheader;
        const bool range = !(f.mode & 0x40) || (cd.fad >= f.start && cd.fad < f.start + f.count);
        if (subheader && range) {
            partition = f.trueConnection;
            break;
        }
        filter = f.falseConnection;
    }
    if (partition < 24) {
        cd.bufferPartition[cd.buffered] = partition;
        cd.bufferPool[cd.buffered] = 0xFF;
        cd.bufferFAD[cd.buffered++] = cd.fad;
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

// The sectors a command names, as indices into the buffer: of the partition in CR3's top byte, CR2 the first
// (0xFFFF: the last one), CR4 how many (0xFFFF: to the end). Returns how many.
uint32 Machine::CdSectorRange(uint32 *indices) {
    auto &cd = m_cd;
    const uint8 partition = static_cast<uint8>(cd.command[2] >> 8);
    const uint32 in = CdPartitionCount(partition), offset = cd.command[1], wanted = cd.command[3];
    const uint32 first = offset == 0xFFFF ? (in ? in - 1 : 0) : std::min<uint32>(offset, in);
    const uint32 count = wanted == 0xFFFF ? in - first : std::min<uint32>(wanted, in - first);
    uint32 n = 0;
    for (uint32 i = 0, k = 0; i < cd.buffered && n < count; i++) {
        if (cd.bufferPartition[i] == partition) {
            if (k >= first) {
                indices[n++] = i;
            }
            k++;
        }
    }
    return n;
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
