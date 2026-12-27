#include "prx/libSceAgcDriver/Graphics/include/PictureReport.hpp"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace AgcDriver;
using namespace AgcDriver::Graphics;

namespace {

int failures = 0;

void Expect(bool condition, const std::string& what) {
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", what.c_str());
    ++failures;
}

std::vector<std::uint8_t> Decoded(const std::string& text) {
    static const std::string letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<std::uint8_t> bytes;
    std::uint32_t bits = 0;
    int held = 0;
    for (const auto letter : text) {
        if (letter == '=') break;
        bits = bits << 6u | static_cast<std::uint32_t>(letters.find(letter));
        held += 6;
        if (held < 8) continue;
        held -= 8;
        bytes.push_back(static_cast<std::uint8_t>(bits >> held));
    }
    return bytes;
}

std::vector<std::uint8_t> Unpacked(const std::string& text, std::size_t texels, std::size_t texelBytes) {
    const auto packed = Decoded(text);
    std::vector<std::uint8_t> differences;
    for (std::size_t at = 0; at < packed.size(); ++at) {
        if (packed[at] != 0u) differences.push_back(packed[at]);
        else differences.insert(differences.end(), std::size_t{packed[++at]} + 1u, 0u);
    }
    Expect(differences.size() == texels * texelBytes, "an unpacked image has another size");
    differences.resize(texels * texelBytes);
    std::vector<std::uint8_t> bytes(differences.size());
    for (std::size_t plane = 0; plane < texelBytes; ++plane) {
        std::uint8_t value = 0;
        for (std::size_t texel = 0; texel < texels; ++texel) bytes[texel * texelBytes + plane] = value = static_cast<std::uint8_t>(value + differences[plane * texels + texel]);
    }
    return bytes;
}

void PackTests() {
    std::mt19937 random(7);
    for (std::uint32_t round = 0; round < 200; ++round) {
        ReportedImage image;
        image.width = 1u + random() % 700u;
        image.height = 1u + random() % 90u;
        image.texelBytes = std::size_t{1} << random() % 5u;
        image.rowBytes = image.width * image.texelBytes + random() % 3u * 16u;
        std::vector<std::byte> bytes(image.rowBytes * image.height);
        const auto kind = random() % 3u;
        for (std::size_t at = 0; at < bytes.size(); ++at) bytes[at] = static_cast<std::byte>(kind == 0u ? 0u : kind == 1u ? at / 997u : random());
        image.bytes = bytes;
        const auto columns = 1u + random() % 300u;
        const auto step = PictureReport::Step(image, columns);
        std::vector<std::uint8_t> wanted;
        std::size_t texels = 0;
        std::size_t across = 0;
        for (std::size_t y = step / 2u; y < image.height; y += step) {
            across = 0;
            for (std::size_t x = step / 2u; x < image.width; x += step, ++texels, ++across) {
                for (std::size_t byte = 0; byte < image.texelBytes; ++byte) wanted.push_back(std::to_integer<std::uint8_t>(bytes[y * image.rowBytes + x * image.texelBytes + byte]));
            }
        }
        Expect(across <= columns, "a reduced row is wider than asked");
        Expect(Unpacked(PictureReport::Pack(image, step), texels, image.texelBytes) == wanted, "an unpacked image differs");
        std::vector<std::byte> rows;
        for (std::size_t y = step / 2u; y < image.height; y += step) rows.insert(rows.end(), bytes.begin() + static_cast<std::ptrdiff_t>(y * image.rowBytes), bytes.begin() + static_cast<std::ptrdiff_t>((y + 1u) * image.rowBytes));
        image.bytes = rows;
        image.rowStep = step;
        Expect(Unpacked(PictureReport::Pack(image, step), texels, image.texelBytes) == wanted, "an image of which only the rows were read differs");
    }
}

std::size_t Count(const std::string& text, const std::string& part) {
    std::size_t count = 0;
    for (auto at = text.find(part); at != std::string::npos; at = text.find(part, at + part.size())) ++count;
    return count;
}

ShaderRecompiler::RecompileResult Program(std::uint64_t variant) {
    ShaderRecompiler::RecompileResult program;
    program.variantId = variant;
    ShaderRecompiler::DescriptorBinding images{};
    images.role = ShaderRecompiler::DescriptorRole::GuestImages;
    images.guestDescriptor = {0x00123400u, 0x5u, 0u, 0u, 0u, 0u, 0u, 0u};
    program.bindings.push_back(images);
    ShaderRecompiler::DescriptorBinding buffers{};
    buffers.role = ShaderRecompiler::DescriptorRole::GuestBuffers;
    buffers.guestDescriptor = {0x1000u, 0x40000u, 0x10u, 0u};
    program.bindings.push_back(buffers);
    program.pushConstants = {std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
    return program;
}

struct Run {
    std::string text;
    int finished = 0;
    std::vector<std::uint64_t> asked;
    std::size_t addresses = 0;
    PictureSources sources;

    Run() {
        PictureReport::CollectForTest(&text);
        sources.finishGpuWork = [this] { ++finished; };
        sources.read = [](std::uint64_t address, std::span<std::uint32_t> words) {
            std::fill(words.begin(), words.end(), static_cast<std::uint32_t>(address));
            return true;
        };
        sources.code = [this](std::uint64_t program) {
            asked.push_back(program);
            return std::vector<std::uint32_t>{0xbf810000u};
        };
        sources.images = [this](const std::unordered_set<std::uint64_t>& targets, const ImageSink& sink) {
            addresses = targets.size();
            const std::vector<std::byte> bytes(480u * 270u * 4u, std::byte{9});
            for (const auto address : targets) if (!sink({address, 480u, 270u, 37u, 4u, 1920u, 1u, bytes})) return;
        };
        sources.depths = [](const ImageSink& sink) {
            const std::vector<std::byte> bytes(480u * 270u * 4u);
            sink({0x7000u, 480u, 270u, 126u, 4u, 1920u, 1u, bytes});
        };
    }
    ~Run() { PictureReport::CollectForTest(nullptr); }
};

void ReportTests() {
    Run run;
    const auto mesh = Program(11);
    const auto pixel = Program(12);
    const auto compute = Program(13);
    State state{};
    state.colors.resize(1);
    state.colors[0].address = 0x8800u;
    state.blends.resize(1);
    state.depth.emplace();
    state.depth->address = 0x9900u;
    Pm4::DrawParameters draw{};
    const std::vector<CompiledShader> shaders{{ShaderRecompiler::ShaderStage::Mesh, &mesh, 0u}, {ShaderRecompiler::ShaderStage::Fragment, &pixel, 0u}};
    PictureReport::FrameEnds(run.sources);
    PictureReport::NoteDraw(state, draw, shaders);
    Expect(run.text.empty() && !PictureReport::Wanted(), "a report nobody asked for was written");
    PictureReport::Request();
    Expect(PictureReport::Wanted() && !PictureReport::Active(), "a report began in the middle of a frame");
    PictureReport::FrameEnds(run.sources);
    Expect(PictureReport::Active() && run.finished == 0, "a report did not begin with the next frame");
    PictureReport::Request();
    PictureReport::NoteDraw(state, draw, shaders);
    PictureReport::NoteDraw(state, draw, shaders);
    PictureReport::NoteDispatch({0x4400u, 1u, 2u, 3u}, compute);
    PictureReport::NoteDispatch({0x4400u, 1u, 2u, 3u}, compute);
    int serialized = 0;
    for (int repeat = 0; repeat < 2; ++repeat) PictureReport::NoteProgram(0x5500u, 11u, [&] { return ++serialized, std::string("RecompileRequest: x"); });
    PictureReport::NoteProgram(0x6600u, 12u, []() -> std::string { throw std::runtime_error("no text"); });
    PictureReport::NoteProgram(0x7700u, 14u, [] { return std::string(PictureReport::MostRequestBytes + 1u, 'y'); });
    PictureReport::FrameEnds(run.sources);
    Expect(!PictureReport::Wanted() && run.finished == 1, "a report did not end with its frame");
    Expect(Count(run.text, "[picture] draw ") == 2 && Count(run.text, "[picture]  stage ") == 4 && Count(run.text, "[picture] dispatch ") == 2, "the report lacks draws or dispatches");
    Expect(serialized == 1 && Count(run.text, "RecompileRequest: x") == 1 && Count(run.text, "not written: no text") == 1, "a program was written twice or stopped the report");
    Expect(run.asked == std::vector<std::uint64_t>{0x4400u, 0x7700u} && Count(run.text, "bf810000") == 2 && Count(run.text, "yy") == 0, "the code of a compute program, or of a graphics program with much memory, was not written once");
    Expect(run.addresses == 2 && Count(run.text, "[picture] image 0x") == 2 && Count(run.text, "[picture] depth 0x7000 480x270") == 1, "the report lacks images");
    Expect((Count(run.text, "image 0x50012340000") != 0), "an image descriptor's address is wrong");
    Expect(Count(run.text, "[slow-gpu] inputs of 0xb") == 1 && (Count(run.text, "region 0x1000+0x40") != 0), "the mesh program's memory was not written once");
    Expect((Count(run.text, " pushed 4030201") != 0), "the pushed words are wrong");
    Expect((Count(run.text, "report ends: 2 draws, 2 dispatches, 3 graphics programs, 2 programs as code, 1 depth surfaces, 2 images") != 0), "the last line has other counts");
    const auto before = run.text.size();
    PictureReport::FrameEnds(run.sources);
    PictureReport::NoteDispatch({0x4400u, 1u, 2u, 3u}, compute);
    Expect(run.text.size() == before, "a finished report went on");
}

void LimitTests() {
    Run run;
    run.sources.images = [](const std::unordered_set<std::uint64_t>&, const ImageSink& sink) {
        std::mt19937 random(3);
        std::vector<std::byte> bytes(240u * 2000u * 8u);
        for (auto& byte : bytes) byte = static_cast<std::byte>(random());
        for (std::uint64_t index = 0; index < 10; ++index) sink({index, 240u, 2000u, 97u, 8u, 1920u, 1u, bytes});
    };
    run.sources.finishGpuWork = [] {};
    const auto compute = Program(1);
    PictureReport::Request();
    PictureReport::FrameEnds(run.sources);
    for (std::uint32_t index = 0; index < 30000; ++index) PictureReport::NoteDispatch({index, 1u, 1u, 1u}, compute);
    for (std::uint64_t index = 0; index < 40; ++index) PictureReport::NoteProgram(index, index, [] { return std::string(std::size_t{200} << 10u, 'x'); });
    PictureReport::FrameEnds(run.sources);
    Expect((Count(run.text, " left out") != 0), "nothing was left out of a large report");
    Expect(run.text.size() < PictureReport::MostImageBytes + PictureReport::MostProgramBytes + PictureReport::MostCodeBytes + PictureReport::MostLineBytes + (std::size_t{6} << 20u), "a report is larger than its limits");
    PictureReport::Request();
    PictureReport::FrameEnds(run.sources);
    bool pending = false;
    run.sources.finishGpuWork = [&] {
        pending = PictureReport::Pending() && !PictureReport::Wanted();
        throw std::runtime_error("the device is gone");
    };
    PictureReport::FrameEnds(run.sources);
    Expect((Count(run.text, "report stopped: the device is gone") != 0) && !PictureReport::Wanted(), "a failed report did not stop");
    Expect(pending && !PictureReport::Pending(), "a report was not pending exactly while it was written");
}

}

int main() {
    PackTests();
    ReportTests();
    LimitTests();
    if (failures == 0) std::puts("picture report tests passed");
    return failures == 0 ? 0 : 1;
}
