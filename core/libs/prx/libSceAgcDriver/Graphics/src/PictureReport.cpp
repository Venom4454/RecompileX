#include "prx/libSceAgcDriver/Graphics/include/PictureReport.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <exception>
#include <mutex>
#include <vector>

namespace AgcDriver::Graphics {

namespace {

enum class Stage : std::uint8_t { Idle, Requested, Collecting, Writing };

struct Frame {
    std::unordered_set<std::uint64_t> targets;
    std::unordered_set<std::uint64_t> programs;
    std::vector<std::uint64_t> code;
    std::vector<GpuWork> meshes;
    std::size_t draws = 0;
    std::size_t dispatches = 0;
    std::size_t lineBytes = 0;
    std::size_t programBytes = 0;
};

struct Report : Frame {
    std::mutex mutex;
    std::atomic<std::string*> collected{nullptr};
};

std::atomic<Stage> stage{Stage::Idle};

Report& Shared() {
    static auto* report = new Report;
    return *report;
}

void write(const std::string& text) {
    if (auto* collected = Shared().collected.load(std::memory_order_acquire); collected != nullptr) *collected += text;
    else std::fwrite(text.data(), 1, text.size(), stderr);
}

template <typename... Arguments>
std::string format(const char* pattern, Arguments... arguments) {
    std::array<char, 512> text{};
    const auto length = std::snprintf(text.data(), text.size(), pattern, arguments...);
    return {text.data(), static_cast<std::size_t>(std::clamp(length, 0, static_cast<int>(text.size()) - 1))};
}

unsigned long long wide(std::uint64_t value) {
    return static_cast<unsigned long long>(value);
}

void addWords(std::string& text, const char* name, std::span<const std::uint32_t> words) {
    if (words.empty()) return;
    text += name;
    for (const auto word : words) text += format(" %x", word);
}

std::uint64_t imageAddress(std::span<const std::uint32_t> words) {
    return (static_cast<std::uint64_t>(words[1] & 0xffu) << 32u | words[0]) << 8u;
}

std::vector<std::uint32_t> inputWords(const ShaderRecompiler::RecompileResult& program) {
    using Role = ShaderRecompiler::DescriptorRole;
    std::vector<std::uint32_t> inputs;
    for (const auto& binding : program.bindings) {
        const bool buffers = binding.role == Role::GuestBuffers;
        if (!buffers && binding.role != Role::FlattenedSrt && binding.role != Role::ShaderData) continue;
        inputs.insert(inputs.end(), {buffers ? GpuInput::Buffers : GpuInput::Constants, static_cast<std::uint32_t>(binding.guestDescriptor.size())});
        inputs.insert(inputs.end(), binding.guestDescriptor.begin(), binding.guestDescriptor.end());
    }
    return inputs;
}

std::string describeProgram(Report& report, const ShaderRecompiler::RecompileResult& program) {
    using Role = ShaderRecompiler::DescriptorRole;
    constexpr std::size_t ImageWords = 8;
    std::string text = format(" variant=0x%llx", wide(program.variantId));
    for (const auto& binding : program.bindings) {
        if (binding.role == Role::GuestBuffers) addWords(text, " buffers", binding.guestDescriptor);
        if (binding.role != Role::GuestImages) continue;
        addWords(text, " images", binding.guestDescriptor);
        text += " written";
        for (std::size_t index = 0; (index + 1u) * ImageWords <= binding.guestDescriptor.size(); ++index) {
            const auto words = std::span(binding.guestDescriptor).subspan(index * ImageWords, ImageWords);
            text += index < binding.imageWritten.size() && binding.imageWritten[index] ? "1" : "0";
            if (words[0] != 0u) report.targets.insert(imageAddress(words));
        }
    }
    std::vector<std::uint32_t> pushed;
    for (std::size_t at = 0; at + sizeof(std::uint32_t) <= program.pushConstants.size(); at += sizeof(std::uint32_t)) {
        std::uint32_t word = 0;
        for (std::size_t byte = 0; byte < sizeof(word); ++byte) word |= std::to_integer<std::uint32_t>(program.pushConstants[at + byte]) << (byte * 8u);
        pushed.push_back(word);
    }
    addWords(text, " pushed", pushed);
    return text + "\n";
}

void writeLine(Report& report, const std::string& text) {
    if (report.lineBytes + text.size() > PictureReport::MostLineBytes) return;
    report.lineBytes += text.size();
    write(text);
}

std::string encoded(std::span<const std::uint8_t> bytes) {
    static constexpr char Letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string text;
    text.reserve((bytes.size() + 2u) / 3u * 4u);
    for (std::size_t at = 0; at < bytes.size(); at += 3u) {
        const auto left = bytes.size() - at;
        const std::uint32_t value = static_cast<std::uint32_t>(bytes[at]) << 16u | (left > 1u ? static_cast<std::uint32_t>(bytes[at + 1u]) << 8u : 0u) | (left > 2u ? bytes[at + 2u] : 0u);
        text += Letters[value >> 18u];
        text += Letters[value >> 12u & 63u];
        text += left > 1u ? Letters[value >> 6u & 63u] : '=';
        text += left > 2u ? Letters[value & 63u] : '=';
    }
    return text;
}

void writeImage(std::size_t& written, const char* name, const ReportedImage& image, std::uint32_t columns) {
    constexpr std::size_t LineLetters = 4096;
    const auto step = PictureReport::Step(image, columns);
    const auto text = PictureReport::Pack(image, step);
    const bool kept = written + text.size() <= PictureReport::MostImageBytes;
    write(format("[picture] %s 0x%llx %ux%u format=%u texel=%zu step=%u%s\n", name, wide(image.address), image.width, image.height, image.format, image.texelBytes, step, kept ? "" : " left out"));
    if (!kept) return;
    written += text.size();
    for (std::size_t at = 0; at < text.size(); at += LineLetters) {
        write("[picture] shader part of image " + format("0x%llx %zu ", wide(image.address), at) + text.substr(at, LineLetters) + "\n");
    }
}

void noteCode(Frame& report, std::uint64_t program) {
    if (std::find(report.code.begin(), report.code.end(), program) == report.code.end()) report.code.push_back(program);
}

void writeCode(const Frame& report, const PictureSources& sources) {
    constexpr std::size_t LineWords = 512;
    std::size_t written = 0;
    for (const auto program : report.code) {
        const auto code = sources.code ? sources.code(program) : std::vector<std::uint32_t>{};
        const bool kept = written + code.size() * 8u <= PictureReport::MostCodeBytes;
        write(format("[picture] code of program 0x%llx, %zu words%s\n", wide(program), code.size(), kept ? "" : ", left out"));
        if (!kept) continue;
        written += code.size() * 8u;
        for (std::size_t at = 0; at < code.size(); at += LineWords) {
            auto line = format("[picture] shader part 0x%llx %zu ", wide(program), at);
            for (auto word = at; word < std::min(code.size(), at + LineWords); ++word) line += format("%08x", code[word]);
            write(line + "\n");
        }
    }
}

void begin(Report& report) {
    std::lock_guard lock(report.mutex);
    static_cast<Frame&>(report) = {};
    write("[picture] report begins\n");
}

void finish(const Frame& report, const PictureSources& sources) {
    if (sources.finishGpuWork) sources.finishGpuWork();
    std::size_t images = 0;
    std::size_t depths = 0;
    std::size_t written = 0;
    if (sources.depths) {
        sources.depths([&](const ReportedImage& image) {
            writeImage(written, "depth", image, PictureReport::DepthColumns);
            return ++depths, written < PictureReport::MostImageBytes;
        });
    }
    if (sources.images) {
        sources.images(report.targets, [&](const ReportedImage& image) {
            writeImage(written, "image", image, PictureReport::ColorColumns);
            return ++images, written < PictureReport::MostImageBytes;
        });
    }
    writeCode(report, sources);
    if (!report.meshes.empty()) write(GpuPace::Describe(report.meshes, sources.read, PictureReport::MostMemoryBytes));
    write(format("[picture] report ends: %zu draws, %zu dispatches, %zu graphics programs, %zu programs as code, %zu depth surfaces, %zu images, %zu KB of image text\n", report.draws, report.dispatches, report.programs.size(), report.code.size(), depths, images, written >> 10u));
}

}

bool ReportImage(const Context& context, VkImage source, const VkBufferImageCopy& region, ReportedImage image, std::uint32_t columns, const ImageSink& sink) {
    constexpr std::size_t RowAlignment = 16;
    image.rowStep = PictureReport::Step(image, columns);
    const auto rowTexels = (image.width * image.texelBytes + RowAlignment - 1u) / RowAlignment * RowAlignment / image.texelBytes;
    image.rowBytes = rowTexels * image.texelBytes;
    std::vector<VkBufferImageCopy> rows;
    for (auto y = image.rowStep / 2u; y < image.height; y += image.rowStep) {
        auto row = region;
        row.bufferOffset = rows.size() * image.rowBytes;
        row.bufferRowLength = static_cast<std::uint32_t>(rowTexels);
        row.imageOffset.y = static_cast<std::int32_t>(y);
        row.imageExtent = {image.width, 1u, 1u};
        rows.push_back(row);
    }
    if (rows.empty()) return true;
    Buffer host(context, rows.size() * image.rowBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    CommandBatch batch(context);
    const auto commands = batch.Handle();
    RecordMemoryBarrier(context, commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    context.Function<PFN_vkCmdCopyImageToBuffer>("vkCmdCopyImageToBuffer")(commands, source, VK_IMAGE_LAYOUT_GENERAL, host.Handle(), static_cast<std::uint32_t>(rows.size()), rows.data());
    RecordMemoryBarrier(context, commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
    batch.SubmitAndWait();
    image.bytes = std::as_bytes(std::span(host.Bytes()));
    return sink(image);
}

void PictureReport::Request() {
    auto expected = Stage::Idle;
    stage.compare_exchange_strong(expected, Stage::Requested, std::memory_order_acq_rel);
}

bool PictureReport::Wanted() noexcept {
    const auto now = stage.load(std::memory_order_relaxed);
    return now == Stage::Requested || now == Stage::Collecting;
}

bool PictureReport::Pending() noexcept {
    return stage.load(std::memory_order_acquire) != Stage::Idle;
}

bool PictureReport::Active() noexcept {
    return stage.load(std::memory_order_relaxed) == Stage::Collecting;
}

void PictureReport::NoteDraw(const State& state, const Pm4::DrawParameters& draw, std::span<const CompiledShader> shaders) {
    auto& report = Shared();
    std::lock_guard lock(report.mutex);
    if (!Active()) return;
    auto text = format("[picture] draw %zu path=%u count=%u instances=%u indexed=%d index=0x%llx+%u first=%u,%u indirect=0x%llx topology=%u cull=%u front=%u fill=%u samples=%u", report.draws++, static_cast<unsigned>(state.stages.path), draw.indexCount, draw.instanceCount, draw.indexed ? 1 : 0, wide(draw.indexAddress), draw.indexSize, draw.firstVertex, draw.firstInstance,
        wide(draw.indirect ? draw.indirect->arguments : 0u), static_cast<unsigned>(state.topology), static_cast<unsigned>(state.cullMode), static_cast<unsigned>(state.frontFace), static_cast<unsigned>(state.polygonMode), state.samples);
    text += format(" viewport=%g,%g,%g,%g,%g,%g scissor=%d,%d,%u,%u bias=%d,%g,%g", state.viewport.x, state.viewport.y, state.viewport.width, state.viewport.height, state.viewport.minDepth, state.viewport.maxDepth, state.scissor.offset.x, state.scissor.offset.y, state.scissor.extent.width, state.scissor.extent.height, state.depthBias ? 1 : 0, state.depthBiasConstant, state.depthBiasSlope);
    if (state.depth) {
        text += format(" depth=0x%llx:%u:%ux%u:test%d:write%d:compare%u:clip%g,%g:remap%u,%g,%g:stencil%d", wide(state.depth->address), static_cast<unsigned>(state.depth->format), state.depth->extent.width, state.depth->extent.height, state.depthTest ? 1 : 0, state.depthWrite ? 1 : 0, static_cast<unsigned>(state.depthCompare), state.depthScale, state.depthOffset, state.depthRemap.mode, state.depthRemap.scale, state.depthRemap.offset, state.stencilTest ? 1 : 0);
    }
    for (std::size_t index = 0; index < state.colors.size(); ++index) {
        const auto& color = state.colors[index];
        report.targets.insert(color.MemoryAddress());
        text += format(" target%u=0x%llx:%u:%ux%u", color.slot, wide(color.MemoryAddress()), static_cast<unsigned>(color.format), color.extent.width, color.extent.height);
        if (index < state.blends.size()) text += format(":mask%x:blend%d,%u,%u,%u", state.blends[index].colorWriteMask, state.blends[index].blendEnable != VK_FALSE ? 1 : 0, static_cast<unsigned>(state.blends[index].srcColorBlendFactor), static_cast<unsigned>(state.blends[index].dstColorBlendFactor), static_cast<unsigned>(state.blends[index].colorBlendOp));
    }
    writeLine(report, text + "\n");
    for (const auto& shader : shaders) {
        if (shader.program == nullptr) continue;
        writeLine(report, format("[picture]  stage %u", static_cast<unsigned>(shader.stage)) + describeProgram(report, *shader.program));
        const auto same = [&](const GpuWork& other) { return other.program == shader.program->variantId; };
        if (shader.stage != ShaderRecompiler::ShaderStage::Mesh || std::any_of(report.meshes.begin(), report.meshes.end(), same)) continue;
        GpuWork work;
        work.program = shader.program->variantId;
        work.inputs = std::make_shared<const std::vector<std::uint32_t>>(inputWords(*shader.program));
        report.meshes.push_back(std::move(work));
    }
}

void PictureReport::NoteDispatch(const GpuWork& work, const ShaderRecompiler::RecompileResult& program) {
    auto& report = Shared();
    std::lock_guard lock(report.mutex);
    if (!Active()) return;
    writeLine(report, format("[picture] dispatch %zu after draw %zu program=0x%llx %ux%ux%u indirect=0x%llx", report.dispatches++, report.draws, wide(work.program), work.x, work.y, work.z, wide(work.arguments)) + describeProgram(report, program));
    noteCode(report, work.program);
}

void PictureReport::NoteProgram(std::uint64_t address, std::uint64_t variant, const std::function<std::string()>& text) {
    auto& report = Shared();
    std::lock_guard lock(report.mutex);
    if (!Active()) return;
    writeLine(report, format("[picture] variant 0x%llx is program 0x%llx\n", wide(variant), wide(address)));
    if (!report.programs.insert(address).second) return;
    if (report.programBytes >= MostProgramBytes) return noteCode(report, address);
    std::string request;
    try {
        request = text();
    } catch (const std::exception& error) {
        request = std::string("not written: ") + error.what();
    }
    if (request.size() > MostRequestBytes) return noteCode(report, address);
    report.programBytes += request.size();
    write(format("[picture] program 0x%llx, shader part of %zu bytes\n", wide(address), request.size()) + request + "\n[picture] program ends\n");
}

void PictureReport::FrameEnds(const PictureSources& sources) {
    const auto now = stage.load(std::memory_order_acquire);
    if (now != Stage::Requested && now != Stage::Collecting) return;
    auto& report = Shared();
    if (now == Stage::Requested) {
        begin(report);
        stage.store(Stage::Collecting, std::memory_order_release);
        return;
    }
    stage.store(Stage::Writing, std::memory_order_release);
    Frame frame;
    {
        std::lock_guard lock(report.mutex);
        frame = std::move(static_cast<Frame&>(report));
    }
    try {
        finish(frame, sources);
    } catch (const std::exception& error) {
        write(std::string("[picture] report stopped: ") + error.what() + "\n");
    }
    stage.store(Stage::Idle, std::memory_order_release);
}

std::uint32_t PictureReport::Step(const ReportedImage& image, std::uint32_t columns) {
    return std::max(1u, (image.width + columns - 1u) / std::max(1u, columns));
}

std::string PictureReport::Pack(const ReportedImage& image, std::uint32_t step) {
    std::vector<std::uint8_t> packed;
    std::size_t zeros = 0;
    const auto endZeros = [&] {
        for (; zeros != 0; zeros -= std::min<std::size_t>(zeros, 256u)) {
            packed.push_back(0u);
            packed.push_back(static_cast<std::uint8_t>(std::min<std::size_t>(zeros, 256u) - 1u));
        }
    };
    for (std::size_t plane = 0; plane < image.texelBytes; ++plane) {
        std::uint8_t before = 0;
        for (std::size_t y = step / 2u; y < image.height; y += step) {
            for (std::size_t x = step / 2u; x < image.width; x += step) {
                const auto at = y / image.rowStep * image.rowBytes + x * image.texelBytes + plane;
                const auto value = at < image.bytes.size() ? std::to_integer<std::uint8_t>(image.bytes[at]) : std::uint8_t{0};
                const auto difference = static_cast<std::uint8_t>(value - before);
                before = value;
                if (difference == 0u) {
                    ++zeros;
                    continue;
                }
                endZeros();
                packed.push_back(difference);
            }
        }
    }
    endZeros();
    return encoded(packed);
}

void PictureReport::CollectForTest(std::string* text) {
    Shared().collected.store(text, std::memory_order_release);
}

}
