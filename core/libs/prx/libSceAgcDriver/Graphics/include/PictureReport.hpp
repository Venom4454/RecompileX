#ifndef CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_PICTUREREPORT_HPP
#define CORE_LIBS_PRX_LIBSCEAGCDRIVER_GRAPHICS_INCLUDE_PICTUREREPORT_HPP

#include "prx/libSceAgcDriver/Execution/include/Pm4.hpp"
#include "prx/libSceAgcDriver/Graphics/include/GpuPace.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Resources.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Shaders.hpp"
#include "prx/libSceAgcDriver/Graphics/include/State.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace AgcDriver::Graphics {

struct ReportedImage {
    std::uint64_t address = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t format = 0;
    std::size_t texelBytes = 0;
    std::size_t rowBytes = 0;
    std::uint32_t rowStep = 1;
    std::span<const std::byte> bytes;
};

using ImageSink = std::function<bool(const ReportedImage&)>;

bool ReportImage(const Context& context, VkImage source, const VkBufferImageCopy& region, ReportedImage image, std::uint32_t columns, const ImageSink& sink);

struct PictureSources {
    std::function<void()> finishGpuWork;
    GpuPace::ReadArguments read;
    std::function<std::vector<std::uint32_t>(std::uint64_t)> code;
    std::function<void(const std::unordered_set<std::uint64_t>&, const ImageSink&)> images;
    std::function<void(const ImageSink&)> depths;
};

class PictureReport {
public:
    static constexpr std::uint32_t ColorColumns = 240;
    static constexpr std::uint32_t DepthColumns = 480;
    static constexpr std::uint32_t LeastWidth = 240;
    static constexpr std::uint32_t LeastHeight = 120;
    static constexpr std::size_t MostProgramBytes = std::size_t{4} << 20u;
    static constexpr std::size_t MostRequestBytes = std::size_t{256} << 10u;
    static constexpr std::size_t MostCodeBytes = std::size_t{4} << 20u;
    static constexpr std::size_t MostImageBytes = std::size_t{8} << 20u;
    static constexpr std::size_t MostLineBytes = std::size_t{2} << 20u;
    static constexpr std::size_t MostMemoryBytes = std::size_t{1} << 20u;

    static void Request();
    static bool Wanted() noexcept;
    static bool Active() noexcept;
    static bool Pending() noexcept;
    static void NoteDraw(const State& state, const Pm4::DrawParameters& draw, std::span<const CompiledShader> shaders);
    static void NoteDispatch(const GpuWork& work, const ShaderRecompiler::RecompileResult& program);
    static void NoteProgram(std::uint64_t address, std::uint64_t variant, const std::function<std::string()>& text);
    static void FrameEnds(const PictureSources& sources);

    static std::string Pack(const ReportedImage& image, std::uint32_t step);
    static std::uint32_t Step(const ReportedImage& image, std::uint32_t columns);
    static void CollectForTest(std::string* text);
};

}

#endif
