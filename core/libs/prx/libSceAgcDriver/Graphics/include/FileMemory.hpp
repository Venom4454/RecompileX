#pragma once

#include <cstdint>

namespace AgcDriver::Graphics {

inline constexpr std::uint64_t FilePieceBytes = std::uint64_t{1} << 20u;

struct FileMemoryCounts {
    std::uint64_t movedBytes = 0;
    std::uint64_t movedPieces = 0;
    std::uint64_t openPieces = 0;
    std::uint64_t pinnedPieces = 0;
    double milliseconds = 0.0;
};

void PinPieces(std::uint64_t base, std::uint64_t bytes);
void UnpinPieces(std::uint64_t base, std::uint64_t bytes) noexcept;
bool PiecesPinned(std::uint64_t begin, std::uint64_t end);
void MoveMemoryToFile(std::uint64_t base, std::uint64_t bytes);
FileMemoryCounts FileMemoryTotals();

}
