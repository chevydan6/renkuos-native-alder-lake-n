// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Structural planning only. All addresses and table contents require independent
// snapshot, typed resource validation and relocation before any execution.
class IntelN100Gen12IndexedRun {
public:
    struct Record {
        uint64_t vs, ps;
        uint32_t vsTable, psTable, sampler;
        uint32_t vsAddressWord, psAddressWord, drawWord;
    };
    // Bound private frame storage independently of the larger raw submission
    // arena. Record capacity follows the shortest complete indexed draw.
    enum { MaxCommands = 256 * 1024 / sizeof(uint32_t), MinDrawWords = 38,
        MaxRecords = MaxCommands / MinDrawWords };

    // Four complete PIPE_CONTROLs followed by MI_BATCH_BUFFER_END.
    // The final barrier has a zero payload, so its last dword alone cannot
    // distinguish a payload word from an optional alignment MI_NOOP.
    // Callers must separately authorize the scratch destination.
    static bool TerminalStart(const uint32_t* w, size_t n, size_t& start)
    {
        start = 0;
        constexpr size_t words = 4 * 6;
        if (!w || n < words + 1 || n > MaxCommands || w[n - 1] != 0x05000000)
            return false;
        size_t at = n - 1 - words;
        if (w[at] != 0x7a000204) {
            if (!at || w[n - 2] != 0)
                return false;
            --at;
        }
        const uint32_t* p = w + at;
        if (p[0] != 0x7a000204 || p[1] != 0x107001 || p[4] != 1 || p[5])
            return false;
        const uint32_t barriers[] = {0x408, 0x100002, 0x100200};
        for (auto flags : barriers) {
            p += 6;
            if (p[0] != 0x7a000004 || p[1] != flags || p[2] || p[3] || p[4] || p[5])
                return false;
        }
        start = at;
        return true;
    }

    // Caller supplies heap workspace. On failure no entries are committed.
    static bool Parse(const uint32_t* w, size_t n, size_t begin,
        Record* records, size_t capacity, size_t& count, bool* capacityExceeded = NULL)
    {
        size_t end = begin;
        return Read(w, n, begin, records, capacity, count, capacityExceeded, end, false);
    }

    // Call only between complete packets. Linearized primary BOs can
    // contain one exact MI_NOOP to align the next packet to eight bytes.
    static size_t AlignPacket(const uint32_t* w, size_t n, size_t i)
    {
        return i + ((i & 1) && i < n && w[i] == 0);
    }

private:
    friend class IntelN100Gen12FrameHistory;

    static bool Read(const uint32_t* w, size_t n, size_t begin, Record* records,
        size_t capacity, size_t& count, bool* capacityExceeded, size_t& end, bool overlay)
    {
        count = 0;
        if (capacityExceeded)
            *capacityExceeded = false;
        if (!w || !records || n > MaxCommands || begin >= n)
            return false;
        size_t i = begin, used = 0;
        uint32_t sampler = 0, psTable = 0;
        const uint32_t rect[] = {0x79000002, 0, 0xffffffff, 0};
        const uint32_t draw[] = {0x7b000808, 0x100, 6, 0, 1, 0, 0, 0, 0, 0};
        while (i < n) {
            if (overlay && used) {
                const size_t next = AlignPacket(w, n, i);
                // The caller validates the next setup or terminal packet.
                if (next < n && (w[next] == 0x78080003 || w[next] == 0x7a000204)) {
                    count = used;
                    end = next;
                    return true;
                }
            }
            if (used >= capacity || used >= MaxRecords) {
                if (capacityExceeded)
                    *capacityExceeded = true;
                return false;
            }
            Record r = {};
            if (!Constant(w, n, i, 0x78150409, r.vs, r.vsAddressWord)
                || !Constant(w, n, i, 0x78170409, r.ps, r.psAddressWord)
                || !Pointer(w, n, i, 0x78260000, r.vsTable))
                return false;
            size_t look = i;
            if (Start(w, n, look, 1) && w[look] == 0x782f0000) {
                if (!Pointer(w, n, i, 0x782f0000, sampler)
                    || !Pointer(w, n, i, 0x782a0000, psTable))
                    return false;
            } else if (!used)
                return false;
            r.sampler = sampler;
            r.psTable = psTable;
            if (!Match(w, n, i, rect) || !Match(w, n, i, draw))
                return false;
            r.drawWord = uint32_t(i - 10);
            records[used++] = r;
        }
        if (overlay)
            return false;
        count = used;
        return true;
    }

    // Linearized ANV batches retain alignment NOOPs between complete packets.
    static bool Start(const uint32_t* w, size_t n, size_t& i, size_t length)
    {
        // Indexed records can be embedded at a different parity. Their
        // single inter-packet NOOP is independent of the outer join.
        if (i < n && w[i] == 0)
            ++i;
        return length <= n - i;
    }

    template<size_t N>
    static bool Match(const uint32_t* w, size_t n, size_t& i, const uint32_t (&p)[N])
    {
        if (!Start(w, n, i, N))
            return false;
        for (size_t j = 0; j < N; ++j)
            if (w[i++] != p[j])
                return false;
        return true;
    }

    static bool Constant(const uint32_t* w, size_t n, size_t& i, uint32_t header,
        uint64_t& address, uint32_t& location)
    {
        if (!Start(w, n, i, 11) || w[i] != header || w[i+2] != 0x10000)
            return false;
        for (size_t j = 1; j < 9; ++j)
            if (j != 2 && w[i+j])
                return false;
        location = uint32_t(i+9);
        const uint64_t raw = w[i+9] | (uint64_t(w[i+10]) << 32);
        address = raw & UINT64_C(0xffffffffffff);
        if (!address || (address & 31)
            || (raw >> 48) != ((address >> 47) ? 65535u : 0u))
            return false;
        i += 11;
        return true;
    }

    static bool Pointer(const uint32_t* w, size_t n, size_t& i, uint32_t header,
        uint32_t& offset)
    {
        const uint32_t mask = header == 0x782f0000 ? 0x1f : 0xffff001f;
        if (!Start(w, n, i, 2) || w[i] != header || (w[i+1] & mask))
            return false;
        offset = w[i+1];
        i += 2;
        return true;
    }
};
