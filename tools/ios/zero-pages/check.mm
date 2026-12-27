#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace {

constexpr std::size_t Bytes = std::size_t{64} << 20u;
constexpr std::size_t Quarter = Bytes / 4;

double megabytes(std::uint64_t bytes) {
    return static_cast<double>(bytes) / 1048576.0;
}

double footprint() {
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count);
    return megabytes(info.phys_footprint);
}

mach_port_t memoryEntry(std::size_t bytes) {
    memory_object_size_t size = bytes;
    mach_port_t entry = MACH_PORT_NULL;
    const auto result = mach_make_memory_entry_64(mach_task_self(), &size, 0, MAP_MEM_NAMED_CREATE | VM_PROT_ALL, &entry, MACH_PORT_NULL);
    if (result != KERN_SUCCESS) std::printf("  memory entry failed: %s\n", mach_error_string(result));
    return entry;
}

bool mapEntry(mach_port_t entry, std::uint8_t* at, std::size_t bytes, int protection) {
    auto target = reinterpret_cast<mach_vm_address_t>(at);
    return mach_vm_map(mach_task_self(), &target, bytes, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, entry, 0, FALSE, protection, VM_PROT_ALL, VM_INHERIT_SHARE) == KERN_SUCCESS;
}

bool holds(const std::uint8_t* memory, std::size_t begin, std::size_t end, std::uint8_t value) {
    return std::all_of(memory + begin, memory + end, [value](std::uint8_t byte) { return byte == value; });
}

bool fillOnGpu(id<MTLDevice> device, std::uint8_t* memory, std::size_t begin, std::uint8_t value) {
    id<MTLBuffer> buffer = [device newBufferWithBytesNoCopy:memory length:Bytes options:MTLResourceStorageModeShared deallocator:nil];
    if (buffer == nil) return false;
    id<MTLCommandBuffer> commands = [[device newCommandQueue] commandBuffer];
    id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
    [encoder fillBuffer:buffer range:NSMakeRange(begin, Quarter) value:value];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    std::printf("  with a Metal buffer over it   %7.1f MB\n", footprint());
    return commands.status == MTLCommandBufferStatusCompleted;
}

void checkPieces(id<MTLDevice> device) {
    @autoreleasepool {
        constexpr std::size_t Piece = std::size_t{1} << 20u;
        constexpr std::size_t Pieces = Bytes / Piece;
        std::printf("5. pieces of 1 MB, renewed one by one\n");
        auto* memory = static_cast<std::uint8_t*>(mmap(nullptr, Bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        std::vector<mach_port_t> entries;
        for (std::size_t piece = 0; piece < Pieces; ++piece) {
            entries.push_back(memoryEntry(Piece));
            if (!mapEntry(entries.back(), memory + piece * Piece, Piece, PROT_READ | PROT_WRITE)) {
                std::printf("  mapping failed\n");
                return;
            }
        }
        std::memset(memory, 0, Bytes);
        id<MTLBuffer> imported = [device newBufferWithBytesNoCopy:memory length:Quarter options:MTLResourceStorageModeShared deallocator:nil];
        const auto filled = footprint();
        mprotect(memory + Quarter, Bytes - Quarter, PROT_READ);
        const auto start = std::chrono::steady_clock::now();
        bool renewed = imported != nil;
        for (std::size_t piece = Pieces / 4; piece < Pieces; ++piece) {
            const auto fresh = memoryEntry(Piece);
            renewed = renewed && mapEntry(fresh, memory + piece * Piece, Piece, PROT_READ);
            mach_port_deallocate(mach_task_self(), entries[piece]);
            entries[piece] = fresh;
        }
        const auto microseconds = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
        const auto released = footprint();
        std::printf("  %.1f us a piece\n  zeroed / released             %7.1f / %.1f MB\n", microseconds / static_cast<double>(Pieces - Pieces / 4), filled, released);
        mprotect(memory + Quarter, Bytes - Quarter, PROT_READ | PROT_WRITE);
        std::memset(memory + 2 * Quarter, 0x5a, Quarter);
        const bool gpu = fillOnGpu(device, memory, Quarter, 0x33);
        const bool kept = holds(memory, 0, Quarter, 0) && holds(memory, Quarter, 2 * Quarter, 0x33) && holds(memory, 2 * Quarter, 3 * Quarter, 0x5a) && holds(memory, 3 * Quarter, Bytes, 0);
        std::printf("  GPU ran over all pieces: %s, contents right: %s\n  PIECES WORK: %s\n", gpu ? "yes" : "NO", kept ? "yes" : "NO", renewed && gpu && kept && filled - released > megabytes(Bytes) / 2 ? "YES" : "no");
        munmap(memory, Bytes);
        for (const auto entry : entries) mach_port_deallocate(mach_task_self(), entry);
    }
}

int temporaryFile() {
    const std::string path = std::string(NSTemporaryDirectory().UTF8String) + "recompilex-memory-check";
    const int file = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (file >= 0) unlink(path.c_str());
    return file;
}

double milliseconds(const std::function<void()>& work) {
    const auto start = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void checkFile(id<MTLDevice> device) {
    @autoreleasepool {
        constexpr std::size_t Piece = std::size_t{1} << 20u;
        std::printf("6. memory backed by a file, every fourth piece without one\n");
        const int file = temporaryFile();
        if (file < 0 || ftruncate(file, static_cast<off_t>(Bytes)) != 0) {
            std::printf("  the file failed: %s\n", std::strerror(errno));
            return;
        }
        auto* plain = static_cast<std::uint8_t*>(mmap(nullptr, Bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        const auto plainTime = milliseconds([&] { std::memset(plain, 1, Bytes); });
        munmap(plain, Bytes);
        auto* memory = static_cast<std::uint8_t*>(mmap(nullptr, Bytes, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        std::vector<mach_port_t> entries;
        bool mapped = true;
        for (std::size_t piece = 0; piece < Bytes / Piece; ++piece) {
            auto* at = memory + piece * Piece;
            if (piece % 4 == 3) {
                entries.push_back(memoryEntry(Piece));
                mapped = mapped && mapEntry(entries.back(), at, Piece, PROT_READ | PROT_WRITE);
            } else {
                mapped = mapped && mmap(at, Piece, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, file, static_cast<off_t>(piece * Piece)) == at;
            }
        }
        if (!mapped) {
            std::printf("  mapping failed: %s\n", std::strerror(errno));
            return;
        }
        const auto before = footprint();
        const auto fileTime = milliseconds([&] { std::memset(memory, 0x11, Bytes); });
        const auto filled = footprint();
        std::printf("  before / filled             %7.1f / %.1f MB\n  filling plain / file memory %7.1f / %.1f ms\n", before, filled, plainTime, fileTime);
        const bool gpu = fillOnGpu(device, memory, Quarter, 0x33);
        const bool kept = holds(memory, 0, Quarter, 0x11) && holds(memory, Quarter, 2 * Quarter, 0x33) && holds(memory, 2 * Quarter, Bytes, 0x11);
        std::vector<std::uint8_t> stored(Piece);
        const auto read = pread(file, stored.data(), stored.size(), static_cast<off_t>(Quarter));
        const bool shared = read == static_cast<ssize_t>(stored.size()) && holds(stored.data(), 0, stored.size(), 0x33);
        std::printf("  GPU ran: %s, contents right: %s, the file sees them: %s\n  FILE MEMORY WORKS: %s\n", gpu ? "yes" : "NO", kept ? "yes" : "NO", shared ? "yes" : "NO", gpu && kept && filled - before < megabytes(Bytes) / 2 ? "YES" : "no");
        munmap(memory, Bytes);
        close(file);
        for (const auto entry : entries) mach_port_deallocate(mach_task_self(), entry);
    }
}

struct PageStates {
    std::size_t present = 0;
    std::size_t changed = 0;
};

PageStates pageStates(const std::uint8_t* memory, std::size_t begin, std::size_t end) {
    PageStates states;
    const auto page = static_cast<std::size_t>(getpagesize());
    for (std::size_t at = begin; at < end; at += page) {
        integer_t disposition = 0;
        integer_t references = 0;
        if (mach_vm_page_query(mach_task_self(), reinterpret_cast<mach_vm_address_t>(memory + at), &disposition, &references) != KERN_SUCCESS) continue;
        if ((disposition & VM_PAGE_QUERY_PAGE_PRESENT) != 0) ++states.present;
        if ((disposition & VM_PAGE_QUERY_PAGE_DIRTY) != 0) ++states.changed;
    }
    return states;
}

void printStates(const char* moment, const std::uint8_t* memory, std::size_t begin, std::size_t end) {
    const auto states = pageStates(memory, begin, end);
    std::printf("  %-44s %zu of %zu pages in memory, %zu counted as changed\n", moment, states.present, (end - begin) / static_cast<std::size_t>(getpagesize()), states.changed);
}

bool fillWith(id<MTLCommandQueue> queue, id<MTLBuffer> buffer, std::size_t begin, std::size_t bytes, std::uint8_t value) {
    id<MTLCommandBuffer> commands = [queue commandBuffer];
    id<MTLBlitCommandEncoder> encoder = [commands blitCommandEncoder];
    [encoder fillBuffer:buffer range:NSMakeRange(begin, bytes) value:value];
    [encoder endEncoding];
    [commands commit];
    [commands waitUntilCompleted];
    return commands.status == MTLCommandBufferStatusCompleted;
}

std::size_t pagesWithout(const std::uint8_t* memory, std::size_t begin, std::size_t end, std::uint8_t value) {
    const auto page = static_cast<std::size_t>(getpagesize());
    std::size_t wrong = 0;
    for (std::size_t at = begin; at < end; at += page) wrong += holds(memory, at, at + page, value) ? 0 : 1;
    return wrong;
}

void dropPages(std::uint8_t* memory, std::size_t begin, std::size_t bytes) {
    if (msync(memory + begin, bytes, MS_SYNC | MS_INVALIDATE) != 0) std::printf("  dropping the pages failed: %s\n", std::strerror(errno));
}

void checkKeptWrites(id<MTLDevice> device) {
    std::printf("7. GPU writes when the system drops pages of the file\n");
    const int file = temporaryFile();
    if (file < 0 || ftruncate(file, static_cast<off_t>(Bytes)) != 0) {
        std::printf("  the file failed: %s\n", std::strerror(errno));
        return;
    }
    auto* memory = static_cast<std::uint8_t*>(mmap(nullptr, Bytes, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
    if (memory == MAP_FAILED) {
        std::printf("  mapping failed: %s\n", std::strerror(errno));
        return;
    }
    id<MTLCommandQueue> queue = [device newCommandQueue];
    std::size_t fresh = 0;
    std::size_t cleaned = 0;
    std::size_t punched = 0;
    std::size_t idle = 0;
    bool ran = true;
    @autoreleasepool {
        id<MTLBuffer> buffer = [device newBufferWithBytesNoCopy:memory length:Bytes options:MTLResourceStorageModeShared deallocator:nil];
        ran = buffer != nil && fillWith(queue, buffer, 0, Quarter, 0x21);
        printStates("written by the GPU for the first time", memory, 0, Quarter);
        fsync(file);
        printStates("after the file was synced", memory, 0, Quarter);
        ran = fillWith(queue, buffer, 0, Quarter, 0x22) && ran;
        printStates("written by the GPU again", memory, 0, Quarter);
        ran = fillWith(queue, buffer, Quarter, Quarter, 0x31) && ran;
        fpunchhole_t hole{};
        hole.fp_offset = static_cast<off_t>(3 * Quarter);
        hole.fp_length = static_cast<off_t>(Quarter / 2);
        if (fcntl(file, F_PUNCHHOLE, &hole) != 0) std::printf("  the hole failed: %s\n", std::strerror(errno));
        printStates("after a hole elsewhere in the file", memory, Quarter, 2 * Quarter);
        ran = fillWith(queue, buffer, Quarter, Quarter, 0x32) && ran;
        printStates("written by the GPU after the hole", memory, Quarter, 2 * Quarter);
        ran = fillWith(queue, buffer, 2 * Quarter, Quarter, 0x41) && ran;
    }
    printStates("the buffer is gone", memory, 0, Quarter);
    dropPages(memory, 0, 2 * Quarter);
    cleaned = pagesWithout(memory, 0, Quarter, 0x22);
    punched = pagesWithout(memory, Quarter, 2 * Quarter, 0x32);
    dropPages(memory, 2 * Quarter, Quarter);
    fresh = pagesWithout(memory, 2 * Quarter, 3 * Quarter, 0x41);
    @autoreleasepool {
        id<MTLBuffer> buffer = [device newBufferWithBytesNoCopy:memory length:Bytes options:MTLResourceStorageModeShared deallocator:nil];
        ran = fillWith(queue, buffer, 0, Quarter, 0x51) && ran;
        sleep(4);
        printStates("four idle seconds later", memory, 0, Quarter);
        fsync(file);
        ran = fillWith(queue, buffer, 0, Quarter, 0x52) && ran;
        printStates("synced while idle, written again", memory, 0, Quarter);
        sleep(4);
        dropPages(memory, 0, Quarter);
        idle = pagesWithout(memory, 0, Quarter, 0x52);
        ran = fillWith(queue, buffer, 0, Quarter, 0x53) && ran;
        std::printf("  the GPU and the processor see the same pages: %s\n", pagesWithout(memory, 0, Quarter, 0x53) == 0 ? "yes" : "NO");
    }
    std::printf("  lost pages: first write %zu, synced before %zu, hole before %zu, idle %zu\n  GPU WRITES ARE KEPT: %s\n", fresh, cleaned, punched, idle, ran && fresh + cleaned + punched + idle == 0 ? "YES" : "NO");
    munmap(memory, Bytes);
    close(file);
}

id<MTLComputePipelineState> pipelineNamed(id<MTLDevice> device, id<MTLLibrary> library, NSString* name) {
    NSError* error = nil;
    id<MTLComputePipelineState> pipeline = [device newComputePipelineStateWithFunction:[library newFunctionWithName:name] error:&error];
    if (pipeline == nil) std::printf("  the program %s failed: %s\n", name.UTF8String, error.localizedDescription.UTF8String);
    return pipeline;
}

void checkFences(id<MTLDevice> device) {
    @autoreleasepool {
        constexpr std::size_t Words = std::size_t{1} << 16u;
        constexpr int Rounds = 200;
        std::printf("8. one fence that two passes update\n");
        NSString* source = @"#include <metal_stdlib>\nusing namespace metal;\n"
                            "kernel void slow(device uint* out [[buffer(0)]], constant uint& value [[buffer(1)]], uint at [[thread_position_in_grid]]) { uint x = value + at; for (uint i = 0; i < 20000; ++i) x = x * 1664525u + 1013904223u; out[at] = value + (x == 0u ? 1u : 0u); }\n"
                            "kernel void quick(device uint* out [[buffer(0)]], constant uint& value [[buffer(1)]], uint at [[thread_position_in_grid]]) { out[at] = value; }\n"
                            "kernel void copy(device const uint* in [[buffer(0)]], device uint* out [[buffer(1)]], uint at [[thread_position_in_grid]]) { out[at] = in[at]; }\n";
        NSError* error = nil;
        id<MTLLibrary> library = [device newLibraryWithSource:source options:nil error:&error];
        if (library == nil) {
            std::printf("  the programs failed: %s\n", error.localizedDescription.UTF8String);
            return;
        }
        id<MTLComputePipelineState> slow = pipelineNamed(device, library, @"slow");
        id<MTLComputePipelineState> quick = pipelineNamed(device, library, @"quick");
        id<MTLComputePipelineState> copy = pipelineNamed(device, library, @"copy");
        if (slow == nil || quick == nil || copy == nil) return;
        const MTLResourceOptions untracked = MTLResourceStorageModeShared | MTLResourceHazardTrackingModeUntracked;
        id<MTLBuffer> first = [device newBufferWithLength:Words * 4 options:untracked];
        id<MTLBuffer> second = [device newBufferWithLength:Words * 4 options:untracked];
        id<MTLBuffer> result = [device newBufferWithLength:Words * 4 options:untracked];
        id<MTLCommandQueue> queue = [device newCommandQueue];
        id<MTLFence> fence = [device newFence];
        const auto run = [&](bool waits, std::uint32_t value) {
            id<MTLCommandBuffer> commands = [queue commandBuffer];
            id<MTLComputeCommandEncoder> producer = [commands computeCommandEncoder];
            [producer setComputePipelineState:slow];
            [producer setBuffer:first offset:0 atIndex:0];
            [producer setBytes:&value length:4 atIndex:1];
            [producer dispatchThreads:MTLSizeMake(Words, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [producer updateFence:fence];
            [producer endEncoding];
            id<MTLComputeCommandEncoder> other = [commands computeCommandEncoder];
            if (waits) [other waitForFence:fence];
            [other setComputePipelineState:quick];
            [other setBuffer:second offset:0 atIndex:0];
            [other setBytes:&value length:4 atIndex:1];
            [other dispatchThreads:MTLSizeMake(64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [other updateFence:fence];
            [other endEncoding];
            id<MTLComputeCommandEncoder> consumer = [commands computeCommandEncoder];
            [consumer waitForFence:fence];
            [consumer setComputePipelineState:copy];
            [consumer setBuffer:first offset:0 atIndex:0];
            [consumer setBuffer:result offset:0 atIndex:1];
            [consumer dispatchThreads:MTLSizeMake(Words, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
            [consumer endEncoding];
            [commands commit];
            [commands waitUntilCompleted];
            const auto* words = static_cast<const std::uint32_t*>(result.contents);
            return static_cast<std::size_t>(std::count_if(words, words + Words, [value](std::uint32_t word) { return word != value && word != value + 1; }));
        };
        std::size_t loose = 0;
        std::size_t chained = 0;
        for (int round = 0; round < Rounds; ++round) loose += run(false, 1000u + static_cast<std::uint32_t>(round)) != 0 ? 1 : 0;
        for (int round = 0; round < Rounds; ++round) chained += run(true, 5000u + static_cast<std::uint32_t>(round)) != 0 ? 1 : 0;
        std::printf("  rounds with old data: %zu of %d, with a wait in between %zu\n  A FENCE COVERS ALL PASSES: %s\n", loose, Rounds, chained, loose == 0 ? "YES" : "NO");
    }
}

}

int main() {
    @autoreleasepool {
        std::printf("%s, page size %d\n", NSProcessInfo.processInfo.operatingSystemVersionString.UTF8String, getpagesize());
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        std::printf("GPU: %s\n", device != nil ? device.name.UTF8String : "none");
        checkPieces(device);
        checkFile(device);
        checkKeptWrites(device);
        checkFences(device);
    }
    return 0;
}
