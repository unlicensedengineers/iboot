#pragma once

// The ISO's compressed INITRD (tools/initrd-pack/lz4pack.c says how it is
// made): a 24-byte header, "IRDLZ4" 01 00, the unpacked size, the chunk
// size, then per chunk a u32 (its stored size; bit 31: stored as it is) and
// one LZ4 block. Freestanding: also built into the host round-trip check.

#include <stddef.h>
#include <stdint.h>

namespace iboot::lz4 {

constexpr size_t kHeaderSize = 24;

inline uint32_t read32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// Whether `data` is a packed INITRD; its unpacked size then.
inline bool isPacked(const uint8_t* data, size_t size, uint64_t* unpacked) {
    static const uint8_t kMagic[8] = { 'I', 'R', 'D', 'L', 'Z', '4', 1, 0 };
    if (size < kHeaderSize) {
        return false;
    }
    for (int i = 0; i < 8; ++i) {
        if (data[i] != kMagic[i]) {
            return false;
        }
    }
    *unpacked = (uint64_t)read32(data + 8) | (uint64_t)read32(data + 12) << 32;
    return true;
}

// One LZ4 block into exactly `outSize` bytes; false when it is malformed.
inline bool decodeBlock(const uint8_t* in, size_t inSize, uint8_t* out, size_t outSize) {
    const uint8_t* ip = in;
    const uint8_t* const iend = in + inSize;
    uint8_t* op = out;
    uint8_t* const oend = out + outSize;
    while (ip < iend) {
        const unsigned token = *ip++;
        size_t literals = token >> 4;
        if (literals == 15) {
            unsigned byte;
            do {
                if (ip >= iend) return false;
                byte = *ip++;
                literals += byte;
            } while (byte == 255);
        }
        if (literals > (size_t)(iend - ip) || literals > (size_t)(oend - op)) {
            return false;
        }
        for (size_t i = 0; i < literals; ++i) {
            op[i] = ip[i];
        }
        ip += literals;
        op += literals;
        if (ip >= iend) {
            break;   // the last sequence has no match
        }
        if (iend - ip < 2) {
            return false;
        }
        const size_t offset = (size_t)ip[0] | (size_t)ip[1] << 8;
        ip += 2;
        if (offset == 0 || offset > (size_t)(op - out)) {
            return false;
        }
        size_t length = (token & 15) + 4;
        if ((token & 15) == 15) {
            unsigned byte;
            do {
                if (ip >= iend) return false;
                byte = *ip++;
                length += byte;
            } while (byte == 255);
        }
        if (length > (size_t)(oend - op)) {
            return false;
        }
        const uint8_t* match = op - offset;
        if (offset >= 8) {
            // Non-overlapping 8-byte steps (most matches), then the tail.
            size_t i = 0;
            for (; i + 8 <= length; i += 8) {
                uint64_t word;
                __builtin_memcpy(&word, match + i, 8);
                __builtin_memcpy(op + i, &word, 8);
            }
            for (; i < length; ++i) {
                op[i] = match[i];
            }
        } else {
            for (size_t i = 0; i < length; ++i) {
                op[i] = match[i];   // overlapping: a run
            }
        }
        op += length;
    }
    return op == oend;
}

// The whole file into `out` (unpacked size bytes).
inline bool unpack(const uint8_t* data, size_t size, uint8_t* out, uint64_t unpacked) {
    const uint32_t chunk = read32(data + 16);
    if (chunk == 0) {
        return false;
    }
    size_t at = kHeaderSize;
    uint64_t done = 0;
    while (done < unpacked) {
        if (size - at < 4) {
            return false;
        }
        const uint32_t word = read32(data + at);
        at += 4;
        const bool stored = (word & 0x80000000u) != 0;
        const size_t stored_size = word & 0x7FFFFFFFu;
        const size_t raw = unpacked - done < chunk ? (size_t)(unpacked - done) : chunk;
        if (stored_size > size - at) {
            return false;
        }
        if (stored) {
            if (stored_size != raw) {
                return false;
            }
            for (size_t i = 0; i < raw; ++i) {
                out[done + i] = data[at + i];
            }
        } else if (!decodeBlock(data + at, stored_size, out + done, raw)) {
            return false;
        }
        at += stored_size;
        done += raw;
    }
    return true;
}

}  // namespace iboot::lz4
