#include "DepthFastClearHarness.hpp"
#include "VulkanTestDevice.hpp"
#include "prx/libSceAgcDriver/Execution/include/GuestMemory.hpp"
#include "prx/libSceAgcDriver/Graphics/include/ColorTargetLayout.hpp"
#include "prx/libSceAgcDriver/Graphics/include/DepthSurface.hpp"
#include "prx/libSceAgcDriver/Graphics/include/PictureReport.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Recorder.hpp"
#include "prx/libSceAgcDriver/Graphics/include/Texture.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace AgcDriver;
using Graphics::Require;

constexpr VkExtent2D Extent{256, 128};
constexpr std::size_t BlockBytes = 65536;
constexpr std::size_t SurfaceBytes = 4 * BlockBytes;
std::array<std::byte, 2 * SurfaceBytes + BlockBytes> Memory{};

std::uintptr_t ColorAddress() {
    return (reinterpret_cast<std::uintptr_t>(Memory.data()) + BlockBytes - 1u) / BlockBytes * BlockBytes;
}

void Draw(VulkanDevice& device, const DepthFastClearHarness::Shaders& compiled) {
    using ShaderRecompiler::ShaderStage;
    const std::array<Graphics::CompiledShader, 2> shaders{{{ShaderStage::Vertex, &compiled.vertex, 0}, {ShaderStage::Fragment, &compiled.pixel, PixelPushOffset(compiled.vertexPush, device.Target())}}};
    Graphics::State state{};
    state.stages = {Graphics::ShaderPath::Vertex, 0u, 32u, 32u, std::nullopt, std::nullopt};
    const auto bytes = Graphics::ColorTargetLayout(Extent.width, Extent.height, Graphics::ColorTileMode::RenderTarget, 4).Bytes();
    Require(bytes <= SurfaceBytes, "the color target does not fit");
    state.color = {ColorAddress(), Extent, VK_FORMAT_R8G8B8A8_UNORM, bytes, 0xe4u, Graphics::ColorTileMode::RenderTarget, 4u};
    state.colors = {state.color};
    state.hasColorTarget = true;
    state.depth = Graphics::DepthTarget{ColorAddress() + SurfaceBytes, 0u, Extent, VK_FORMAT_D32_SFLOAT, 1.0f, 0u, 0u, false};
    state.depthWrite = true;
    state.depthTest = true;
    state.depthCompare = VK_COMPARE_OP_ALWAYS;
    state.renderExtent = Extent;
    state.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    state.viewport = {0, static_cast<float>(Extent.height), static_cast<float>(Extent.width), -static_cast<float>(Extent.height), 0.0f, 1.0f};
    state.scissor = {{0, 0}, Extent};
    state.cullMode = VK_CULL_MODE_NONE;
    state.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    state.blend.colorWriteMask = 15;
    state.blends = {state.blend};
    const Pm4::DrawParameters draw{0, 3u, 0, 1, 0, false};
    device.Draw(state, draw, shaders);
    Graphics::PictureReport::NoteDraw(state, draw, shaders);
}

}

int main() {
    try {
        const auto device = OpenVulkanTestDevice();
        if (!device) return VulkanTestSkipped;
        const auto shaders = DepthFastClearHarness::Compile(*device);
        std::string text;
        Graphics::PictureReport::CollectForTest(&text);
        std::size_t colors = 0;
        std::size_t depths = 0;
        const auto check = [](const Graphics::ReportedImage& image, std::uint32_t wanted, std::uint32_t step) {
            const auto bytes = image.rowBytes * (image.height / step);
            Require(image.width == Extent.width && image.height == Extent.height && image.texelBytes == 4u && image.rowStep == step && image.bytes.size() >= bytes, "a reported image has another size");
            for (std::size_t at = 0; at < bytes; at += 4u) {
                std::uint32_t value = 0;
                std::memcpy(&value, image.bytes.data() + at, sizeof(value));
                Require(value == wanted, "a reported image holds " + std::to_string(value) + " at " + std::to_string(at) + ", expected " + std::to_string(wanted));
            }
        };
        const Graphics::PictureSources sources{
            [&] { device->WaitIdle(); }, Graphics::Recorder::ReadGuestWords, Graphics::Recorder::GuestCode,
            [&](const std::unordered_set<std::uint64_t>& addresses, const Graphics::ImageSink& sink) {
                Graphics::StorageTexture::Report(addresses, [&](const Graphics::ReportedImage& image) {
                    check(image, 0xffffffffu, 2u);
                    return ++colors, sink(image);
                });
            },
            [&](const Graphics::ImageSink& sink) {
                Graphics::ReportDepthSurfaces([&](const Graphics::ReportedImage& image) {
                    check(image, std::bit_cast<std::uint32_t>(0.5f), 1u);
                    return ++depths, sink(image);
                });
            },
        };
        for (int round = 0; round < 2; ++round) {
            Graphics::PictureReport::Request();
            Graphics::PictureReport::FrameEnds(sources);
            Draw(*device, shaders);
            Graphics::PictureReport::FrameEnds(sources);
        }
        Graphics::PictureReport::CollectForTest(nullptr);
        Require(colors == 2 && depths == 2, "the reports held " + std::to_string(colors) + " color and " + std::to_string(depths) + " depth images:\n" + text);
        Require(text.find("report stopped") == std::string::npos && text.find("1 depth surfaces, 1 images") != std::string::npos, "a report failed:\n" + text);
        std::puts("picture report image tests passed");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
