#include "prx/libSceAgcDriver/Graphics/include/FileMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Execution/include/ProfileOutput.hpp"
#include "prx/libkernel/include/Api.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace AgcDriver::Graphics {

namespace {

constexpr int Attempts = 3;

struct State {
    std::mutex mutex;
    std::unordered_map<std::uint64_t, std::uint32_t> pinned;
    FileMemoryCounts counts;
    std::chrono::steady_clock::time_point reported{};
};

State& state() {
    static auto* created = new State;
    return *created;
}

std::uint64_t lastPiece(std::uint64_t base, std::uint64_t bytes) {
    return (base + bytes - 1) / FilePieceBytes;
}

bool movePiece(std::uintptr_t address, std::size_t bytes) {
    for (int attempt = 0; attempt < Attempts; ++attempt) {
        if (GuestMemory::CollectWritesUncached(address, bytes) == 0) return false;
        if (DirectMemoryMoveToFile_nid_no_patch(address, bytes)) return true;
    }
    return false;
}

}

void PinPieces(std::uint64_t base, std::uint64_t bytes) {
    if (bytes == 0) return;
    std::lock_guard lock(state().mutex);
    for (auto piece = base / FilePieceBytes; piece <= lastPiece(base, bytes); ++piece) ++state().pinned[piece];
}

void UnpinPieces(std::uint64_t base, std::uint64_t bytes) noexcept {
    if (bytes == 0) return;
    std::lock_guard lock(state().mutex);
    for (auto piece = base / FilePieceBytes; piece <= lastPiece(base, bytes); ++piece) {
        const auto found = state().pinned.find(piece);
        if (found != state().pinned.end() && --found->second == 0) state().pinned.erase(found);
    }
}

bool PiecesPinned(std::uint64_t begin, std::uint64_t end) {
    if (begin >= end) return false;
    std::lock_guard lock(state().mutex);
    for (auto piece = begin / FilePieceBytes; piece <= lastPiece(begin, end - begin); ++piece) {
        if (state().pinned.contains(piece)) return true;
    }
    return false;
}

void MoveMemoryToFile(std::uint64_t base, std::uint64_t bytes) {
    constexpr std::size_t MostPieces = 64;
    const auto start = std::chrono::steady_clock::now();
    FileMemoryCounts counts;
    std::array<std::pair<std::uintptr_t, std::size_t>, MostPieces> pieces{};
    for (std::uint64_t at = base; at < base + bytes; at += MostPieces / 2 * FilePieceBytes) {
        const auto end = std::min(base + bytes, at + MostPieces / 2 * FilePieceBytes);
        const auto count = DirectMemoryPlainPieces_nid_no_patch(static_cast<std::uintptr_t>(at), static_cast<std::uintptr_t>(end), pieces.data(), pieces.size());
        for (std::size_t index = 0; index < count; ++index) {
            const auto [address, size] = pieces[index];
            if (PiecesPinned(address, address + size)) {
                ++counts.pinnedPieces;
            } else if (movePiece(address, size)) {
                ++counts.movedPieces;
                counts.movedBytes += size;
            } else {
                ++counts.openPieces;
            }
        }
    }
    if (counts.movedPieces + counts.openPieces + counts.pinnedPieces == 0) return;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(state().mutex);
    auto& totals = state().counts;
    totals.movedBytes += counts.movedBytes;
    totals.movedPieces += counts.movedPieces;
    totals.openPieces += counts.openPieces;
    totals.pinnedPieces += counts.pinnedPieces;
    totals.milliseconds += std::chrono::duration<double, std::milli>(now - start).count();
    if (now - state().reported < std::chrono::seconds(10)) return;
    state().reported = now;
    AgcDriver::ProfilePrint_nid_no_patch("[file-memory] moved %.1f MiB of direct memory into the file in %llu pieces and %.0f ms; %llu pieces stayed because they were being written, %llu because an import held them\n", static_cast<double>(totals.movedBytes) / 1048576.0, static_cast<unsigned long long>(totals.movedPieces), totals.milliseconds, static_cast<unsigned long long>(totals.openPieces), static_cast<unsigned long long>(totals.pinnedPieces));
}

FileMemoryCounts FileMemoryTotals() {
    std::lock_guard lock(state().mutex);
    return state().counts;
}

}
