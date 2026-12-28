#include "prx/libSceAgcDriver/Execution/include/Driver/Driver.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Draw.hpp"
#include "prx/libSceAgcDriver/Submit/include/Dcb.hpp"
#include "prx/libc/include/GuestAllocations.hpp"
#include "../MeshGeometryFixture.hpp"
#include "VulkanTestDevice.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using AgcDriver::Graphics::IndirectDrawPath;
using AgcDriver::Graphics::Require;

constexpr std::uint32_t Width = 64;
constexpr std::uint32_t Height = 64;
constexpr std::uint32_t Cells = 16;
constexpr std::size_t BlockBytes = 65536;
constexpr std::size_t RecordsOffset = 0;
constexpr std::size_t CountOffset = 4096;
constexpr std::size_t KernelOffset = 8192;
constexpr std::uint32_t FirstRecordWord = 0x8cu + 4u;

alignas(256) std::array<std::byte, Width * Height * 4> Pixels{};
alignas(256) constexpr std::array<std::uint16_t, 12> Indices{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
alignas(256) constexpr std::array<std::uint32_t, 4> PixelCode{0x7e0e02f2u, 0xf800180fu, 0x07070707u, 0xbf810000u};
constexpr std::array<std::uint32_t, 12> WriteRecordCode{0x7e000204u, 0x7e020205u, 0x7e040206u, 0x7e060207u, 0x7e080208u, 0x7e0a0280u, 0xe0781000u, 0x80000005u, 0xe0701010u, 0x80000405u, 0xbf8c3f70u, 0xbf810000u};

constexpr std::array<std::uint32_t, 8> PrologueCode{0x930e830eu, 0x930d830du, 0x800c0d0cu, 0x800c0e0cu, 0x4a0a0a0cu, 0xf4080204u, 0xfa000000u, 0xbf8cc07fu};
alignas(256) constexpr auto GeometryCode = [] {
    std::array<std::uint32_t, PrologueCode.size() + AgcDriver::Test::MeshGeometryCode.size()> code{};
    std::copy(PrologueCode.begin(), PrologueCode.end(), code.begin());
    std::copy(AgcDriver::Test::MeshGeometryCode.begin(), AgcDriver::Test::MeshGeometryCode.end(), code.begin() + PrologueCode.size());
    return code;
}();

alignas(256) constexpr auto Vertices = [] {
    std::array<std::array<float, 8>, Cells * 3u> vertices{};
    for (std::uint32_t cell = 0; cell < Cells; ++cell) {
        const float x = -1.0f + 0.5f * static_cast<float>(cell % 4u);
        const float y = -1.0f + 0.5f * static_cast<float>(cell / 4u);
        vertices[cell * 3u] = {x + 0.05f, y + 0.05f, 0, 1, 1, 1, 1, 1};
        vertices[cell * 3u + 1u] = {x + 0.45f, y + 0.05f, 0, 1, 1, 1, 1, 1};
        vertices[cell * 3u + 2u] = {x + 0.25f, y + 0.45f, 0, 1, 1, 1, 1, 1};
    }
    return vertices;
}();

alignas(16) std::array<std::uint32_t, 4> Descriptor{};

struct Header {
    Shader shader{};
    ShaderUserData users{};
};

Header GeometryHeader{};
Header PixelHeader{};

struct Record {
    std::uint32_t count;
    std::uint32_t instances;
    std::uint32_t first;
    std::uint32_t vertexOffset;
    std::uint32_t firstInstance;
};

void Register(Header& header, const std::uint32_t* code, std::size_t size, std::uint8_t type) {
    header.shader.file_header = 0x34333231u;
    header.shader.version = 0x18u;
    header.shader.header_size = sizeof(header);
    header.shader.shader_size = static_cast<std::uint32_t>(size);
    header.shader.code = code;
    header.shader.type = type;
    header.shader.user_data = &header.users;
    AgcDriverRegisterShader_nid_postfix(&header.shader);
}

void Write(std::vector<std::uint32_t>& commands, std::uint32_t opcode, std::uint32_t offset, std::uint32_t value) {
    commands.insert(commands.end(), {0xc0010000u | (opcode << 8u), offset, value});
}

void Pm4(std::vector<std::uint32_t>& commands, std::uint32_t opcode, std::initializer_list<std::uint32_t> body) {
    commands.push_back(0xc0000000u | (static_cast<std::uint32_t>(body.size() - 1u) << 16u) | (opcode << 8u));
    commands.insert(commands.end(), body);
}

std::uint32_t Low(std::uint64_t address) { return static_cast<std::uint32_t>(address); }
std::uint32_t High(std::uint64_t address) { return static_cast<std::uint32_t>(address >> 32u); }

std::vector<std::uint32_t> Setup(std::uint32_t firstIndex) {
    const auto color = reinterpret_cast<std::uintptr_t>(Pixels.data());
    const auto geometry = reinterpret_cast<std::uintptr_t>(GeometryCode.data());
    const auto pixel = reinterpret_cast<std::uintptr_t>(PixelCode.data());
    const auto table = reinterpret_cast<std::uintptr_t>(Descriptor.data());
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> context{
        {0x2d5, 0x20}, {0x1ff, 6}, {0x2ce, 3}, {0x29b, 2}, {0x2ab, 4}, {0x260, 0},
        {0x1b6, 0}, {0x207, 0}, {0x200, 0}, {0x203, 0x800},
        {0x2dc, 0xaa00}, {0x2f8, 0}, {0x292, 2}, {0x293, 0},
        {0x80, 0}, {0x8d, 0}, {0x83, 0xffff}, {0x8c, 0xa},
        {0x2f9, 0x2d}, {0x313, 0x6000}, {0x30e, 0xffffffff}, {0x30f, 0xffffffff},
        {0x206, 0x43f}, {0x204, 0x80000}, {0x205, 0x240},
        {0x8e, 0xf}, {0x8f, 0xf}, {0x202, 0xcc0010},
        {0x1c4, 0}, {0x1c5, 9}, {0x1c3, 4}, {0x31c, 0x28028},
        {0x31b, 0}, {0x31d, 0}, {0x3b0, ((Height - 1u) << 14u) | (Width - 1u)},
        {0x3b8, 0x9000000}, {0x1e0, 0}, {0xc, 0}, {0xd, (Height << 16u) | Width},
        {0x81, 0x80000000}, {0x82, (Height << 16u) | Width},
        {0x90, 0x80000000}, {0x91, (Height << 16u) | Width},
        {0x94, 0x80000000}, {0x95, (Height << 16u) | Width},
        {0x318, static_cast<std::uint32_t>(color >> 8u)}, {0x390, static_cast<std::uint32_t>(color >> 40u)},
        {0x10f, std::bit_cast<std::uint32_t>(32.0f)}, {0x110, std::bit_cast<std::uint32_t>(32.0f)},
        {0x111, std::bit_cast<std::uint32_t>(32.0f)}, {0x112, std::bit_cast<std::uint32_t>(32.0f)},
        {0x113, std::bit_cast<std::uint32_t>(1.0f)}, {0x114, 0},
        {0xb4, 0}, {0xb5, std::bit_cast<std::uint32_t>(1.0f)}
    };
    const std::vector<std::pair<std::uint32_t, std::uint32_t>> shaders{
        {0xc8, static_cast<std::uint32_t>(geometry >> 8u)}, {0xc9, static_cast<std::uint32_t>(geometry >> 40u)},
        {0x8a, 0x600c0000u}, {0x8b, (8u << 19u) | (3u << 16u) | (7u << 1u)},
        {0x8c, Low(table)}, {0x8d, High(table)}, {0x8e, 0}, {0x8f, 0},
        {FirstRecordWord, 0x40000000u}, {FirstRecordWord + 1u, 0x40000000u}, {FirstRecordWord + 2u, 0},
        {0x8, static_cast<std::uint32_t>(pixel >> 8u)}, {0x9, static_cast<std::uint32_t>(pixel >> 40u)}, {0xb, 0}
    };
    std::vector<std::uint32_t> commands;
    Write(commands, 0x79, 0x242, 4);
    Write(commands, 0x79, 0x24a, 0);
    Write(commands, 0x79, 0x25b, (6u << 9u) | 2u);
    for (const auto& [offset, value] : context) Write(commands, 0x69, offset, value);
    for (const auto& [offset, value] : shaders) Write(commands, 0x76, offset, value);
    commands.insert(commands.end(), {0xc0002a00u, 0u});
    const auto indices = reinterpret_cast<std::uintptr_t>(Indices.data() + firstIndex);
    Pm4(commands, 0x26, {Low(indices), High(indices)});
    Pm4(commands, 0x13, {static_cast<std::uint32_t>(Indices.size()) - firstIndex});
    return commands;
}

struct Block {
    std::uint8_t* bytes = nullptr;
    std::uint64_t At(std::size_t offset) const { return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(bytes + offset)); }
};

void WriteOnGpu(std::vector<std::uint32_t>& commands, const Block& block, std::uint64_t destination, const std::array<std::uint32_t, 5>& words) {
    const auto kernel = block.At(KernelOffset);
    Pm4(commands, 0x76, {0x20c, static_cast<std::uint32_t>(kernel >> 8u)});
    Pm4(commands, 0x76, {0x20d, static_cast<std::uint32_t>(kernel >> 40u) & 0xffu});
    Pm4(commands, 0x76, {0x207, 1});
    Pm4(commands, 0x76, {0x208, 1});
    Pm4(commands, 0x76, {0x209, 1});
    Pm4(commands, 0x76, {0x213, 9u << 1u});
    Pm4(commands, 0x76, {0x240, Low(destination), High(destination) & 0xffffu, 256u, 0x31016facu, words[0], words[1], words[2], words[3], words[4]});
    Pm4(commands, 0x15, {1, 1, 1, 0x41});
    Pm4(commands, 0x46, {0x407});
}

struct Case {
    const char* name;
    bool indexed;
    bool multi;
    bool drawIndex;
    bool counted;
    std::uint32_t count;
    std::vector<Record> records;
    std::vector<std::uint32_t> cells;
    std::uint32_t firstIndex = 0;
};

void Submit(std::vector<std::uint32_t>& commands) {
    Packet packet{commands.data(), static_cast<std::uint32_t>(commands.size()), 0, {}};
    Require(sceAgcDriverSubmitDcb(&packet) == 0, "a mesh indirect submission failed");
    AgcDriverWaitIdle_nid_postfix();
}

void Draw(const Block& block, const Case& test, bool onGpu) {
    Pixels.fill(std::byte{0});
    const std::uint32_t stride = test.multi ? 32u : test.indexed ? 20u : 16u;
    const auto records = block.At(RecordsOffset);
    const auto count = block.At(CountOffset);
    std::memset(block.bytes + RecordsOffset, 0xee, 1024);
    std::memset(block.bytes + CountOffset, 0xee, 64);
    std::vector<std::uint32_t> commands;
    std::vector<std::array<std::uint32_t, 5>> words;
    for (const auto& record : test.records) {
        if (test.indexed) words.push_back({record.count, record.instances, record.first, record.vertexOffset, record.firstInstance});
        else words.push_back({record.count, record.instances, record.vertexOffset, record.firstInstance, 0xeeeeeeeeu});
    }
    if (onGpu) {
        for (std::size_t record = 0; record < words.size(); ++record) WriteOnGpu(commands, block, records + record * stride, words[record]);
        if (test.counted) WriteOnGpu(commands, block, count, {test.count, 0, 0, 0, 0});
    } else {
        for (std::size_t record = 0; record < words.size(); ++record) std::memcpy(block.bytes + RecordsOffset + record * stride, words[record].data(), std::min<std::size_t>(stride, 20u));
        std::memcpy(block.bytes + CountOffset, &test.count, sizeof(test.count));
    }
    const auto setup = Setup(test.firstIndex);
    commands.insert(commands.end(), setup.begin(), setup.end());
    Pm4(commands, 0x11, {1, Low(records), High(records)});
    const auto initiator = test.indexed ? 0u : 2u;
    if (test.multi) {
        const auto drawIndex = test.drawIndex ? (FirstRecordWord + 2u) | (1u << 31u) : 0u;
        Pm4(commands, test.indexed ? 0x38u : 0x2cu, {0, FirstRecordWord, FirstRecordWord + 1u, drawIndex | (test.counted ? 1u << 30u : 0u), static_cast<std::uint32_t>(test.records.size()), test.counted ? Low(count) : 0u, test.counted ? High(count) : 0u, stride, initiator});
    } else Pm4(commands, test.indexed ? 0x25u : 0x24u, {0, FirstRecordWord, FirstRecordWord + 1u, initiator});
    Submit(commands);
    AgcDriver::GuestMemory::FlushGpuWrites(reinterpret_cast<std::uintptr_t>(Pixels.data()), Pixels.size());
    std::string drawn;
    std::string expected;
    for (std::uint32_t cell = 0; cell < Cells; ++cell) {
        const auto x = (cell % 4u) * 16u + 8u;
        const auto y = (cell / 4u) * 16u + 6u;
        drawn += std::to_integer<unsigned>(Pixels[(y * Width + x) * 4u]) > 200u ? '#' : '.';
        expected += std::find(test.cells.begin(), test.cells.end(), cell) != test.cells.end() ? '#' : '.';
    }
    Require(drawn == expected, std::string(test.name) + (onGpu ? " with records the GPU wrote" : " with records in memory") + " drew the cells " + drawn + ", expected " + expected);
}

const std::vector<Case>& Cases() {
    static const std::vector<Case> cases{
        {"an indexed multi draw", true, true, true, false, 0, {{3, 1, 0, 0, 0}, {3, 1, 3, 3, 0}, {0, 1, 0, 0, 0}, {3, 1, 0, 6, 2}, {3, 0, 0, 0, 0}, {6, 1, 3, 9, 0}}, {0, 3, 7, 9, 10}},
        {"an indexed multi draw without draw indices", true, true, false, false, 0, {{3, 1, 0, 0, 0}, {3, 1, 3, 3, 0}, {3, 1, 0, 6, 9}}, {0, 2, 11}},
        {"a counted indexed multi draw", true, true, true, true, 2, {{3, 1, 0, 3, 0}, {3, 1, 0, 6, 1}, {3, 1, 0, 12, 0}, {3, 1, 0, 15, 0}}, {1, 4}},
        {"a counted multi draw past its record limit", true, true, true, true, 9, {{3, 1, 0, 3, 0}, {3, 1, 0, 6, 1}}, {1, 4}},
        {"a counted multi draw of no records", true, true, true, true, 0, {{3, 1, 0, 3, 0}, {3, 1, 0, 6, 1}}, {}},
        {"a non-indexed multi draw", false, true, true, false, 0, {{3, 1, 0, 0, 0}, {3, 1, 0, 9, 1}, {6, 1, 0, 15, 5}}, {0, 5, 12, 13}},
        {"a single indexed draw", true, false, false, false, 0, {{3, 1, 0, 12, 3}}, {7}},
        {"a single non-indexed draw", false, false, false, false, 0, {{3, 1, 0, 12, 4}}, {8}},
        {"an indexed draw past its index buffer", true, true, false, false, 0, {{12, 1, 9, 3, 0}, {3, 1, 12, 0, 0}}, {4}},
        {"an index buffer that starts between dwords", true, true, true, false, 0, {{3, 1, 2, 0, 0}, {3, 1, 5, 0, 1}, {6, 1, 2, 18, 0}}, {1, 4, 9, 10}, 1}
    };
    return cases;
}

}

int main() {
#ifdef _WIN32
    _putenv_s("APS5_PROFILE_DRAW", "1");
#else
    setenv("APS5_PROFILE_DRAW", "1", 1);
#endif
    try {
        {
            const auto device = OpenVulkanTestDevice();
            if (!device) return VulkanTestSkipped;
            if (!TargetHasCapability(device->Target(), spv::CapabilityMeshShadingEXT)) {
                std::puts("skipped, the device has no VK_EXT_mesh_shader");
                return VulkanTestSkipped;
            }
            if (device->DeviceName().starts_with("llvmpipe")) {
                std::puts("skipped, the device has no mesh shader compiler that handles these programs (llvmpipe)");
                return VulkanTestSkipped;
            }
        }
        const auto vertices = reinterpret_cast<std::uintptr_t>(Vertices.data());
        Descriptor = {Low(vertices), (High(vertices) & 0xffffu) | (32u << 16u), static_cast<std::uint32_t>(Vertices.size()), 0x01016facu};
        Register(GeometryHeader, GeometryCode.data(), sizeof(GeometryCode), 2);
        Register(PixelHeader, PixelCode.data(), sizeof(PixelCode), 1);
        Block block{static_cast<std::uint8_t*>(std::aligned_alloc(BlockBytes, BlockBytes))};
        Require(block.bytes != nullptr, "cannot allocate the record block");
        std::memset(block.bytes, 0, BlockBytes);
        std::memcpy(block.bytes + KernelOffset, WriteRecordCode.data(), sizeof(WriteRecordCode));
        GuestAllocations::Mutation().Add(block.bytes, BlockBytes, true, true, true);
        const bool records = std::getenv("APS5_NO_GPU_MESH_RECORDS") == nullptr;
        const bool alwaysOnGpu = std::getenv("APS5_NO_SETTLED_INDIRECT_READ") != nullptr;
        for (const auto& test : Cases()) {
            Draw(block, test, false);
            for (const bool onGpu : {false, true}) {
                const auto before = AgcDriver::Graphics::IndirectDrawCounts();
                Draw(block, test, onGpu);
                const auto after = AgcDriver::Graphics::IndirectDrawCounts();
                std::string paths;
                for (std::size_t path = 0; path < after.size(); ++path) {
                    if (after[path] != before[path]) paths += " " + std::string(AgcDriver::Graphics::IndirectDrawPathName(static_cast<IndirectDrawPath>(path)));
                }
                std::printf("%s, records %s:%s\n", test.name, onGpu ? "written by the GPU" : "in memory", paths.empty() ? " not drawn" : paths.c_str());
                const auto gpu = static_cast<std::size_t>(IndirectDrawPath::Gpu);
                Require(!records || !alwaysOnGpu || test.cells.empty() || after[gpu] != before[gpu], std::string(test.name) + " was read on the CPU");
                const auto cpu = static_cast<std::size_t>(IndirectDrawPath::NonVertexPath);
                Require(!records || after[cpu] == before[cpu], std::string(test.name) + " still builds its mesh program per record");
            }
        }
        AgcDriverShutdown_nid_postfix();
        std::cout << "Mesh draws took every record's base vertex, start instance and draw index\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        AgcDriverShutdown_nid_postfix();
        return 1;
    }
}
