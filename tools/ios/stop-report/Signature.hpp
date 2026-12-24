#pragma once

#include <stddef.h>
#include <stdint.h>

namespace stop_report {

struct SignatureResult {
    static constexpr int MostOffsets = 8;

    const char* failure = nullptr;
    uint32_t flags = 0;
    uint32_t pageBytes = 0;
    uint64_t pages = 0;
    uint64_t covered = 0;
    uint64_t signatureOffset = 0;
    uint64_t executableBytes = 0;
    uint64_t different = 0;
    uint64_t offsets[MostOffsets] = {};
};

inline uint32_t LittleWord(const uint8_t* at) {
    return at[0] | static_cast<uint32_t>(at[1]) << 8 | static_cast<uint32_t>(at[2]) << 16 | static_cast<uint32_t>(at[3]) << 24;
}

inline uint32_t BigWord(const uint8_t* at) {
    return static_cast<uint32_t>(at[0]) << 24 | static_cast<uint32_t>(at[1]) << 16 | static_cast<uint32_t>(at[2]) << 8 | at[3];
}

inline uint64_t BigLong(const uint8_t* at) {
    return static_cast<uint64_t>(BigWord(at)) << 32 | BigWord(at + 4);
}

template <typename Read, typename Hash>
SignatureResult CheckSignature(uint8_t* buffer, size_t bufferBytes, Read&& read, Hash&& hash) {
    constexpr uint32_t Magic = 0xfeedfacf;
    constexpr uint32_t SignatureCommand = 0x1d;
    constexpr uint32_t SuperBlobMagic = 0xfade0cc0;
    constexpr uint32_t DirectoryMagic = 0xfade0c02;
    constexpr uint32_t FirstAlternate = 0x1000;
    constexpr uint32_t LastAlternate = 0x1005;
    constexpr uint32_t WithLongLimit = 0x20300;
    constexpr uint32_t WithExecutableSegment = 0x20400;
    constexpr uint8_t Sha256Kind = 2;
    constexpr size_t HeaderBytes = 32;
    constexpr size_t DirectoryBytes = 88;
    constexpr size_t HashBytes = 32;
    constexpr size_t MostBlobs = 32;
    constexpr size_t HashesAtOnce = 2048;
    SignatureResult result;
    const auto fail = [&](const char* text) {
        result.failure = text;
        return result;
    };
    const size_t dataBytes = bufferBytes - HashesAtOnce * HashBytes;
    uint8_t* const hashes = buffer + dataBytes;
    if (!read(0, buffer, HeaderBytes) || LittleWord(buffer) != Magic) return fail("not a library");
    const uint32_t commands = LittleWord(buffer + 16);
    const uint32_t commandBytes = LittleWord(buffer + 20);
    if (commandBytes > dataBytes || !read(HeaderBytes, buffer, commandBytes)) return fail("unreadable load commands");
    uint64_t start = 0;
    for (uint32_t index = 0, at = 0; index < commands && at + 16 <= commandBytes; ++index) {
        if (LittleWord(buffer + at) == SignatureCommand) start = LittleWord(buffer + at + 8);
        const uint32_t size = LittleWord(buffer + at + 4);
        if (size < 8) break;
        at += size;
    }
    if (start == 0) return fail("no signature");
    result.signatureOffset = start;
    uint8_t index[12 + MostBlobs * 8];
    if (!read(start, index, sizeof(index)) || BigWord(index) != SuperBlobMagic) return fail("unreadable signature");
    const uint32_t blobs = BigWord(index + 8);
    uint8_t directory[DirectoryBytes];
    uint64_t directoryStart = 0;
    for (uint32_t blob = 0; blob < blobs && blob < MostBlobs; ++blob) {
        const uint32_t kind = BigWord(index + 12 + blob * 8);
        if (kind != 0 && (kind < FirstAlternate || kind > LastAlternate)) continue;
        const uint64_t at = start + BigWord(index + 16 + blob * 8);
        if (!read(at, directory, sizeof(directory)) || BigWord(directory) != DirectoryMagic) return fail("unreadable page list");
        if (directory[37] != Sha256Kind || directory[36] != HashBytes) continue;
        directoryStart = at;
        break;
    }
    if (directoryStart == 0) return fail("no SHA-256 page list");
    const uint32_t version = BigWord(directory + 8);
    result.flags = BigWord(directory + 12);
    result.pages = BigWord(directory + 28);
    result.covered = BigWord(directory + 32);
    if (version >= WithLongLimit && BigLong(directory + 56) != 0) result.covered = BigLong(directory + 56);
    if (version >= WithExecutableSegment) result.executableBytes = BigLong(directory + 72);
    if (directory[39] < 12 || directory[39] > 16) return fail("unknown page size");
    result.pageBytes = uint32_t{1} << directory[39];
    const uint64_t firstHash = directoryStart + BigWord(directory + 16);
    const uint64_t pagesAtOnce = dataBytes / result.pageBytes < HashesAtOnce ? dataBytes / result.pageBytes : HashesAtOnce;
    if (pagesAtOnce == 0 || result.pages != (result.covered + result.pageBytes - 1) / result.pageBytes) return fail("page count does not match the size");
    for (uint64_t page = 0; page < result.pages; page += pagesAtOnce) {
        const uint64_t count = result.pages - page < pagesAtOnce ? result.pages - page : pagesAtOnce;
        const uint64_t from = page * result.pageBytes;
        const uint64_t bytes = result.covered - from < count * result.pageBytes ? result.covered - from : count * result.pageBytes;
        if (!read(from, buffer, bytes) || !read(firstHash + page * HashBytes, hashes, count * HashBytes)) return fail("unreadable page");
        for (uint64_t at = 0; at < count; ++at) {
            const uint64_t offset = at * result.pageBytes;
            uint8_t found[HashBytes];
            hash(buffer + offset, bytes - offset < result.pageBytes ? bytes - offset : result.pageBytes, found);
            if (__builtin_memcmp(found, hashes + at * HashBytes, HashBytes) == 0) continue;
            if (result.different < SignatureResult::MostOffsets) result.offsets[result.different] = from + offset;
            ++result.different;
        }
    }
    return result;
}

}
