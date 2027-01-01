#include "texture/gpu_file.h"
#include "texture/texture.h"
#include "texture/texture_service.h"
#include "core/resource_limits.h"
#include "cache/store.h"
#include "cache/trim_engine.h"

#include <OpenImageIO/imagebuf.h>
#include <OpenImageIO/imageio.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
void require(bool condition, char const *message)
{
    if (!condition) throw std::runtime_error(message);
}

std::vector<char> bytes(std::filesystem::path const &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A service of its own on `root` with a disk budget of `gib` (the options a
// renderer's TextureServiceOptions carry).
std::shared_ptr<prism::TextureService> serviceAt(std::filesystem::path const &root, double gib = 20.0)
{
    prism::TextureServiceOptions options;
    options.cacheDirectory = root;
    options.diskBudgetBytes = prism::TextureArtifactBudgetBytes(prism::PersistentDiskBudgetBytes(gib));
    return prism::TextureService::Create(options);
}

// Every mip level of a prepared file, as floats.
std::vector<std::vector<float>> mipLevels(std::filesystem::path const &prepared)
{
    std::vector<std::vector<float>> levels;
    auto input = OIIO::ImageInput::open(prepared.string());
    require(bool(input), "cannot open prepared texture for comparison");
    for (int level = 0; input->seek_subimage(0, level); ++level) {
        const OIIO::ImageSpec spec = input->spec();
        levels.emplace_back(static_cast<size_t>(spec.width) * spec.height * spec.nchannels);
        require(input->read_image(0, level, 0, spec.nchannels, OIIO::TypeDesc::FLOAT,
                                  levels.back().data()),
                "cannot read prepared texture level for comparison");
    }
    return levels;
}
}

int main()
{
    try {
        const auto root = std::filesystem::temp_directory_path() / "prism-texture-service-test";
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        const auto source = root / "source.exr";
        OIIO::ImageSpec spec(2, 2, 3, OIIO::TypeDesc::FLOAT);
        OIIO::ImageBuf image(spec);
        std::array<float, 12> pixels{
            0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f,
            0.7f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f};
        require(image.set_pixels(OIIO::ROI(0, 2, 0, 2, 0, 1, 0, 3),
                                 OIIO::TypeDesc::FLOAT, pixels.data()),
                "cannot create texture fixture");
        require(image.write(source.string()), "cannot write texture fixture");
        const auto original = bytes(source);

        auto service = serviceAt(root);
        prism::TexturePrepareOptions prep;
        prep.exposure = 1.0f;
        const auto sourceStampBefore = service->sourceIdentity(source, prep);
        const auto hashStatsBefore = service->stats().sourceBytesHashed;
        auto resource = service->prepare(source, prep);
        const auto hashStatsAfterFirst = service->stats().sourceBytesHashed;
        auto gammaVariantOptions = prep;
        gammaVariantOptions.gamma = 2.0f;
        auto gammaVariant = service->prepare(source, gammaVariantOptions);
        auto same = service->prepare(source, prep);
        require(resource == same, "same prepared input did not reuse resource identity");
        require(hashStatsAfterFirst - hashStatsBefore == original.size() &&
                service->stats().sourceBytesHashed == hashStatsAfterFirst,
                "retained source fingerprint was recomputed on a cache hit");
        require(resource->resourceVersion().fingerprint.rfind("sha1:v1:", 0) == 0 &&
                resource->resourceVersion().fingerprint.size() == 48 &&
                resource->resourceVersion().generation == 0,
                "prepared resource omitted its immutable version identity");
        require(gammaVariant->resourceVersion().fingerprint ==
                    resource->resourceVersion().fingerprint &&
                gammaVariant->resourceVersion().interpretationIdentity !=
                    resource->resourceVersion().interpretationIdentity,
                "content fingerprint was coupled to texture interpretation");
        require(resource->width() == 2 && resource->height() == 2 && resource->channels() == 3,
                "prepared texture dimensions or channel count changed");
        require(bytes(source) == original, "preparation modified the source file");

        std::array<std::shared_ptr<const prism::TextureResource>, 6> concurrent;
        std::array<std::thread, 6> workers;
        for (size_t i = 0; i < workers.size(); ++i)
            workers[i] = std::thread([&, i] { concurrent[i] = service->prepare(source, prep); });
        for (auto &worker : workers) worker.join();
        for (auto const &item : concurrent)
            require(item == resource, "concurrent prepare did not deduplicate resource handles");
        require(service->stats().sourceBytesHashed == hashStatsAfterFirst &&
                gammaVariant->preparedPath() != resource->preparedPath(),
                "interpretation variant rehashed source bytes or reused prepared interpretation");

        const auto raceSource = root / "concurrent-first-use.exr";
        require(std::filesystem::copy_file(source, raceSource),
                "cannot create concurrent fingerprint fixture");
        const auto independentSource = root / "independent-first-use.exr";
        require(std::filesystem::copy_file(source, independentSource),
                "cannot create independent fingerprint fixture");
        const uint64_t raceBytes = std::filesystem::file_size(raceSource);
        const uint64_t independentBytes = std::filesystem::file_size(independentSource);
        const auto beforeRaceHashes = service->stats().sourceBytesHashed;
        std::atomic<int> ready{0};
        std::atomic<bool> start{false};
        std::array<std::thread, 6> firstUseWorkers;
        std::array<std::shared_ptr<const prism::TextureResource>, 6> firstUseResources;
        for (size_t i = 0; i < firstUseWorkers.size(); ++i) {
            firstUseWorkers[i] = std::thread([&, i] {
                ++ready;
                while (!start.load(std::memory_order_acquire)) std::this_thread::yield();
                firstUseResources[i] = service->prepare(i < 3 ? raceSource : independentSource, prep);
            });
        }
        while (ready.load(std::memory_order_acquire) != static_cast<int>(firstUseWorkers.size()))
            std::this_thread::yield();
        start.store(true, std::memory_order_release);
        for (auto &worker : firstUseWorkers) worker.join();
        for (size_t i = 1; i < 3; ++i)
            require(firstUseResources[i] == firstUseResources.front(),
                    "first-use concurrent prep did not deduplicate");
        for (size_t i = 4; i < 6; ++i)
            require(firstUseResources[i] == firstUseResources[3],
                    "independent concurrent prep did not deduplicate within its source");
        require(firstUseResources.front() != firstUseResources[3] &&
                firstUseResources.front()->preparedPath() == firstUseResources[3]->preparedPath() &&
                firstUseResources.front()->sourcePath() == std::filesystem::weakly_canonical(raceSource) &&
                firstUseResources[3]->sourcePath() == std::filesystem::weakly_canonical(independentSource) &&
                firstUseResources[3]->resourceVersion().resolvedIdentifier ==
                    std::filesystem::weakly_canonical(independentSource).generic_string() &&
                service->stats().sourceBytesHashed - beforeRaceHashes == raceBytes + independentBytes,
                "content aliases lost per-source identity or independent prep rehashed bytes");

        const auto trustedSource = root / "renderer-owned-copy.exr";
        require(std::filesystem::copy_file(source, trustedSource),
                "cannot create trusted-source fixture");
        const auto rawFingerprint = resource->resourceVersion().fingerprint;
        require(rawFingerprint.rfind("sha1:v1:", 0) == 0,
                "unexpected raw fingerprint encoding for trusted alias fixture");
        service->registerTrustedSource(trustedSource,
            {"sha1", "1", rawFingerprint.substr(std::string("sha1:v1:").size())});
        const auto beforeTrustedPrepare = service->stats().sourceBytesHashed;
        auto trustedPrepared = service->prepare(trustedSource, prep);
        auto trustedInterpretation = prep;
        trustedInterpretation.gamma = 2.0f;
        auto trustedPreparedVariant = service->prepare(trustedSource, trustedInterpretation);
        require(service->stats().sourceBytesHashed == beforeTrustedPrepare &&
                trustedPrepared->preparedPath() == resource->preparedPath() &&
                trustedPrepared->preparedPath() != trustedPreparedVariant->preparedPath(),
                "registered trusted source missed content aliasing, rehashed, or lost interpretation partitioning");

        auto versionedOptions = prep;
        versionedOptions.sourceVersion = "asset-revision-1";
        require(service->sourceIdentity(source, versionedOptions) != sourceStampBefore,
                "explicit source version did not partition the dependency identity");
        auto versionedNormal = service->prepare(source, versionedOptions);
        require(versionedNormal->resourceVersion().fingerprint ==
                    resource->resourceVersion().fingerprint &&
                versionedNormal->resourceVersion().interpretationIdentity !=
                    resource->resourceVersion().interpretationIdentity &&
                versionedNormal->preparedPath() != resource->preparedPath(),
                "source revision changed the content fingerprint or reused the old recipe");
        versionedNormal.reset();
        auto trusted = service->prepareTrusted(source,
            {"SHA256", "test-v1", "known-content-token"}, versionedOptions);
        require(trusted->resourceVersion().fingerprint != resource->resourceVersion().fingerprint,
                "trusted content fingerprint did not partition prepared identity");
        trusted.reset();

        std::array<float, 3> first{};
        require(service->readPixels(*resource, 0, 0, 1, 1, 0, 3, first.data()),
                "cannot read prepared texture pixels");
        require(std::abs(first[0] - 0.2f) < 1e-5f &&
                std::abs(first[1] - 0.4f) < 1e-5f &&
                std::abs(first[2] - 0.6f) < 1e-5f,
                "exposure was not applied before sampling");

        prism::TextureLookup query;
        query.s = 0.25f;
        query.t = 0.25f;
        query.wrapS = prism::TextureWrap::Periodic;
        query.wrapT = prism::TextureWrap::Clamp;
        query.filtering = prism::TextureFiltering::Bilinear;
        std::array<float, 3> sampled{};
        require(service->lookup(*resource, query, 3, sampled.data()),
                "TextureSystem lookup failed");
        for (int c = 0; c < 3; ++c)
            require(std::abs(sampled[c] - first[c]) < 1e-4f,
                    "bilinear texel-center sample differs from prepared pixels");
        query.s = 1.25f;
        std::array<float, 3> wrapped{};
        require(service->lookup(*resource, query, 3, wrapped.data()),
                "periodic TextureSystem lookup failed");
        for (int c = 0; c < 3; ++c)
            require(std::abs(wrapped[c] - sampled[c]) < 1e-4f,
                    "periodic S wrapping did not repeat the texture");

        OIIO::ImageSpec alphaSpec(1, 1, 4, OIIO::TypeDesc::FLOAT);
        alphaSpec.alpha_channel = 3;
        OIIO::ImageBuf alphaImage(alphaSpec);
        std::array<float, 4> alphaValues{0.5f, 0.25f, 0.75f, 0.8f};
        require(alphaImage.set_pixels(OIIO::ROI(0, 1, 0, 1, 0, 1, 0, 4),
                                      OIIO::TypeDesc::FLOAT, alphaValues.data()),
                "cannot create alpha texture fixture");
        const auto alphaPath = root / "alpha.exr";
        require(alphaImage.write(alphaPath.string()), "cannot write alpha texture fixture");
        prism::TexturePrepareOptions colorOptions;
        colorOptions.gamma = 2.0f;
        colorOptions.exposure = 1.0f;
        auto alphaResource = service->prepare(alphaPath, colorOptions);
        std::array<float, 4> colorResult{};
        require(service->readPixels(*alphaResource, 0, 0, 1, 1, 0, 4, colorResult.data()),
                "cannot read gamma texture fixture");
        require(std::abs(colorResult[0] - 0.5f) < 1e-5f &&
                std::abs(colorResult[1] - 0.125f) < 1e-5f &&
                std::abs(colorResult[2] - 1.125f) < 1e-5f &&
                std::abs(colorResult[3] - 0.8f) < 1e-5f,
                "gamma/exposure did not preserve alpha or transform RGB correctly");
        OIIO::ImageBuf alphaSource(alphaPath.string());
        require(alphaSource.read(0, 0, true, OIIO::TypeDesc::FLOAT),
                "cannot reread alpha source for associated-alpha fixture");
        require(alphaSource.spec().get_int_attribute("oiio:UnassociatedAlpha", 0) == 0,
                "EXR fixture unexpectedly marks its alpha as unassociated");
        auto unassociateOptions = colorOptions;
        unassociateOptions.unassociateAlpha = true;
        auto unassociated = service->prepare(alphaPath, unassociateOptions);
        require(unassociated->preparedPath() != alphaResource->preparedPath(),
                "unassociated-alpha interpretation did not partition cache identity");
        std::array<float, 4> unassociatedValues{};
        require(service->readPixels(*unassociated, 0, 0, 1, 1, 0, 4,
                                    unassociatedValues.data()),
                "cannot read unassociated-alpha output");
        require(std::abs(unassociatedValues[0] - 0.78125f) < 1e-4f &&
                std::abs(unassociatedValues[1] - 0.1953125f) < 1e-4f &&
                std::abs(unassociatedValues[2] - 1.7578125f) < 1e-4f &&
                std::abs(unassociatedValues[3] - 0.8f) < 1e-5f,
                "associated alpha was not removed before gamma/exposure while preserving alpha");

        OIIO::ImageSpec pngSpec(1, 1, 4, OIIO::TypeDesc::UINT8);
        pngSpec.channelnames = {"R", "G", "B", "A"};
        pngSpec.alpha_channel = 3;
        pngSpec.attribute("oiio:UnassociatedAlpha", 1);
        OIIO::ImageBuf pngSource(pngSpec);
        const std::array<unsigned char, 4> pngValues{128, 64, 32, 128};
        require(pngSource.set_pixels(OIIO::ROI(0, 1, 0, 1, 0, 1, 0, 4),
                                     OIIO::TypeDesc::UINT8, pngValues.data()),
                "cannot create unassociated PNG fixture");
        const auto pngPath = root / "unassociated.png";
        require(pngSource.write(pngPath.string()), "cannot write unassociated PNG fixture");
        prism::TexturePrepareOptions pngUnassociateOptions;
        pngUnassociateOptions.unassociateAlpha = true;
        auto pngUnassociated = service->prepare(pngPath, pngUnassociateOptions);
        std::array<float, 4> pngActual{};
        const std::array<float, 4> pngExpected{
            128.0f / 255.0f, 64.0f / 255.0f, 32.0f / 255.0f, 128.0f / 255.0f};
        require(service->readPixels(*pngUnassociated, 0, 0, 1, 1, 0, 4,
                                    pngActual.data()),
                "cannot read prepared straight-alpha PNG values");
        for (int c = 0; c < 4; ++c) {
            if (std::abs(pngActual[c] - pngExpected[c]) >= 1e-5f)
                std::cerr << "PNG straight-alpha mismatch channel " << c << " actual="
                          << pngActual[c] << " expected=" << pngExpected[c] << '\n';
            require(std::abs(pngActual[c] - pngExpected[c]) < 1e-5f,
                    "PNG reader did not preserve straight-alpha source values");
        }
        auto associatedEmbedded = service->prepare(alphaImage, colorOptions);
        auto unassociatedEmbedded = service->prepare(alphaImage, unassociateOptions);
        require(associatedEmbedded->preparedPath() != unassociatedEmbedded->preparedPath(),
                "in-memory unassociated-alpha option did not partition cache identity");
        auto alphaOverrideOptions = colorOptions;
        alphaOverrideOptions.alphaChannel = 0;
        alphaOverrideOptions.resolverIdentity = "resolver-A";
        alphaOverrideOptions.colorSpace = "linear";
        auto alphaOverride = service->prepare(alphaPath, alphaOverrideOptions);
        std::array<float, 4> overriddenValues{};
        require(service->readPixels(*alphaOverride, 0, 0, 1, 1, 0, 4, overriddenValues.data()),
                "cannot read explicit-alpha texture");
        require(std::abs(overriddenValues[0] - alphaValues[0]) < 1e-5f &&
                std::abs(overriddenValues[3] - 1.28f) < 1e-4f,
                "gamma/exposure did not skip the explicitly selected alpha channel");
        auto defaultAlphaVariant = service->prepare(alphaPath, colorOptions);
        require(defaultAlphaVariant->preparedPath() != alphaOverride->preparedPath(),
                "explicit alpha interpretation did not partition cache identity");
        auto resolverOptions = alphaOverrideOptions;
        resolverOptions.resolverIdentity = "resolver-B";
        auto resolverVariant = service->prepare(alphaPath, resolverOptions);
        require(resolverVariant->preparedPath() != alphaOverride->preparedPath(),
                "resolver identity did not partition prepared cache identity");
        auto colorSpaceOptions = alphaOverrideOptions;
        colorSpaceOptions.colorSpace = "sRGB";
        auto colorSpaceVariant = service->prepare(alphaPath, colorSpaceOptions);
        require(colorSpaceVariant->preparedPath() != alphaOverride->preparedPath(),
                "color-space interpretation did not partition prepared cache identity");

        OIIO::ImageSpec windowSpec(2, 2, 3, OIIO::TypeDesc::FLOAT);
        windowSpec.x = 2;
        windowSpec.y = 1;
        windowSpec.full_x = 0;
        windowSpec.full_y = 0;
        windowSpec.full_width = 4;
        windowSpec.full_height = 4;
        OIIO::ImageBuf windowImage(windowSpec);
        std::array<float, 12> windowPixels{-1,2,3, 4,5,6, 7,8,9, 10,11,12};
        require(windowImage.set_pixels(OIIO::ROI(2, 4, 1, 3, 0, 1, 0, 3),
                                       OIIO::TypeDesc::FLOAT, windowPixels.data()),
                "cannot create data-window fixture");
        const auto windowPath = root / "window.exr";
        require(windowImage.write(windowPath.string()), "cannot write data-window fixture");
        auto windowResource = service->prepare(windowPath);
        require(windowResource->width() == 4 && windowResource->height() == 4,
                "source display window dimensions were not preserved");
        std::array<float, 3> outside{}, inside{};
        require(service->readPixels(*windowResource, 0, 0, 1, 1, 0, 3, outside.data()) &&
                service->readPixels(*windowResource, 2, 1, 3, 2, 0, 3, inside.data()),
                "cannot read normalized data-window texture");
        require(outside[0] == 0.0f && outside[1] == 0.0f && outside[2] == 0.0f &&
                std::abs(inside[0] + 1.0f) < 1e-5f &&
                std::abs(inside[1] - 2.0f) < 1e-5f &&
                std::abs(inside[2] - 3.0f) < 1e-5f,
                "data-window pixels were cropped or offset incorrectly");

        prism::TexturePrepareOptions expandedOptions;
        expandedOptions.firstChannel = 1;
        expandedOptions.channelCount = 4;
        auto expanded = service->prepare(source, expandedOptions);
        require(expanded->channels() == 4, "requested channel expansion was not prepared");
        std::array<float, 4> expandedPixel{};
        require(service->readPixels(*expanded, 0, 0, 1, 1, 0, 4, expandedPixel.data()),
                "cannot read expanded texture channels");
        require(std::abs(expandedPixel[0] - 0.2f) < 1e-5f &&
                std::abs(expandedPixel[1] - 0.3f) < 1e-5f &&
                expandedPixel[2] == 0.0f && expandedPixel[3] == 0.0f,
                "channel crop and zero expansion are incorrect");

        auto embedded = service->prepare(image);
        auto embeddedAgain = service->prepare(image);
        require(embedded->preparedPath() == embeddedAgain->preparedPath(),
                "same in-memory pixel content did not produce a stable cache identity");
        require(embedded->sourcePath().empty(), "in-memory resource reports a removed source path");
        prism::TexturePrepareOptions embeddedGammaOptions;
        embeddedGammaOptions.gamma = 2.0f;
        auto embeddedGamma = service->prepare(image, embeddedGammaOptions);
        require(embeddedGamma->resourceVersion().fingerprint ==
                    embedded->resourceVersion().fingerprint &&
                embeddedGamma->preparedPath() != embedded->preparedPath(),
                "in-memory content fingerprint changed with interpretation");

        pixels[0] = 0.8f;
        OIIO::ImageBuf changed(spec);
        require(changed.set_pixels(OIIO::ROI(0, 2, 0, 2, 0, 1, 0, 3),
                                   OIIO::TypeDesc::FLOAT, pixels.data()),
                "cannot create changed texture fixture");
        const auto changedPath = root / "changed.exr";
        require(changed.write(changedPath.string()), "cannot write changed texture fixture");
        auto changedResource = service->prepare(changedPath, prep);
        require(changedResource->preparedPath() != resource->preparedPath(),
                "changed source content reused the old cache entry");

        bool missingFailed = false;
        try { (void)service->prepare(root / "missing-source.exr"); }
        catch (std::exception const &) { missingFailed = true; }
        require(missingFailed, "missing texture source was accepted");

        prism::TexturePrepareOptions invalidationOptions;
        auto invalidationResource = service->prepare(source, invalidationOptions);
        const auto invalidationPath = invalidationResource->preparedPath();
        const auto oldResourceVersion = invalidationResource->resourceVersion();
        const auto oldIdentity = service->sourceIdentity(source, invalidationOptions);
        require(!service->invalidate(source, invalidationOptions),
                "invalidation removed a currently referenced prepared resource");
        require(service->sourceIdentity(source, invalidationOptions) != oldIdentity,
                "invalidation did not advance the dependency generation while pinned");
        require(invalidationResource->resourceVersion().generation == oldResourceVersion.generation &&
                std::filesystem::exists(invalidationPath),
                "invalidation mutated an already-published resource snapshot");
        invalidationResource.reset();
        require(service->invalidate(source, invalidationOptions) &&
                !std::filesystem::exists(invalidationPath),
                "explicit invalidation did not remove an unreferenced cached resource");
        auto invalidationReload = service->prepare(source, invalidationOptions);
        require(invalidationReload->resourceVersion().generation == oldResourceVersion.generation + 2 &&
                invalidationReload->preparedPath() != invalidationPath &&
                !std::filesystem::exists(invalidationPath),
                "explicit invalidation did not remove the old file and publish a new generation");

        const auto reloadSource = root / "same-metadata.ppm";
        auto writePpm = [&](unsigned char r, unsigned char g, unsigned char b) {
            std::ofstream out(reloadSource, std::ios::binary | std::ios::trunc);
            out << "P6\n1 1\n255\n";
            const std::array<unsigned char, 3> value{r, g, b};
            out.write(reinterpret_cast<char const *>(value.data()), value.size());
        };
        writePpm(10, 20, 30);
        auto reloadFirst = service->prepare(reloadSource);
        const auto originalStamp = std::filesystem::last_write_time(reloadSource);
        const auto originalSize = std::filesystem::file_size(reloadSource);
        const auto cheapIdentityBeforeMutation = service->sourceIdentity(reloadSource);
        writePpm(40, 50, 60);
        std::filesystem::last_write_time(reloadSource, originalStamp);
        require(std::filesystem::file_size(reloadSource) == originalSize &&
                service->sourceIdentity(reloadSource) == cheapIdentityBeforeMutation,
                "same-metadata reload fixture did not preserve its cheap dependency stamp");
        const auto oldReloadVersion = reloadFirst->resourceVersion();
        reloadFirst.reset();
        require(service->invalidate(reloadSource), "same-metadata source invalidation failed");
        auto reloadSecond = service->prepare(reloadSource);
        require(reloadSecond->resourceVersion().generation == oldReloadVersion.generation + 1 &&
                reloadSecond->resourceVersion().fingerprint != oldReloadVersion.fingerprint,
                "explicit reload failed to detect changed bytes with unchanged metadata");

        const auto retainedFingerprint=reloadSecond->resourceVersion().fingerprint;
        service->registerTrustedSource(reloadSource,
            {"sha1","1",retainedFingerprint.substr(std::string("sha1:v1:").size())});
        require(std::filesystem::remove(reloadSource),"cannot remove reload fixture");
        service->invalidate(reloadSource);
        writePpm(70,80,90);
        std::filesystem::last_write_time(reloadSource,originalStamp);
        auto recreated=service->prepare(reloadSource);
        require(recreated->resourceVersion().generation==
                    reloadSecond->resourceVersion().generation+1 &&
                recreated->resourceVersion().fingerprint!=retainedFingerprint &&
                reloadSecond->resourceVersion().fingerprint==retainedFingerprint,
                "missing-source reload reused a stale trusted digest or mutated a retained version");
        recreated.reset();

        changedResource.reset();
        alphaResource.reset();
        unassociated.reset();
        pngUnassociated.reset();
        associatedEmbedded.reset();
        unassociatedEmbedded.reset();
        defaultAlphaVariant.reset();
        alphaOverride.reset();
        resolverVariant.reset();
        colorSpaceVariant.reset();
        windowResource.reset();
        for (auto &item : concurrent) item.reset();
        for (auto &item : firstUseResources) item.reset();
        trustedPrepared.reset();
        trustedPreparedVariant.reset();
        expanded.reset();
        invalidationReload.reset();
        reloadSecond.reset();
        trusted.reset();
        embedded.reset();
        embeddedAgain.reset();
        embeddedGamma.reset();
        resource.reset();
        same.reset();
        gammaVariant.reset();

        const auto cacheRootA = root / "root-switch-a";
        const auto cacheRootB = root / "root-switch-b";
        // Services on two cache roots (two renderers' options) keep their
        // prepared files apart.
        auto serviceA = serviceAt(cacheRootA), serviceB = serviceAt(cacheRootB);
        auto rootPinned = serviceA->prepare(source);
        auto rootSwitched = serviceB->prepare(source);
        require(rootPinned->preparedPath().parent_path() == cacheRootA &&
                rootSwitched->preparedPath().parent_path() == cacheRootB &&
                rootPinned->preparedPath() != rootSwitched->preparedPath(),
                "live memory-cached texture crossed cache roots or pinned the wrong root");
        rootPinned.reset();
        rootSwitched.reset();

        const auto evictionCache = root / "eviction-cache";
        auto evictionService = serviceAt(evictionCache, 0.00000001);
        auto pinnedA = evictionService->prepare(source);
        auto pinnedB = evictionService->prepare(changedPath);
        const auto pinnedAPath = pinnedA->preparedPath();
        const auto pinnedBPath = pinnedB->preparedPath();
        require(std::filesystem::exists(pinnedAPath) && std::filesystem::exists(pinnedBPath),
                "prepared files disappeared while their resources were pinned");
        auto pinnedC = evictionService->prepare(alphaPath);
        require(std::filesystem::exists(pinnedAPath) && std::filesystem::exists(pinnedBPath),
                "disk eviction removed a resource still referenced in this process");
        pinnedA.reset();
        pinnedB.reset();
        auto trigger = evictionService->prepare(windowPath);
        {
            // A trim over a constrained budget (src/cache/trim_engine.h): the
            // files a live session lists stay, the others go.
            prism::cache::testing::StoreAccess access;
            access.tryTrimLock = [](std::filesystem::path const &) -> std::shared_ptr<void> {
                return std::make_shared<int>(1);
            };
            access.exclusiveLock = [](std::filesystem::path const &, std::chrono::milliseconds)
                -> std::shared_ptr<void> { return std::make_shared<int>(1); };
            const std::vector<std::string> live{pinnedC->preparedPath().filename().string(),
                                                trigger->preparedPath().filename().string()};
            access.listManifests = [live](std::filesystem::path const &) {
                prism::cache::ManifestInfo manifest;
                manifest.id = "live";
                manifest.live = true;
                manifest.used = live;
                return std::vector<prism::cache::ManifestInfo>{manifest};
            };
            access.legacyEntries = [](std::filesystem::path const &) { return std::vector<std::filesystem::path>{}; };
            access.legacyLayoutInUse = [](std::filesystem::path const &) { return false; };
            prism::cache::testing::SetStoreAccess(access);
            prism::cache::PolicyTrimRequest trim;
            trim.cacheStore = evictionCache;
            trim.settings.budgetBytes = {1, 1};
            trim.settings.recentUseHours = 0;
            prism::cache::RunTrim(trim);
            prism::cache::testing::SetStoreAccess({});
        }
        require(!std::filesystem::exists(pinnedAPath) && !std::filesystem::exists(pinnedBPath),
                "unreferenced old cache files were not evicted under a constrained budget");
        require(std::filesystem::exists(pinnedC->preparedPath()) &&
                std::filesystem::exists(trigger->preparedPath()),
                "eviction removed one of the currently pinned resources");
        const auto reloadedPath = pinnedAPath;
        pinnedC.reset();
        trigger.reset();
        auto reloaded = evictionService->prepare(source);
        require(reloaded->preparedPath() == reloadedPath && std::filesystem::exists(reloadedPath),
                "evicted texture was not prepared again on reload");
        reloaded.reset();

#ifdef _WIN32
        // The file another process publishes while this one still writes stays (here
        // one with other texels): opens of a name fail while a rename replaces it.
        {
            auto other = serviceAt(root / "published-other");
            const auto ourCache = root / "published-ours";
            const auto prepared = ourCache / other->prepare(source)->preparedPath().filename();
            const std::filesystem::path theirs = other->prepare(changedPath)->preparedPath();
            std::atomic<int> uses{0};
            prism::cache::testing::SetUseHook([&](std::filesystem::path const &path) {
                // Listed before the look at the cache, then before the write.
                if (path == prepared && ++uses == 2) std::filesystem::copy_file(theirs, prepared);
            });
            const auto ours = serviceAt(ourCache)->prepare(source);
            const bool kept = bytes(ours->preparedPath()) == bytes(theirs);
            prism::cache::testing::SetUseHook({});
            require(uses >= 2 && kept, "a prepared texture replaced the one another process published first");
        }
#endif

        // OIIO refuses JPEGs whose first APP13 resource is not IPTC; the
        // service must still prepare them from a copy without that segment.
        auto jpegService = serviceAt(root / "jpeg-app13-cache", 10.0);
        OIIO::ImageSpec jpegSpec(8, 8, 3, OIIO::TypeDesc::UINT8);
        OIIO::ImageBuf jpegImage(jpegSpec);
        std::array<unsigned char, 8 * 8 * 3> jpegPixels{};
        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 8; ++x) {
                jpegPixels[(y * 8 + x) * 3 + 0] = static_cast<unsigned char>(x * 32);
                jpegPixels[(y * 8 + x) * 3 + 1] = static_cast<unsigned char>(y * 32);
                jpegPixels[(y * 8 + x) * 3 + 2] = static_cast<unsigned char>((x + y) * 16);
            }
        require(jpegImage.set_pixels(OIIO::ROI(0, 8, 0, 8, 0, 1, 0, 3),
                                     OIIO::TypeDesc::UINT8, jpegPixels.data()),
                "cannot create JPEG fixture");
        const auto cleanJpeg = root / "clean.jpg";
        require(jpegImage.write(cleanJpeg.string()), "cannot write JPEG fixture");
        auto jpegBytes = bytes(cleanJpeg);
        require(jpegBytes.size() > 4 && static_cast<unsigned char>(jpegBytes[0]) == 0xFF &&
                static_cast<unsigned char>(jpegBytes[1]) == 0xD8,
                "JPEG fixture has no start-of-image marker");
        size_t insertAt = 2;
        if (static_cast<unsigned char>(jpegBytes[2]) == 0xFF &&
            static_cast<unsigned char>(jpegBytes[3]) == 0xE0)
            insertAt = 4 + ((static_cast<unsigned char>(jpegBytes[4]) << 8) |
                            static_cast<unsigned char>(jpegBytes[5]));
        const std::array<unsigned char, 46> app13{
            0xFF, 0xED, 0x00, 0x2C,
            0x50, 0x68, 0x6f, 0x74, 0x6f, 0x73, 0x68, 0x6f, 0x70, 0x20, 0x33, 0x2e, 0x30, 0x00,
            0x38, 0x42, 0x49, 0x4d, 0x04, 0x25, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10,
            0xd4, 0x1d, 0x8c, 0xd9, 0x8f, 0x00, 0xb2, 0x04, 0xe9, 0x80, 0x09, 0x98, 0xec, 0xf8,
            0x42, 0x7e};
        auto app13Bytes = jpegBytes;
        app13Bytes.insert(app13Bytes.begin() + insertAt,
                          reinterpret_cast<char const *>(app13.data()),
                          reinterpret_cast<char const *>(app13.data()) + app13.size());
        const auto app13Jpeg = root / "app13.jpg";
        {
            std::ofstream out(app13Jpeg, std::ios::binary);
            out.write(app13Bytes.data(), static_cast<std::streamsize>(app13Bytes.size()));
        }
        // OIIO 3.1.14 reads such files itself; older releases (still possible
        // on other platforms' stacks) need the service's fallback. Either way
        // the prepared texture must match the clean JPEG.
        if (OIIO::ImageInput::open(app13Jpeg.string()))
            std::cout << "texture_service: this OIIO reads the APP13 JPEG directly\n";
        (void)OIIO::geterror();
        auto cleanPrepared = jpegService->prepare(cleanJpeg);
        auto app13Prepared = jpegService->prepare(app13Jpeg);
        require(app13Prepared->width() == cleanPrepared->width() &&
                app13Prepared->height() == cleanPrepared->height() &&
                app13Prepared->channels() == cleanPrepared->channels() &&
                app13Prepared->width() == 8 && app13Prepared->channels() == 3,
                "APP13 JPEG prepared with different dimensions or channels");
        std::array<float, 8 * 8 * 3> cleanValues{}, app13Values{};
        require(jpegService->readPixels(*cleanPrepared, 0, 0, 8, 8, 0, 3, cleanValues.data()) &&
                jpegService->readPixels(*app13Prepared, 0, 0, 8, 8, 0, 3, app13Values.data()),
                "cannot read prepared JPEG pixels");
        require(cleanValues == app13Values, "APP13 JPEG pixels differ from the clean JPEG");
        cleanPrepared.reset();
        app13Prepared.reset();

        // Sixteen different images requested by eight threads at once, each
        // thread in its own order: every image is prepared exactly once and
        // matches a serial preparation in a separate cache in every mip level.
        constexpr int manyCount = 16, manyThreads = 8;
        std::vector<std::filesystem::path> manyImages;
        std::vector<prism::TexturePrepareOptions> manyOptions;
        for (int i = 0; i < manyCount; ++i) {
            const int width = 40 + 7 * i, height = 24 + 5 * i, channels = 1 + i % 4;
            const bool png = i % 2 != 0;
            OIIO::ImageSpec manySpec(width, height, channels,
                                     png ? OIIO::TypeDesc::UINT8 : OIIO::TypeDesc::FLOAT);
            if (channels == 4) manySpec.alpha_channel = 3;
            OIIO::ImageBuf manyImage(manySpec);
            std::vector<float> values(static_cast<size_t>(width) * height * channels);
            for (size_t v = 0; v < values.size(); ++v)
                values[v] = static_cast<float>((v * 37 + static_cast<size_t>(i) * 11) % 101) / 100.0f;
            require(manyImage.set_pixels(OIIO::ROI(0, width, 0, height, 0, 1, 0, channels),
                                         OIIO::TypeDesc::FLOAT, values.data()),
                    "cannot create concurrent preparation fixture");
            manyImages.push_back(root / ("many-" + std::to_string(i) + (png ? ".png" : ".exr")));
            require(manyImage.write(manyImages.back().string()),
                    "cannot write concurrent preparation fixture");
            prism::TexturePrepareOptions options;
            options.unassociateAlpha = i % 3 != 0;
            if (i % 4 == 1) options.gamma = 2.2f;
            manyOptions.push_back(options);
        }
        auto manyService = serviceAt(root / "concurrent-many");
        const auto manyBefore = manyService->stats();
        std::array<std::array<std::shared_ptr<const prism::TextureResource>, manyCount>,
                   manyThreads> manyResults;
        std::atomic<bool> manyStart{false};
        std::atomic<int> manyFailures{0};
        std::vector<std::thread> manyWorkers;
        for (int t = 0; t < manyThreads; ++t)
            manyWorkers.emplace_back([&, t] {
                while (!manyStart.load(std::memory_order_acquire)) std::this_thread::yield();
                for (int k = 0; k < manyCount; ++k) {
                    const int i = (k + 2 * t) % manyCount;
                    try { manyResults[t][i] = manyService->prepare(manyImages[i], manyOptions[i]); }
                    catch (std::exception const &error) {
                        std::cerr << "concurrent preparation failed: " << error.what() << '\n';
                        ++manyFailures;
                    }
                }
            });
        manyStart.store(true, std::memory_order_release);
        for (auto &worker : manyWorkers) worker.join();
        const auto manyAfter = manyService->stats();
        require(manyFailures == 0, "concurrent preparation of different images failed");
        require(manyAfter.coldPreparations - manyBefore.coldPreparations == manyCount &&
                manyAfter.diskCacheHits == manyBefore.diskCacheHits &&
                manyAfter.prepareCalls - manyBefore.prepareCalls == manyCount * manyThreads,
                "concurrent preparation did not prepare each image exactly once");
        for (int i = 0; i < manyCount; ++i) {
            auto sourceInput = OIIO::ImageInput::open(manyImages[i].string());
            require(bool(sourceInput), "cannot inspect concurrent preparation fixture");
            OIIO::ImageSpec const sourceSpec = sourceInput->spec();
            sourceInput->close();
            for (int t = 0; t < manyThreads; ++t)
                require(manyResults[t][i] && manyResults[t][i] == manyResults[0][i],
                        "concurrent requests for one image returned different resources");
            require(manyResults[0][i]->width() == sourceSpec.width &&
                    manyResults[0][i]->height() == sourceSpec.height &&
                    manyResults[0][i]->channels() == sourceSpec.nchannels,
                    "concurrently prepared texture has wrong dimensions or channels");
        }
        auto serialService = serviceAt(root / "serial-many");
        for (int i = 0; i < manyCount; ++i) {
            auto serial = serialService->prepare(manyImages[i], manyOptions[i]);
            require(serial->preparedPath().parent_path() == root / "serial-many",
                    "serial reference preparation reused the concurrent cache");
            // prepare() returns before a background writer publishes the
            // .tx.exr; reading a pixel waits for it.
            std::array<float, 4> firstPixel{};
            require(serialService->readPixels(*serial, 0, 0, 1, 1, 0, serial->channels(), firstPixel.data()) &&
                    manyService->readPixels(*manyResults[0][i], 0, 0, 1, 1, 0,
                                        manyResults[0][i]->channels(), firstPixel.data()),
                    "cannot wait for the prepared textures to be written");
            require(mipLevels(serial->preparedPath()) == mipLevels(manyResults[0][i]->preparedPath()),
                    "concurrently prepared texture differs from its serial preparation");
        }
        require(serialService->stats().coldPreparations == manyCount,
                "serial reference preparation was not cold");
        // The sRGB transfer (TextureTransfer::Srgb, MDL's tex::gamma_srgb):
        // texels are decoded exactly before the mips are built, so one-texel
        // black and white stripes filter to 0.5, not to the decode of 0.5;
        // an 8-bit source keeps its precision as half floats in the GPU copy.
        {
            const auto stripes = root / "srgb-stripes.png";
            OIIO::ImageSpec stripeSpec(4, 2, 3, OIIO::TypeDesc::UINT8);
            OIIO::ImageBuf stripeImage(stripeSpec);
            const std::array<float, 4> row{0.0f, 1.0f, 188.0f / 255.0f, 1.0f / 255.0f};
            for (int y = 0; y < 2; ++y)
                for (int x = 0; x < 4; ++x) {
                    const float v = row[x];
                    const float rgb[3] = {v, v, v};
                    stripeImage.setpixel(x, y, rgb);
                }
            require(stripeImage.write(stripes.string()), "cannot write sRGB fixture");
            auto srgbService = serviceAt(root / "srgb");
            const auto raw = srgbService->prepare(stripes, prism::MdlTexturePrepareOptions(1.0f));
            const auto decoded = srgbService->prepare(stripes, prism::MdlTexturePrepareOptions(2.2f));
            require(prism::MdlTexturePrepareOptions(2.2f).transfer == prism::TextureTransfer::Srgb &&
                        prism::MdlTexturePrepareOptions(2.2f).gamma == 1.0f &&
                        prism::MdlTexturePrepareOptions(1.0f).transfer == prism::TextureTransfer::None,
                    "MDL's sRGB gamma is not prepared as the sRGB transfer");
            require(raw->preparedPath() != decoded->preparedPath(),
                    "the sRGB transfer is not part of the prepared texture's key");
            std::array<float, 12> texels{};
            require(srgbService->readPixels(*decoded, 0, 0, 4, 1, 0, 3, texels.data()),
                    "cannot read the decoded texture");
            auto srgbDecode = [](double v) {
                return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
            };
            for (int x = 0; x < 4; ++x)
                require(std::abs(texels[size_t(x) * 3] - srgbDecode(row[x])) < 1e-6,
                        "the sRGB transfer is not the exact sRGB decode");
            const auto levels = mipLevels(decoded->preparedPath());
            require(levels.size() >= 2 && std::abs(levels[1][0] - 0.5f) < 1e-6f,
                    "the mips average the encoded values, not the decoded ones");
            const auto rawLevels = mipLevels(raw->preparedPath());
            require(rawLevels.size() >= 2 && std::abs(rawLevels[1][0] - 0.5f) < 1e-6f &&
                        std::abs(rawLevels[0][6] - 188.0f / 255.0f) < 1e-6f,
                    "a texture without a transfer changed");
            std::string error;
            const auto copy = srgbService->gpuImage(*decoded, &error);
            prism::gpu_texture::Header header{};
            require(!copy.empty() && prism::gpu_texture::Read(copy, &header, nullptr, &error) &&
                        header.component == prism::gpu_texture::Component::Srgb8,
                    "the GPU copy of a decoded 8-bit texture is not sRGB codes");
        }

        // Damaged headers that claim far more pixels than the file holds: the
        // picture is refused before its size is allocated, and the message
        // names the file. 1000000 x 1000000 floats fit in no machine.
        {
            auto refused = [&](std::filesystem::path const &file, std::string const &size) {
                try {
                    (void)service->prepare(file);
                } catch (prism::ImageTooLarge const &error) {
                    return std::string(error.what()).find(file.filename().string()) != std::string::npos &&
                        error.reason.find(size + " pixels") != std::string::npos;
                }
                return false;
            };
            // OpenImageIO refuses such an .hdr file itself while it reads the
            // header (since 3.1.16); older versions leave it to PrismRT. An error
            // of any other step means that decoding had begun.
            auto refusedByHeader = [&](std::filesystem::path const &file, int width, int height) {
                const std::string w = std::to_string(width), h = std::to_string(height);
                try {
                    return refused(file, w + " x " + h);
                } catch (std::exception const &error) {
                    const std::string message = error.what();
                    return message.starts_with("cannot inspect texture ") &&
                        message.find(file.filename().string()) != std::string::npos &&
                        message.find(w + "x" + h) != std::string::npos;
                }
            };
            const auto hugeHdr = root / "claims_huge.hdr";
            std::ofstream(hugeHdr, std::ios::binary)
                << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 1000000 +X 1000000\n" << std::string(64, '\x80');
            require(refusedByHeader(hugeHdr, 1000000, 1000000), "an HDR header with a wrong size was not refused");
            const auto negativeHdr = root / "claims_negative.hdr";
            std::ofstream(negativeHdr, std::ios::binary)
                << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 32 +X -1\n" << std::string(64, '\x80');
            require(refusedByHeader(negativeHdr, -1, 32), "an HDR header with a negative size was not refused");
            // Only the display window is wrong: the data window is the file's.
            // OpenImageIO opens this file, so the refusal is PrismRT's.
            std::vector<char> exr = original;
            const std::string name("displayWindow\0box2i\0", 20);
            const auto window = std::search(exr.begin(), exr.end(), name.begin(), name.end());
            require(window != exr.end(), "the EXR fixture has no display window");
            for (size_t i = 0; i < 2; ++i) // little-endian 999999, the last column and row
                for (size_t b = 0; b < 4; ++b) window[ptrdiff_t(name.size() + 4 + 8 + i * 4 + b)] = char(999999 >> (8 * b));
            const auto hugeExr = root / "claims_huge.exr";
            std::ofstream(hugeExr, std::ios::binary).write(exr.data(), std::streamsize(exr.size()));
            require(refused(hugeExr, "1000000 x 1000000"), "an EXR display window with a wrong size was not refused");
            // PrismRT's own limit, for the sizes OpenImageIO may refuse first.
            auto tooLarge = [](int width, int height) {
                try {
                    prism::RequireImageFits("claimed", OIIO::ImageSpec(width, height, 3, OIIO::TypeDesc::FLOAT));
                } catch (prism::ImageTooLarge const &error) {
                    return error.reason.find(std::to_string(width) + " x " + std::to_string(height) + " pixels") !=
                        std::string::npos;
                }
                return false;
            };
            require(tooLarge(1000000, 1000000) && tooLarge(-1, 32), "an impossible size passes PrismRT's own limit");
            // What fits stays allowed, whatever the channels' type.
            prism::RequireImageFits("large", OIIO::ImageSpec(8192, 4096, 3, OIIO::TypeDesc::UINT8));
        }

        // A light and a material that read one file have an image each, so the
        // texture size limit can leave the light's whole on every device
        // (gpu::FullSizeImages) and lower the material's.
        {
            const ImageTexture<Color3> light(source);
            const auto material = light.service->prepare(source, prism::MdlTexturePrepareOptions(1.0f));
            require(light.resource && material && light.resource != material &&
                        light.resource->preparedPath() != material->preparedPath(),
                    "a light and a material share the image of one file");
        }

        for (auto &row : manyResults)
            for (auto &item : row) item.reset();
        service.reset();
        serviceA.reset();
        serviceB.reset();
        evictionService.reset();
        jpegService.reset();
        manyService.reset();
        serialService.reset();
        std::filesystem::remove_all(root);
        return 0;
    } catch (std::exception const &error) {
        std::cerr << "texture_service: " << error.what() << '\n';
        return 1;
    }
}
