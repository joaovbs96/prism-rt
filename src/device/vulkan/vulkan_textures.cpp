// Vulkan device textures: texel storage, the early uploads of prepared GPU
// copies, and the scene's images (uploadImages).
#include "vulkan_device_impl.h"
#include "vulkan_memory_heaps.h"
#include "device/gpu/texture_plan_scene.h"

#include "core/exit_guard.h"
#include "core/load_profile.h"
#include "core/utf8_path.h"
#include "scene/scene_manager.h"
#include "texture/gpu_prepared.h"

#include <OpenImageIO/imageio.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_reduce.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <iostream>
#include <optional>

namespace prism::device {

namespace {

using gpu_texture::FloatToHalf; // IEEE binary16, round to nearest even (MSVC has no _Float16)

int StorageBytes(Storage s)
{
    switch (s) {
    case Storage::Unorm8: case Storage::Srgb8: return 1;
    case Storage::Unorm16: case Storage::Float16: return 2;
    default: return 4;
    }
}

// Encodes component `c` of a texel as the .tx.exr path always has.
inline void EncodeTexel(Storage s, float v, int c, uint8_t* texel)
{
    switch (s) {
    case Storage::Srgb8:
        if (c < 3) {
            *texel = gpu_texture::LinearToSrgb8(v);
            break;
        }
        [[fallthrough]];
    case Storage::Unorm8: *texel = uint8_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); break;
    case Storage::Unorm16: {
        const uint16_t u = uint16_t(std::lround(std::clamp(v, 0.0f, 1.0f) * 65535.0f));
        std::memcpy(texel, &u, 2);
        break;
    }
    case Storage::Float16: {
        const uint16_t h = FloatToHalf(v);
        std::memcpy(texel, &h, 2);
        break;
    }
    default: std::memcpy(texel, &v, 4);
    }
}

OIIO::TypeDesc ComponentType(gpu_texture::Component c)
{
    switch (c) {
    case gpu_texture::Component::Unorm8: return OIIO::TypeDesc::UINT8;
    case gpu_texture::Component::Unorm16: return OIIO::TypeDesc::UINT16;
    case gpu_texture::Component::Float16: return OIIO::TypeDesc::HALF;
    case gpu_texture::Component::Float32: return OIIO::TypeDesc::FLOAT;
    case gpu_texture::Component::Srgb8: break; // DecodeTexels reads the codes
    }
    return OIIO::TypeDesc::UNKNOWN;
}

// `count` texels of a GPU copy as floats: OIIO's conversion, exactly as the
// .tx.exr holds them, and the decoded colours of sRGB codes.
void DecodeTexels(gpu_texture::Component component, uint8_t const* in, size_t count, int channels, float* out)
{
    if (component == gpu_texture::Component::Srgb8)
        gpu_texture::DecodeSrgb8(in, count, uint32_t(channels), out);
    else
        OIIO::convert_pixel_values(ComponentType(component), in, OIIO::TypeDesc::FLOAT, out, int(count) * channels);
}

// The storage of an image with a GPU copy. Integer texels keep their
// precision, sRGB codes in formats that decode them before filtering (half
// floats without srgbTextures: the device decodes them inexactly); half and
// float texels follow the rule the float .tx.exr path applies (8-bit when every
// value is k/255, half below 60000, else float); environments keep float. With
// sixteen (prism:materials:gpuTexturePrecision 16) the k/255 half and float
// copies with mip levels are stored at 16 bits: their filtered levels keep the
// values 8 bits would round to k/255. (Copies stored in 8 bits come at 16 bits
// from TextureService::gpuImage.) None for a component this device does not
// know: the image is read from its prepared file.
std::optional<Storage> ChooseStorage(gpu_texture::Header const& h, bool floatPrecision, bool unorm16Filterable,
                                     bool srgbTextures, bool sixteen)
{
    switch (h.component) {
    case gpu_texture::Component::Unorm8: return floatPrecision ? Storage::Float32 : Storage::Unorm8;
    case gpu_texture::Component::Srgb8:
        return floatPrecision ? Storage::Float32 : srgbTextures ? Storage::Srgb8 : Storage::Float16;
    case gpu_texture::Component::Unorm16:
        return floatPrecision ? Storage::Float32 : unorm16Filterable ? Storage::Unorm16 : Storage::Float16;
    case gpu_texture::Component::Float16: case gpu_texture::Component::Float32:
        if (floatPrecision) return Storage::Float32;
        if (h.flags & gpu_texture::kQuantized8) {
            if (sixteen && h.levelCount > 1) return unorm16Filterable ? Storage::Unorm16 : Storage::Float16;
            return Storage::Unorm8;
        }
        return h.peak < 60000.0f ? Storage::Float16 : Storage::Float32;
    }
    return std::nullopt;
}

// Stores the float texels of a whole image. The sRGB codes of a reduced image
// are dithered in linear light like the filtered levels of BuildMipChain: its
// texels are averages, which the nearest codes would show as bands.
void EncodeTexels(Storage storage, float const* pixels, int width, int height, int channels, int stored, bool reduced,
                  uint8_t* out)
{
    const int bytes = StorageBytes(storage);
    const bool dither = reduced && storage == Storage::Srgb8;
    tbb::parallel_for(tbb::blocked_range<size_t>(0, size_t(width) * height, size_t(1) << 14),
        [&](tbb::blocked_range<size_t> const& range) {
            for (size_t p = range.begin(); p != range.end(); ++p) {
                float const* in = pixels + p * channels;
                uint8_t* texel = out + p * stored * bytes;
                const float threshold = dither
                    ? gpu_texture::DitherThreshold(uint32_t(p % width), uint32_t(p / width), uint32_t(width), uint32_t(height))
                    : 0.0f;
                for (int c = 0; c < stored; ++c) {
                    if (dither && c < channels)
                        texel[c] = c < 3 ? gpu_texture::LinearToSrgb8Dithered(in[c], threshold)
                            : uint8_t(gpu_texture::RoundDithered(std::clamp(in[c], 0.0f, 1.0f) * 255.0f, threshold));
                    else
                        EncodeTexel(storage, c < channels ? in[c] : 0.0f, c, texel + c * bytes);
                }
            }
        });
}

// Whole images take their levels from the GPU copy's stored mip chain, the
// single reference every GPU path (streamed or not) samples; mips generated
// with blits depend on the level they start from.
// PRISM_GPU_TEXTURE_BLIT_MIPS=1 generates them with blits as before
// (diagnostics).
bool UsesStoredMips(gpu_texture::Header const& h)
{
    static const bool blits = [] {
        const char* value = std::getenv("PRISM_GPU_TEXTURE_BLIT_MIPS");
        return value && *value == '1';
    }();
    return !blits && h.levelCount == gpu_texture::FullChainLevels(h.width, h.height);
}

// Adds the levels of an image whose size is not a power of two to its staged
// level 0: a blit takes one bilinear sample per texel, which is the average
// (mip_filter.h) only where the level above has even sizes. Levels weighted by
// the alpha always need them, and so do 8-bit ones: a blit rounds, where the
// levels of the GPU copies are dithered.
void StageLevels(PreparedImage& image, Storage storage, int stored, bool alphaWeighted)
{
    const auto width = uint32_t(image.width), height = uint32_t(image.height);
    const bool blits = !alphaWeighted && StorageBytes(storage) > 1 && std::has_single_bit(width) &&
        std::has_single_bit(height);
    if (image.levels == 1 || blits) return;
    const auto component = storage == Storage::Unorm8 ? gpu_texture::Component::Unorm8
        : storage == Storage::Unorm16                 ? gpu_texture::Component::Unorm16
        : storage == Storage::Float16                 ? gpu_texture::Component::Float16
        : storage == Storage::Srgb8                   ? gpu_texture::Component::Srgb8
                                                      : gpu_texture::Component::Float32;
    const auto header = gpu_texture::MakeHeader(width, height, uint32_t(stored), component, 0, 0.0f, 0);
    const auto chain = gpu_texture::BuildMipChain(image.staging.data.get(), width, height, uint32_t(stored), component,
                                                  alphaWeighted);
    image.staging = Bytes(chain.size());
    std::memcpy(image.staging.data.get(), chain.data(), chain.size());
    for (uint32_t l = 0; l < image.levels; ++l) image.levelOffsets.push_back(VkDeviceSize(header.levels[l].offset));
}

// The top level of a texture as readPixels returns it, read straight from
// its prepared file. Reading whole images through the texture system's
// shared tile cache is several times slower, and much slower again for
// concurrent reads that do not fit in the cache.
bool ReadPreparedImage(prism::TextureResource const& resource, int channels, float* pixels, bool* srgbCodes)
{
    auto const& path = resource.preparedPath();
    if (path.empty()) return false;
    auto input = OIIO::ImageInput::open(Utf8(path));
    if (!input) {
        OIIO::geterror(); // clear it
        return false;
    }
    OIIO::ImageSpec const& spec = input->spec();
    if (spec.width != resource.width() || spec.height != resource.height() || spec.nchannels < channels ||
        spec.x != 0 || spec.y != 0 || spec.depth > 1) return false;
    const bool read = input->read_image(0, 0, 0, channels, OIIO::TypeDesc::FLOAT, pixels);
    if (!read) input->geterror();
    // Its colours are decoded sRGB codes, as its GPU copy would store them.
    *srgbCodes = read && channels >= 3 &&
        spec.get_int_attribute(gpu_texture::kComponentAttribute) == int(gpu_texture::Component::Srgb8);
    return read;
}

// The component of an image's GPU copy, from the attribute of its .tx.exr:
// what an upload without the copy stores is known before its texels are read.
gpu_texture::Component PreparedComponent(prism::TextureResource const& resource)
{
    auto const file = OIIO::ImageInput::open(Utf8(resource.preparedPath()));
    if (!file) OIIO::geterror(); // clear it
    return gpu_texture::Component(file ? file->spec().get_int_attribute(gpu_texture::kComponentAttribute) : 0);
}

// The coarsest level a plan may choose: at most this many texels on a side.
constexpr uint32_t kTailSize = 128;

} // namespace

VkFormat StorageFormat(Storage s, int stored)
{
    static const VkFormat formats[5][4] = {
        {VK_FORMAT_R8_UNORM, VK_FORMAT_R8G8_UNORM, VK_FORMAT_UNDEFINED, VK_FORMAT_R8G8B8A8_UNORM},
        {VK_FORMAT_R16_UNORM, VK_FORMAT_R16G16_UNORM, VK_FORMAT_UNDEFINED, VK_FORMAT_R16G16B16A16_UNORM},
        {VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_UNDEFINED, VK_FORMAT_R16G16B16A16_SFLOAT},
        {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_UNDEFINED, VK_FORMAT_R32G32B32A32_SFLOAT},
        // Srgb8 has three (padded) or four channels.
        {VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED, VK_FORMAT_R8G8B8A8_SRGB}};
    return formats[int(s)][stored - 1];
}

bool SameStorage(gpu_texture::Component c, Storage s)
{
    return (c == gpu_texture::Component::Unorm8 && s == Storage::Unorm8) ||
        (c == gpu_texture::Component::Unorm16 && s == Storage::Unorm16) ||
        (c == gpu_texture::Component::Srgb8 && s == Storage::Srgb8) ||
        (c == gpu_texture::Component::Float16 && s == Storage::Float16) ||
        (c == gpu_texture::Component::Float32 && s == Storage::Float32);
}

// PRISM_GPU_TEXTURE_COPIES=0 uploads from the float .tx.exr files instead.
bool GpuCopiesEnabled()
{
    const char* value = std::getenv("PRISM_GPU_TEXTURE_COPIES");
    return !value || std::string_view(value) != "0";
}

size_t ConvertedBytes(gpu_texture::Header const& h, Storage storage, uint32_t first, uint32_t count)
{
    const int stored = h.channels == 3 ? 4 : int(h.channels);
    size_t bytes = 0;
    for (uint32_t l = first; l < first + count; ++l)
        bytes += size_t(h.levels[l].width) * h.levels[l].height * stored * StorageBytes(storage);
    return bytes;
}

void ConvertLevels(gpu_texture::Header const& h, Storage storage, uint32_t first, uint32_t count, uint8_t const* raw,
                   uint8_t* out, std::vector<VkDeviceSize>* offsets)
{
    const int channels = int(h.channels), stored = channels == 3 ? 4 : channels;
    const int inBytes = int(gpu_texture::ComponentBytes(h.component)), outBytes = StorageBytes(storage);
    const bool same = SameStorage(h.component, storage);
    offsets->clear();
    size_t at = 0;
    for (uint32_t l = first; l < first + count; ++l) {
        const size_t texels = size_t(h.levels[l].width) * h.levels[l].height;
        uint8_t const* in = raw + (h.levels[l].offset - h.levels[first].offset);
        uint8_t* dst = out + at;
        offsets->push_back(VkDeviceSize(at));
        const size_t width = h.levels[l].width;
        const bool dither = !same && l > 0 && (storage == Storage::Unorm8 || storage == Storage::Unorm16);
        const float top = storage == Storage::Unorm8 ? 255.0f : 65535.0f;
        tbb::parallel_for(tbb::blocked_range<size_t>(0, texels, size_t(1) << 14),
            [&](tbb::blocked_range<size_t> const& range) {
                float values[4];
                for (size_t p = range.begin(); p != range.end(); ++p) {
                    uint8_t* texel = dst + p * stored * outBytes;
                    if (same) {
                        std::memcpy(texel, in + p * channels * inBytes, size_t(channels) * inBytes);
                        std::memset(texel + channels * outBytes, 0, size_t(stored - channels) * outBytes);
                        continue;
                    }
                    DecodeTexels(h.component, in + p * channels * inBytes, 1, channels, values);
                    if (dither) {
                        // The filtered levels of k/255 float copies, rounded as BuildMipChain rounds.
                        const float threshold = gpu_texture::DitherThreshold(
                            uint32_t(p % width), uint32_t(p / width), h.levels[l].width, h.levels[l].height);
                        for (int c = 0; c < stored; ++c) {
                            const float v = c < channels ? std::clamp(values[c], 0.0f, 1.0f) * top : 0.0f;
                            const float k = gpu_texture::RoundDithered(v, threshold);
                            if (outBytes == 1) {
                                texel[c] = uint8_t(k);
                            } else {
                                const uint16_t u = uint16_t(k);
                                std::memcpy(texel + c * 2, &u, 2);
                            }
                        }
                        continue;
                    }
                    for (int c = 0; c < stored; ++c)
                        EncodeTexel(storage, c < channels ? values[c] : 0.0f, c, texel + c * outBytes);
                }
            });
        at += texels * stored * outBytes;
    }
}

void VulkanDevice::Impl::earlyPrepared(std::shared_ptr<const prism::TextureResource> const& resource)
{
    std::string path = Utf8(resource->gpuCopyPath());
    {
        std::lock_guard lock(earlyMutex);
        if (earlyStop || earlyPaused || residentPaths.contains(path) || !earlySeen.insert(path).second) return;
        earlyQueue.push_back(resource);
        if (!earlyWorker.joinable()) earlyWorker = std::thread([this] { earlyLoop(); });
    }
    earlyChanged.notify_all();
}

void VulkanDevice::Impl::earlyLoop()
{
    prism::progress::Bind progressBinding(progressModel);
    prism::logging::Bind logBinding(logger);
    for (;;) {
        std::shared_ptr<const prism::TextureResource> resource;
        {
            std::unique_lock lock(earlyMutex);
            earlyChanged.wait(lock, [&] { return earlyStop || (!earlyPaused && !earlyQueue.empty()); });
            if (earlyStop) return;
            resource = std::move(earlyQueue.front());
            earlyQueue.pop_front();
            earlyBusy = true;
        }
        const auto start = Clock::now();
        bool uploaded = false;
        {
            // The exit of a host waits for an upload, and none begins after it (core/exit_guard.h).
            const exit_guard::Work work(exit_guard::Hosted());
            progress::Scope phase(Phase::Upload);
            try {
                uploaded = !exit_guard::HostExiting() && earlyUpload(*resource);
            } catch (std::exception const& e) {
                if (gpu::GpuVerbose()) std::cerr << "PrismRT Vulkan: early image upload failed: " << e.what() << '\n';
            }
        }
        {
            std::lock_guard lock(earlyMutex);
            earlyBusy = false;
            earlySeconds += SecondsSince(start);
            if (uploaded) ++earlyUploaded;
            else ++earlySkipped;
        }
        earlyChanged.notify_all();
    }
}

bool VulkanDevice::Impl::earlyUpload(prism::TextureResource const& resource)
{
    auto const& service = textures;
    GpuCopy copy;
    std::string reason;
    copy.path = service->gpuImage(resource, initialTexturePrecision, &reason);
    gpu_texture::Header& h = copy.header;
    if (copy.path.empty() || !gpu_texture::Read(copy.path, &h, nullptr, &reason) ||
        int(h.width) != resource.width() || int(h.height) != resource.height() ||
        int(h.channels) != std::clamp(resource.channels(), 1, 4))
        return false;
    // An image that the size limit reduces, or may reduce, is uploaded with the scene.
    {
        std::optional<int> noted;
        if (varyingEmitters)
            if (auto const settings = varyingEmitters->Current().settings) noted = settings->textureSizeLimit;
        std::lock_guard lock(earlyMutex);
        if (!gpu::WholeForEarlyUpload(int(h.width), int(h.height), noted, earlyRenderedSizeLimit)) return false;
    }
    // Scene images other than environments: those keep float storage and are
    // uploaded with the scene.
    const auto storage = ChooseStorage(h, false, unorm16Filterable, srgbTextures, initialTexturePrecision == 16);
    if (!storage) return false;
    copy.storage = *storage;
    const int channels = int(h.channels);
    const uint64_t estimate = gpu::ImageBytes({int(h.width), int(h.height), channels == 3 ? 4 : channels,
                                               StorageBytes(copy.storage), false}, 0);
    {
        // An image the budget already reduces among the images seen so far
        // stays reduced once the scene is complete (its share only shrinks):
        // the scene uploads it.
        std::lock_guard lock(earlyMutex);
        earlyFootprints.push_back({int(h.width), int(h.height), channels == 3 ? 4 : channels,
                                   StorageBytes(copy.storage), false});
        if (gpu::FitImages(earlyFootprints, earlyBudget).back() > 0) return false;
        if (earlyBytes + estimate > earlyBudget) return false;
        earlyBytes += estimate;
    }
    if (UsesStoredMips(h)) {
        // The copy's own mip chain, as every GPU path uses it.
        std::vector<Image> images;
        std::string reason;
        const bool ok = createStoredImages({{&copy, 0}}, earlyPool, earlyFence, &images, nullptr, &reason);
        std::lock_guard lock(earlyMutex);
        if (!ok) {
            earlyBytes -= estimate;
            return false;
        }
        earlyImages[Utf8(copy.path)] = {images[0], copy.storage};
        return true;
    }
    PreparedImage prepared;
    uint64_t readTime = 0, convertTime = 0;
    Buffer staging;
    Image image;
    bool ok = prepareImageFromCopy(copy, 0, prepared, &readTime, &convertTime) &&
        createBuffer(prepared.staging.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging);
    if (ok) {
        std::memcpy(staging.mapped, prepared.staging.data.get(), prepared.staging.size);
        Bytes().swap(prepared.staging);
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = earlyPool;
        info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        info.commandBufferCount = 1;
        VkCommandBuffer commands = VK_NULL_HANDLE;
        ok = vkAllocateCommandBuffers(device, &info, &commands) == VK_SUCCESS;
        if (ok) {
            VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(commands, &begin);
            const bool recorded = recordImage(commands, prepared, staging, &image);
            vkEndCommandBuffer(commands);
            VkResult result = VK_ERROR_UNKNOWN;
            if (recorded && !unusable(nullptr)) {
                VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
                submitInfo.commandBufferCount = 1;
                submitInfo.pCommandBuffers = &commands;
                vkResetFences(device, 1, &earlyFence);
                {
                    std::lock_guard lock(queueMutex);
                    result = noteResult(vkQueueSubmit(queue, 1, &submitInfo, earlyFence));
                }
                if (result == VK_SUCCESS) result = waitFence(earlyFence);
            }
            // A copy the GPU may still run keeps its command buffer and staging.
            if (result == VK_TIMEOUT) staging = {};
            else vkFreeCommandBuffers(device, earlyPool, 1, &commands);
            ok = recorded && result == VK_SUCCESS;
        }
    }
    destroyBuffer(staging);
    std::lock_guard lock(earlyMutex);
    if (!ok) {
        if (!hung.load()) destroyImage(image);
        earlyBytes -= estimate;
        return false;
    }
    if (prism::load_profile::Enabled())
        prism::load_profile::Mark("vulkan.image_early",
            std::format("name={} size={}x{} format={} read_ms={:.1f} convert_ms={:.1f}",
                        Utf8(resource.sourcePath().filename()), prepared.width, prepared.height,
                        int(prepared.format), readTime / 1e6, convertTime / 1e6));
    earlyImages[Utf8(copy.path)] = {image, copy.storage};
    return true;
}

void VulkanDevice::Impl::pauseEarly()
{
    std::unique_lock lock(earlyMutex);
    earlyPaused = true;
    earlySkipped += uint32_t(earlyQueue.size());
    earlyQueue.clear();
    earlyChanged.wait(lock, [&] { return !earlyBusy; });
}

void VulkanDevice::Impl::resumeEarly()
{
    {
        std::lock_guard lock(earlyMutex);
        earlyPaused = false;
        earlySeen.clear();
        earlyFootprints.clear();
        earlyRenderedSizeLimit = sceneTextureSizeLimit;
        earlyUploaded = earlySkipped = 0;
        earlySeconds = 0.0;
    }
    earlyChanged.notify_all();
}

// Creates the image of `prepared`, recording its upload and mipmaps.
void VulkanDevice::Impl::finishImage(PreparedImage& out, int width, int height) const
{
    VkFormatProperties formatProperties;
    vkGetPhysicalDeviceFormatProperties(physical, out.format, &formatProperties);
    const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    const bool mipmapped = (formatProperties.optimalTilingFeatures & blit) == blit;
    out.levels = mipmapped ? 1u + uint32_t(std::floor(std::log2(double(std::max(width, height))))) : 1u;
    out.width = width;
    out.height = height;
}

// From the GPU copy: read, then pad RGB to RGBA, reduce or convert as the
// storage needs (usually nothing: the texels are uploaded as stored).
bool VulkanDevice::Impl::prepareImageFromCopy(GpuCopy const& copy, int shift, PreparedImage& out,
                                              uint64_t* readNanoseconds, uint64_t* convertNanoseconds) const
{
    auto nanosecondsSince = [](Clock::time_point start) {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    };
    gpu_texture::Header const& h = copy.header;
    const int channels = int(h.channels), stored = channels == 3 ? 4 : channels;
    const auto readStart = Clock::now();
    // Level 0 only: the image's mips are generated with blits (recordImage).
    Bytes payload(size_t(h.levels[0].bytes));
    std::string reason;
    if (!gpu_texture::ReadLevels(copy.path, h, 0, 1, payload.data.get(), &reason)) {
        std::cerr << std::format("PrismRT Vulkan: cannot read {}: {}; decoding its prepared file\n",
                                 Utf8(copy.path.filename()), reason);
        return false;
    }
    *readNanoseconds = nanosecondsSince(readStart);
    const auto convertStart = Clock::now();
    int width = int(h.width), height = int(h.height);
    const Storage storage = copy.storage;
    const int outBytes = StorageBytes(storage);
    const size_t texels = size_t(width) * height;
    const bool asStored = shift == 0 && SameStorage(h.component, storage);
    if (asStored && stored == channels) {
        out.staging = std::move(payload);
    } else if (asStored) {
        // Pad RGB to RGBA; the fourth component reads as zero.
        const int cb = outBytes;
        out.staging = Bytes(texels * stored * cb);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, texels, size_t(1) << 14),
            [&](tbb::blocked_range<size_t> const& range) {
                for (size_t p = range.begin(); p != range.end(); ++p) {
                    uint8_t* dst = out.staging.data.get() + p * stored * cb;
                    std::memcpy(dst, payload.data.get() + p * channels * cb, size_t(channels) * cb);
                    std::memset(dst + channels * cb, 0, size_t(stored - channels) * cb);
                }
            });
    } else {
        // Through float, as the .tx.exr holds it.
        std::vector<float> pixels(texels * channels);
        const size_t texelBytes = size_t(channels) * gpu_texture::ComponentBytes(h.component);
        constexpr size_t chunk = size_t(1) << 16;
        tbb::parallel_for(size_t(0), (texels + chunk - 1) / chunk, [&](size_t c) {
            const size_t begin = c * chunk, count = std::min(chunk, texels - begin);
            DecodeTexels(h.component, payload.data.get() + begin * texelBytes, count, channels,
                         pixels.data() + begin * channels);
        });
        Bytes().swap(payload);
        gpu::Downsample(pixels, width, height, channels, shift);
        const size_t reducedTexels = size_t(width) * height;
        out.staging = Bytes(reducedTexels * stored * outBytes);
        EncodeTexels(storage, pixels.data(), width, height, channels, stored, shift > 0, out.staging.data.get());
    }
    out.format = StorageFormat(storage, stored);
    out.fromCopy = true;
    finishImage(out, width, height);
    *convertNanoseconds = nanosecondsSince(convertStart);
    return true;
}

bool VulkanDevice::Impl::recordImage(VkCommandBuffer commands, PreparedImage const& prepared, Buffer const& staging,
                                     Image* image)
{
    VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = prepared.format;
    imageInfo.extent = {uint32_t(prepared.width), uint32_t(prepared.height), 1};
    imageInfo.mipLevels = prepared.levels;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (vkCreateImage(device, &imageInfo, nullptr, &image->image) != VK_SUCCESS) return false;
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(device, image->image, &requirements);
    VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocation.allocationSize = requirements.size;
    allocation.memoryTypeIndex = memoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocateMemory(allocation, &image->memory) != VK_SUCCESS) {
        vkDestroyImage(device, image->image, nullptr);
        image->image = VK_NULL_HANDLE;
        return false;
    }
    vkBindImageMemory(device, image->image, image->memory, 0);
    image->bytes = requirements.size;
    const uint32_t levels = prepared.levels;
    auto barrier = [&](uint32_t level, uint32_t count, VkImageLayout from, VkImageLayout to,
                       VkAccessFlags src, VkAccessFlags dst, VkPipelineStageFlags srcStage,
                       VkPipelineStageFlags dstStage) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.oldLayout = from;
        b.newLayout = to;
        b.srcAccessMask = src;
        b.dstAccessMask = dst;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image->image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1};
        vkCmdPipelineBarrier(commands, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    barrier(0, levels, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const bool staged = !prepared.levelOffsets.empty();
    std::vector<VkBufferImageCopy> regions(staged ? levels : 1);
    for (uint32_t level = 0; level < regions.size(); ++level) {
        if (staged) regions[level].bufferOffset = prepared.levelOffsets[level];
        regions[level].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        regions[level].imageExtent = {uint32_t(std::max(1, prepared.width >> level)),
                                      uint32_t(std::max(1, prepared.height >> level)), 1};
    }
    vkCmdCopyBufferToImage(commands, staging.buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           uint32_t(regions.size()), regions.data());
    int w = prepared.width, h = prepared.height;
    for (uint32_t level = 1; !staged && level < levels; ++level) {
        barrier(level - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkImageBlit region{};
        region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1};
        region.srcOffsets[1] = {w, h, 1};
        w = std::max(1, w / 2);
        h = std::max(1, h / 2);
        region.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        region.dstOffsets[1] = {w, h, 1};
        vkCmdBlitImage(commands, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image->image,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region, VK_FILTER_LINEAR);
        barrier(level - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    barrier(staged ? 0 : levels - 1, staged ? levels : 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    viewInfo.image = image->image;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = prepared.format;
    // Absent channels read as zero (Metal semantics for R/RG formats).
    viewInfo.components = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};
    viewInfo.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1};
    return vkCreateImageView(device, &viewInfo, nullptr, &image->view) == VK_SUCCESS;
}

void VulkanDevice::Impl::destroyImage(Image& image)
{
    if (image.view) vkDestroyImageView(device, image.view, nullptr);
    if (image.image) vkDestroyImage(device, image.image, nullptr);
    freeMemory(image.memory);
    image = {};
}

bool VulkanDevice::Impl::uploadImages(SceneManager& scene, bool* changed, std::string* error)
{
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    const uint64_t deviceLocal = memory.memoryHeaps[vulkan::LargestDeviceLocalHeap(memory)].size;
    bool again = false;
    auto load = [&](uint64_t budget, uint64_t* planned) {
        allocations.setFailed(0);
        if (loadImages(scene, budget, planned, again, changed, error)) return gpu::TextureLoad::Done;
        return allocations.failed() && !cancelled.load() && !unusable(nullptr) ? gpu::TextureLoad::NoMemory
                                                                                : gpu::TextureLoad::Failed;
    };
    auto retrying = [&](uint64_t budget) {
        std::cerr << "PrismRT Vulkan: out of GPU memory for the textures; loading them again within "
                  << gpu::MemorySize(budget) << '\n';
        if (error) error->clear();
        again = true;
    };
    return textureLimit.run(&scene, scene.state, gpu::TextureBudget(deviceLocal, sceneTextureBudgetMiB), load,
                            retrying) == gpu::TextureLoad::Done;
}

bool VulkanDevice::Impl::loadImages(SceneManager& scene, uint64_t textureBudget, uint64_t* planned, bool again,
                                    bool* changed, std::string* error)
{
    GpuSceneData const& d = *data;
    if (!checkImageLimit(true, error)) return false;
    std::vector<GpuImage> info(d.images.size());
    auto const& service = textures;
    std::vector<bool> isEnvironment(d.images.size(), false);
    for (auto const& environment : d.environments)
        if (environment.info.y < d.images.size()) isEnvironment[environment.info.y] = true;
    // UNORM16 storage needs sampling, linear filtering and blits (for mips).
    auto filterable = [&](VkFormat format) {
        VkFormatProperties properties;
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT |
            VK_FORMAT_FEATURE_BLIT_DST_BIT;
        return (properties.optimalTilingFeatures & needed) == needed;
    };
    const bool unorm16Filterable = filterable(VK_FORMAT_R16_UNORM) && filterable(VK_FORMAT_R16G16_UNORM) &&
        filterable(VK_FORMAT_R16G16B16A16_UNORM);
    // Each image's GPU-ready copy (gpu_file.h), when it has one: the
    // texels at the source's precision, uploaded without decoding the float
    // .tx.exr. Images without one take the .tx.exr path below.
    std::vector<GpuCopy> copies(d.images.size());
    const auto uploadStart = Clock::now();
    const auto copiesStart = Clock::now();
    if (GpuCopiesEnabled()) {
        tbb::parallel_for(size_t(0), d.images.size(), [&](size_t i) {
            auto const& resource = *d.images[i];
            std::string reason;
            GpuCopy& copy = copies[i];
            copy.path = service->gpuImage(resource, sceneTexturePrecision, &reason);
            gpu_texture::Header& h = copy.header;
            copy.valid = !copy.path.empty() && gpu_texture::Read(copy.path, &h, nullptr, &reason) &&
                int(h.width) == resource.width() && int(h.height) == resource.height() &&
                int(h.channels) == std::clamp(resource.channels(), 1, 4);
            if (copy.valid) {
                const auto storage =
                    ChooseStorage(h, isEnvironment[i], unorm16Filterable, srgbTextures, sceneTexturePrecision == 16);
                copy.valid = storage.has_value();
                if (storage) copy.storage = *storage;
                else reason = "unknown component type";
            }
            if (copy.valid) return;
            if (gpu::GpuVerbose())
                std::cerr << std::format("PrismRT Vulkan: no GPU copy of {} ({}); decoding its prepared file\n",
                                         Utf8(resource.sourcePath().filename()), reason);
        });
    }
    const double copiesSeconds = SecondsSince(copiesStart);
    // The images on the device already, at the storage this scene asks for.
    auto cached = [&](size_t i) -> CachedImage* {
        auto found = imageCache.find(d.images[i].get());
        if (found == imageCache.end() || found->second.resource.expired() ||
            found->second.floatPrecision != isEnvironment[i] || found->second.precision != sceneTexturePrecision)
            return nullptr;
        return &found->second;
    };
    // The finest level each image loads (texture_plan_scene.h): whole images when
    // all fit, else what the view needs, or halved ones. Environments keep theirs.
    gpu::DeviceImages stored;
    stored.pinned = isEnvironment;
    std::erase_if(preparedComponents, [](auto const& known) { return known.second.first.expired(); });
    // The bytes of a component of an image without a GPU copy.
    auto uncopiedBytes = [&](size_t i, int channels) {
        if (isEnvironment[i]) return 4;
        auto known = preparedComponents.find(d.images[i].get());
        if (known == preparedComponents.end())
            known = preparedComponents.emplace(d.images[i].get(), std::pair{std::weak_ptr(d.images[i]),
                                                                            PreparedComponent(*d.images[i])}).first;
        const auto component = known->second.second;
        const bool codes = component == gpu_texture::Component::Unorm8 ||
            (component == gpu_texture::Component::Srgb8 && srgbTextures && channels >= 3);
        return codes && sceneTexturePrecision != 16 ? 1 : 2;
    };
    const std::vector<int> finest = gpu::FinestImageLevels(d, sceneTextureSizeLimit);
    stored.limit.assign(finest.begin(), finest.end());
    for (size_t i = 0; i < d.images.size(); ++i) {
        const int channels = std::clamp(d.images[i]->channels(), 1, 4);
        const int componentBytes = copies[i].valid ? StorageBytes(copies[i].storage)
            : uncopiedBytes(i, channels);
        const uint32_t width = uint32_t(d.images[i]->width()), height = uint32_t(d.images[i]->height());
        const uint32_t levels = gpu_texture::FullChainLevels(width, height);
        stored.stored.push_back({width, height, levels, uint32_t((channels == 3 ? 4 : channels) * componentBytes),
                                 gpu::TailLevel(width, height, levels, kTailSize)});
        CachedImage const* held = cached(i);
        stored.loaded.push_back(held ? uint32_t(held->shift) : gpu::kNoRequest);
    }
    const auto planStart = Clock::now();
    const gpu::SceneTextureLevels levels =
        gpu::ChooseTextureLevels(scene, d.images, stored, viewCamera ? &*viewCamera : nullptr, textureBudget,
                                 &scenePlan);
    const double planSeconds = SecondsSince(planStart);
    viewChosen = true;
    viewPlanned = levels.planned;
    *planned = levels.bytes;
    {
        std::lock_guard lock(textureStatsMutex);
        textureStats.active = levels.planned;
        textureStats.budgetBytes = textureBudget;
        textureStats.residentBytes = levels.bytes;
        textureStats.images = textureStats.requested = levels.planned ? uint32_t(d.images.size()) : 0u;
        textureStats.belowRequested = levels.belowNeed;
    }
    if (levels.planned && (gpu::GpuVerbose() || prism::load_profile::Enabled())) {
        const std::string summary = std::format(
            "planned the levels of {} images for the view in {:.3f} s: {:.1f} MiB of a budget of {:.0f} MiB, {} coarser "
            "than the view needs", d.images.size(), planSeconds, double(levels.bytes) / 1048576.0,
            double(textureBudget) / 1048576.0, levels.belowNeed);
        if (gpu::GpuVerbose()) std::cerr << "PrismRT Vulkan: " << summary << '\n';
        prism::load_profile::Mark("vulkan.texture_plan", summary);
    }
    if (changed) {
        // A prepared scene for another view: nothing to load when every image
        // is there at its level, unless a load before this one failed after them.
        *changed = again || levels.finest != stored.loaded;
        if (!*changed) return true;
    }
    imageViews.assign(d.images.size(), VK_NULL_HANDLE);
    std::vector<int> shift(levels.finest.begin(), levels.finest.end());
    const size_t reduced = levels.planned ? levels.belowNeed : levels.halved;
    if (reduced && reduced != reportedReducedImages) {
        std::cerr << "PrismRT Vulkan: " << reduced << " of " << d.images.size()
                  << (levels.planned ? " images loaded coarser than the view needs" : " images uploaded at reduced resolution")
                  << " to fit GPU memory (prism:materials:gpuTextureBudgetMiB)\n";
    }
    reportedReducedImages = reduced;
    // Images uploaded while the scene loaded: those this scene uses with the
    // storage and full resolution it chose are taken, the others freed (the
    // uploads stop meanwhile and continue for later scenes).
    pauseEarly();
    uint32_t claimed = 0, earlyUploadedNow = 0, earlySkippedNow = 0;
    double earlySecondsNow = 0.0;
    struct EarlyResume {
        Impl& impl;
        ~EarlyResume() { impl.resumeEarly(); }
    } earlyResume{*this};
    struct EarlyEnd {
        Impl& impl;
        std::vector<GpuCopy> const& copies;
        ~EarlyEnd()
        {
            std::lock_guard lock(impl.earlyMutex);
            for (auto& [path, early] : impl.earlyImages) impl.destroyImage(early.image);
            impl.earlyImages.clear();
            impl.earlyBytes = 0;
            impl.residentPaths.clear();
            for (auto const& copy : copies)
                if (copy.valid) impl.residentPaths.insert(Utf8(copy.path));
        }
    } earlyEnd{*this, copies};
    {
        std::lock_guard lock(earlyMutex);
        earlyUploadedNow = earlyUploaded;
        earlySkippedNow = earlySkipped;
        earlySecondsNow = earlySeconds;
    }
    for (auto it = imageCache.begin(); it != imageCache.end();) {
        if (!it->second.resource.expired()) { ++it; continue; }
        destroyImage(it->second.image);
        it = imageCache.erase(it);
    }
    // Before image i is loaded (nothing in flight uses it).
    auto release = [&](size_t i) {
        imageViews[i] = VK_NULL_HANDLE;
        auto found = imageCache.find(d.images[i].get());
        if (found == imageCache.end()) return;
        destroyImage(found->second.image);
        imageCache.erase(found);
    };
    // An image on the device at another level keeps it until its own replacement is
    // loaded, so that the device can render whenever a stop ends the load.
    std::vector<size_t> missing;
    for (size_t i = 0; i < d.images.size(); ++i) {
        auto const& resource = d.images[i];
        if (CachedImage const* held = cached(i)) {
            imageViews[i] = held->image.view;
            if (held->shift == shift[i]) continue;
        } else {
            release(i);
        }
        if (shift[i] == 0 && copies[i].valid && !isEnvironment[i]) {
            std::lock_guard lock(earlyMutex);
            auto early = earlyImages.find(Utf8(copies[i].path));
            if (early != earlyImages.end() && early->second.storage == copies[i].storage) {
                release(i);
                imageCache[resource.get()] = {resource, early->second.image, false, 0};
                imageCache[resource.get()].precision = sceneTexturePrecision;
                imageViews[i] = early->second.image.view;
                earlyImages.erase(early);
                ++claimed;
                continue;
            }
        }
        missing.push_back(i);
    }
    // Whole images with a stored mip chain upload its levels from `shift`
    // on (the reduced resolution is then a stored level too).
    std::vector<size_t> storedMissing;
    {
        std::vector<size_t> rest;
        for (size_t i : missing)
            (copies[i].valid && UsesStoredMips(copies[i].header) ? storedMissing : rest).push_back(i);
        missing.swap(rest);
    }
    // Images that get smaller come first, then the others, new ones among them: no
    // more memory is held meanwhile than before or after.
    auto takeOthers = [&](std::vector<size_t>& images) {
        const auto first = std::stable_partition(images.begin(), images.end(), [&](size_t i) {
            CachedImage const* held = cached(i);
            return held && held->shift < shift[i];
        });
        std::vector<size_t> result(first, images.end());
        images.erase(first, images.end());
        return result;
    };
    std::vector<size_t> missingLater = takeOthers(missing), storedLater = takeOthers(storedMissing);
    const size_t loads = missing.size() + missingLater.size() + storedMissing.size() + storedLater.size();
    size_t loaded = 0;
    // Before each batch: once a stop is asked for, only images the device does not
    // hold at all are still loaded.
    viewStopped = false;
    auto heedStop = [&](std::vector<size_t>& images, size_t first) {
        if (!viewStop || !viewStop()) return;
        const auto kept = std::remove_if(images.begin() + ptrdiff_t(first), images.end(),
                                         [&](size_t i) { return cached(i) != nullptr; });
        viewStopped = viewStopped || kept != images.end();
        images.erase(kept, images.end());
    };
    // The calling thread's model, also for the image workers.
    prism::Progress* const uploadProgress = prism::Progress::Current();
    progress::SetTotal(Phase::Upload, loads);
    progress::Detail(Phase::Upload, loads == 0 ? "images (cached)" : "images");

    using Prepared = PreparedImage;
    std::atomic<uint64_t> readNanoseconds{0}, convertNanoseconds{0}, stagedBytes{0}, copiedImages{0};
    auto nanosecondsSince = [](Clock::time_point start) {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
    };
    auto finish = [&](Prepared& out, int width, int height) { finishImage(out, width, height); };
    auto profileImage = [&](prism::TextureResource const& resource, Prepared const& out, int channels, int s,
                            uint64_t readTime, uint64_t convertTime) {
        readNanoseconds += readTime;
        convertNanoseconds += convertTime;
        stagedBytes += out.staging.size;
        if (prism::load_profile::Enabled())
            prism::load_profile::Mark("vulkan.image",
                std::format("name={} size={}x{} channels={} shift={} format={} bytes={} read_ms={:.1f} "
                            "convert_ms={:.1f} source={}",
                            Utf8(resource.sourcePath().filename()), out.width, out.height, channels, s,
                            int(out.format), out.staging.size, readTime / 1e6, convertTime / 1e6,
                            out.fromCopy ? "gpu" : "tx"));
    };
    // From the GPU copy: read, then pad RGB to RGBA, reduce or convert as the
    // storage needs (usually nothing: the texels are uploaded as stored).
    auto prepareFromCopy = [&](size_t i, Prepared& out) {
        uint64_t readTime = 0, convertTime = 0;
        if (!prepareImageFromCopy(copies[i], shift[i], out, &readTime, &convertTime)) return false;
        ++copiedImages;
        profileImage(*d.images[i], out, int(copies[i].header.channels), shift[i], readTime, convertTime);
        return true;
    };
    auto prepare = [&](size_t i, Prepared& out) {
        if (copies[i].valid && prepareFromCopy(i, out)) {
            if (uploadProgress) uploadProgress->Add(Phase::Upload);
            return;
        }
        auto const& resource = d.images[i];
        const bool floatPrecision = isEnvironment[i];
        int width = resource->width(), height = resource->height();
        const int channels = std::clamp(resource->channels(), 1, 4);
        const auto readStart = Clock::now();
        std::vector<float> pixels(size_t(width) * height * channels);
        bool srgbCodes = false;
        if (!ReadPreparedImage(*resource, channels, pixels.data(), &srgbCodes) &&
            !service->readPixels(*resource, 0, 0, width, height, 0, channels, pixels.data()))
            std::fill(pixels.begin(), pixels.end(), 0.0f);
        const uint64_t readTime = nanosecondsSince(readStart);
        const auto convertStart = Clock::now();
        gpu::Downsample(pixels, width, height, channels, shift[i], resource->alphaWeighted());
        struct Scan {
            bool quantized;
            float peak;
        };
        const Scan scan = tbb::parallel_reduce(
            tbb::blocked_range<size_t>(0, pixels.size(), size_t(1) << 16), Scan{!floatPrecision, 0.0f},
            [&](tbb::blocked_range<size_t> const& range, Scan scan) {
                for (size_t p = range.begin(); p != range.end(); ++p) {
                    const float v = pixels[p];
                    if (scan.quantized) {
                        const float k = v * 255.0f;
                        if (!(v >= 0.0f && v <= 1.0f) || std::abs(k - std::round(k)) > 1e-3f) scan.quantized = false;
                    }
                    if (std::isfinite(v)) scan.peak = std::max(scan.peak, std::abs(v));
                }
                return scan;
            },
            [](Scan a, Scan b) { return Scan{a.quantized && b.quantized, std::max(a.peak, b.peak)}; });
        // As ChooseStorage: k/255 images at 8 bits, or at 16 with
        // prism:materials:gpuTexturePrecision 16 (their blitted levels keep the
        // values 8 bits round to k/255); decoded sRGB codes as codes, at 16 as
        // half floats.
        const bool sixteenBits = scan.quantized && sceneTexturePrecision == 16 && std::max(width, height) > 1;
        const Storage storage = srgbCodes && !floatPrecision
            ? (sceneTexturePrecision == 16 || !srgbTextures ? Storage::Float16 : Storage::Srgb8)
            : sixteenBits ? (unorm16Filterable ? Storage::Unorm16 : Storage::Float16)
            : scan.quantized ? Storage::Unorm8
            : (!floatPrecision && scan.peak < 60000.0f) ? Storage::Float16 : Storage::Float32;
        const int stored = channels == 3 ? 4 : channels;
        const int componentBytes = StorageBytes(storage);
        out.format = StorageFormat(storage, stored);
        finish(out, width, height);
        out.staging = Bytes(size_t(width) * height * stored * componentBytes);
        EncodeTexels(storage, pixels.data(), width, height, channels, stored, shift[i] > 0, out.staging.data.get());
        StageLevels(out, storage, stored, resource->alphaWeighted());
        profileImage(*resource, out, channels, shift[i], readTime, nanosecondsSince(convertStart));
        if (uploadProgress) uploadProgress->Add(Phase::Upload);
    };

    auto record = [&](VkCommandBuffer commands, Prepared const& prepared, Buffer const& staging, Image* image) {
        return recordImage(commands, prepared, staging, image);
    };
    auto destroyImage = [&](Image& image) { this->destroyImage(image); };

    // Images are prepared in parallel, in batches that bound the host
    // memory, and each batch is uploaded with one submission.
    constexpr uint64_t batchBytes = uint64_t(2) << 30;
    uint64_t prepareNanoseconds = 0, submitNanoseconds = 0;
    auto loadDecoded = [&](std::vector<size_t>& missing) {
        for (size_t first = 0; first < missing.size();) {
            heedStop(missing, first);
            if (first == missing.size()) break;
            size_t last = first;
            uint64_t bytes = 0;
            while (last < missing.size()) {
                auto const& resource = d.images[missing[last]];
                // The float texels and the converted copy (at most as large).
                const uint64_t imageBytes = uint64_t(resource->width()) * uint64_t(resource->height()) *
                    uint64_t(std::clamp(resource->channels(), 1, 4)) * 8;
                if (last > first && bytes + imageBytes > batchBytes) break;
                bytes += imageBytes;
                ++last;
            }
            std::vector<Prepared> prepared(last - first);
            const auto batchStart = Clock::now();
            tbb::parallel_for(first, last, [&](size_t m) { prepare(missing[m], prepared[m - first]); });
            prepareNanoseconds += nanosecondsSince(batchStart);
            const auto submitStart = Clock::now();
            std::vector<Buffer> staging(prepared.size());
            std::vector<Image> images(prepared.size());
            for (size_t m = first; m < last; ++m) release(missing[m]);
            VkCommandBuffer commands = beginCommands();
            bool recorded = true;
            for (size_t k = 0; k < prepared.size() && recorded; ++k) {
                if (!createBuffer(prepared[k].staging.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &staging[k])) {
                    if (error) *error = "cannot allocate an image staging buffer";
                    recorded = false;
                    break;
                }
                std::memcpy(staging[k].mapped, prepared[k].staging.data.get(), prepared[k].staging.size);
                Bytes().swap(prepared[k].staging);
                if (!record(commands, prepared[k], staging[k], &images[k])) {
                    if (error) *error = "cannot allocate an image";
                    recorded = false;
                }
            }
            const bool submitted = submit(commands, recorded ? error : nullptr) && recorded;
            submitNanoseconds += nanosecondsSince(submitStart);
            for (auto& buffer : staging) destroyBuffer(buffer);
            if (!submitted) {
                for (auto& image : images) destroyImage(image);
                return false;
            }
            for (size_t k = 0; k < prepared.size(); ++k) {
                const size_t i = missing[first + k];
                imageCache[d.images[i].get()] = {d.images[i], images[k], bool(isEnvironment[i]), shift[i]};
                imageCache[d.images[i].get()].precision = sceneTexturePrecision;
                imageViews[i] = images[k].view;
                ++loaded;
            }
            first = last;
        }
        return true;
    };
    auto loadStored = [&](std::vector<size_t>& storedMissing) {
        for (size_t first = 0; first < storedMissing.size();) {
            heedStop(storedMissing, first);
            if (first == storedMissing.size()) break;
            std::vector<LevelJob> jobs;
            uint64_t bytes = 0;
            size_t last = first;
            while (last < storedMissing.size() && (last == first || bytes < UploadBatchBytes())) {
                const size_t i = storedMissing[last++];
                jobs.push_back({&copies[i], uint32_t(shift[i])});
                bytes += gpu_texture::LevelRangeBytes(copies[i].header, uint32_t(shift[i]),
                                                      copies[i].header.levelCount - uint32_t(shift[i]));
            }
            for (size_t m = first; m < last; ++m) release(storedMissing[m]);
            std::vector<Image> images;
            uint64_t staged = 0;
            if (!createStoredImages(jobs, commandPool, fence, &images, &staged, error)) return false;
            stagedBytes += staged;
            copiedImages += images.size();
            for (size_t k = 0; k < images.size(); ++k) {
                const size_t i = storedMissing[first + k];
                CachedImage cached{d.images[i], images[k], bool(isEnvironment[i]), shift[i]};
                cached.storage = copies[i].storage;
                cached.precision = sceneTexturePrecision;
                imageCache[d.images[i].get()] = cached;
                imageViews[i] = images[k].view;
                if (uploadProgress) uploadProgress->Add(Phase::Upload);
                ++loaded;
            }
            first = last;
        }
        return true;
    };
    if (!loadDecoded(missing) || !loadStored(storedMissing) || !loadDecoded(missingLater) || !loadStored(storedLater))
        return false;
    for (size_t i = 0; i < d.images.size(); ++i) {
        const uint32_t width = uint32_t(d.images[i]->width()), height = uint32_t(d.images[i]->height());
        info[i].info = {width, height, uint32_t(d.images[i]->channels()),
                        gpu::LoadedSize(width, height, uint32_t(cached(i)->shift))};
    }
    VkDeviceSize bytes = 0;
    for (auto const& [key, cached] : imageCache) bytes += cached.image.bytes;
    {
        std::lock_guard lock(textureStatsMutex);
        textureStats.imageBytes = bytes;
        textureStats.uploads += loaded;
        textureStats.uploadedBytes += stagedBytes.load();
    }
    if (gpu::GpuVerbose() || prism::load_profile::Enabled()) {
        const std::string summary = std::format(
            "{} images ({} uploaded, {} reduced), {:.0f} MiB of image memory, {:.0f} MiB staged; "
            "{:.2f} s total: prepare {:.2f} s (read {:.2f} s, convert {:.2f} s summed over threads), "
            "copy and submit {:.2f} s; {} from GPU copies (found in {:.2f} s); {} uploaded early ({} taken, {} left to the scene, {:.2f} s)", d.images.size(), loaded,
            reduced, double(bytes) / 1048576.0, double(stagedBytes.load()) / 1048576.0, SecondsSince(uploadStart),
            prepareNanoseconds / 1e9, readNanoseconds.load() / 1e9, convertNanoseconds.load() / 1e9,
            submitNanoseconds / 1e9, copiedImages.load(), copiesSeconds, earlyUploadedNow, claimed, earlySkippedNow,
            earlySecondsNow);
        if (gpu::GpuVerbose()) std::cerr << "PrismRT Vulkan: " << summary << '\n';
        prism::load_profile::Mark("vulkan.images", summary);
    }
    if (upload(kSlotImages, info.data(), info.size() * sizeof(GpuImage))) return true;
    if (error) *error = "cannot allocate the image records";
    return false;
}

} // namespace prism::device
