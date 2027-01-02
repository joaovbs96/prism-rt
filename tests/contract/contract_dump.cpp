// The live side of the compatibility checks (tools/contract/): the Hydra
// delegate's render settings with their types and defaults, and what the
// command line's options and a RenderSettings prim's prism:* settings do to
// the CLI's options. Prints JSON; tools/contract/ compares it with the
// baselines in tests/contract/. No render device opens.
#include "hydra/task_delegate.h"
#include "cli/cli_options.h"
#include "device/denoiser.h"
#include "renderer/render_defaults.h"
#include "cache/policy.h"
#include "color/untagged_color.h"
#include "material/materialx/media_units.h"

#include <prism/bvh_quality.h>
#include <prism/curve_acceleration.h>
#include <prism/settings.h>
#include <prism/shared_tangents.h>

#include <pxr/base/vt/dictionary.h>
#include <pxr/base/vt/value.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE

int RunContractDump(int argc, char **argv);

namespace {

std::string Quote(std::string const &text)
{
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += char(c);
        } else if (c < 0x20) {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
            out += buffer;
        } else {
            out += char(c);
        }
    }
    return out + "\"";
}

std::string Number(double value)
{
    if (std::isinf(value)) return value > 0 ? "\"inf\"" : "\"-inf\"";
    if (std::isnan(value)) return "\"nan\"";
    std::ostringstream out;
    out.precision(9);
    out << value;
    return out.str();
}

std::string Bool(bool value) { return value ? "true" : "false"; }

std::string Triple(prism::Float3 const &v)
{
    return "[" + Number(v.x()) + ", " + Number(v.y()) + ", " + Number(v.z()) + "]";
}

// The CLI's options by stable name. The names are the contract's (the
// baselines record them), not the C++ members': rename a member here, keep
// its name.
std::map<std::string, std::string> Describe(cli::Options const &o)
{
    std::map<std::string, std::string> d;
    d["scene"] = Quote(o.scene);
    d["camera"] = Quote(o.camera);
    d["environment"] = Quote(o.environment);
    d["output"] = Quote(o.output);
    d["material"] = Quote(o.material);
    d["materialName"] = Quote(o.materialName);
    d["exportMtlx"] = Quote(o.exportMtlx);
    d["environmentSampling"] = Quote(o.environmentSampling);
    d["textureFiltering"] = Quote(o.textureFiltering);
    d["renderSettings"] = Quote(o.renderSettings);
    d["outputDirectory"] = Quote(o.outputDirectory);
    d["device"] = Quote(prism::device::ToString(o.device));
    d["cpuWorkerPriority"] = Quote(prism::CpuWorkerPriorityName(o.cpuWorkerPriority));
    d["cpuReservedThreads"] = std::to_string(o.ReservedThreads());
    d["cameraPosition"] = o.cameraPosition ? Triple(*o.cameraPosition) : "null";
    d["cameraTarget"] = o.cameraTarget ? Triple(*o.cameraTarget) : "null";
    d["gltfLightScale"] = Number(o.gltfLightScale);
    d["gltfVariant"] = Quote(o.gltfVariant);
    std::string catchers = "[";
    for (std::string const &path : o.shadowCatchers) catchers += (catchers.size() > 1 ? ", " : "") + Quote(path);
    d["shadowCatchers"] = catchers + "]";
    d["environmentColor"] = o.environmentColor ? Triple(*o.environmentColor) : "null";
    d["cameraUp"] = Triple(o.cameraUp);
    d["verticalFov"] = Number(o.verticalFov);
    d["focusDistance"] = Number(o.focusDistance);
    d["defocusAngle"] = Number(o.defocusAngle);
    d["honorDoubleSided"] = Bool(o.honorDoubleSided);
    d["domeCameraVisibility"] = Bool(o.domeCameraVisibility);
    d["pixelCenters"] = Bool(o.pixelCenters);
    d["pixelFilter"] = Quote(prism::defaults::PixelFilterName(o.pixelFilter));
    d["defaultDome"] = Bool(o.defaultDome);
    d["width"] = std::to_string(o.width);
    d["height"] = std::to_string(o.height);
    d["samples"] = std::to_string(o.samples);
    d["maxDepth"] = std::to_string(o.depth);
    d["maxVolumeDepth"] = std::to_string(o.volumeDepth);
    d["rouletteDepth"] = std::to_string(o.roulette);
    d["seed"] = std::to_string(o.seed);
    d["exposure"] = Number(o.exposure);
    d["renderExposure"] = Number(o.renderExposure);
    d["sampleClamp"] = Number(o.clamp);
    d["indirectClamp"] = Number(o.indirectClamp);
    d["directClamp"] = Number(o.directClamp);
    d["adaptiveThreshold"] = Number(o.adaptiveThreshold);
    d["adaptiveMinSamples"] = std::to_string(o.adaptiveMinSamples);
    d["timeLimitSeconds"] = Number(o.timeLimit);
    d["textureStreaming"] = Bool(o.textureStreaming);
    d["textureSizeLimit"] = std::to_string(o.textureSizeLimit);
    d["gpuTextureBudgetMiB"] = std::to_string(o.gpuTextureBudgetMiB);
    d["gpuTexturePrecision"] = std::to_string(o.gpuTexturePrecision);
    d["gpuTextureFilter"] = Quote(o.gpuTextureFilter);
    d["sssFallback"] = Bool(o.sssFallback);
    d["materialxRepairs"] = Quote(o.materialxRepairs);
    d["compileMode"] = Quote(prism::defaults::CompileModeName(o.compileMode));
    d["untaggedColors"] = Quote(std::string(prism::color::UntaggedColorPolicyName(o.untaggedColors)));
    d["mediaUnits"] = Quote(std::string(prism::materials::MediaUnitsName(o.mediaUnits)));
    d["sharedTangents"] = Quote(prism::SharedTangentsName(o.sharedTangents));
    d["bvhQuality"] = Quote(prism::BvhQualityName(o.bvhQuality));
    d["metersPerUnit"] = Number(o.metersPerUnit);
    d["subdivisionLevel"] = std::to_string(o.subdivisionLevel);
    d["subdivisionMaxFaces"] = std::to_string(o.subdivisionMaxFaces);
    d["subdivisionBudgetFaces"] = std::to_string(o.subdivisionBudgetFaces);
    d["displacementLevel"] = std::to_string(o.displacementLevel);
    d["displacementMaxFaces"] = std::to_string(o.displacementMaxFaces);
    d["defaultCurveWidth"] = Number(o.defaultCurveWidth);
    d["curveAcceleration"] = Quote(prism::CurveAccelerationName(o.curveAcceleration));
    d["time"] = o.time ? Number(*o.time) : "null";
    d["shutter"] = o.shutter ? "[" + Number(o.shutter->open) + ", " + Number(o.shutter->close) + "]" : "null";
    d["motionBlur"] = Bool(o.motionBlur);
    d["progress"] = Bool(o.progress);
    d["profile"] = Bool(o.profile);
    d["banner"] = Bool(o.banner);
    d["threads"] = o.threads ? std::to_string(*o.threads) : "null";
    d["dataWindow"] = o.dataWindow ? "[" + Number(o.dataWindow->GetMin()[0]) + ", " + Number(o.dataWindow->GetMin()[1]) +
                                         ", " + Number(o.dataWindow->GetMax()[0]) + ", " +
                                         Number(o.dataWindow->GetMax()[1]) + "]"
                                   : "null";
    d["strict"] = Bool(o.strict);
    d["cacheEnabled"] = o.cacheEnabled ? Bool(*o.cacheEnabled) : "null";
    auto cacheFlag = [&](char const *flag, std::string const &value) {
        return o.cacheFlags.given.count(flag) ? value : std::string("null");
    };
    d["cacheDirectory"] = cacheFlag("--cache-dir", Quote(o.cacheFlags.directory.generic_string()));
    const prism::Limits &limits = o.cacheFlags.limits;
    namespace cache = prism::cache;
    d["cacheBudgetGiB"] = cacheFlag(cache::kSceneBudgetSetting.cli, Number(limits.diskCacheGiB));
    d["shaderCacheBudgetGiB"] = cacheFlag(cache::kInstallationBudgetSetting.cli, Number(limits.shaderCacheGiB));
    d["sessionCacheGiB"] = cacheFlag(cache::kSessionCapSetting.cli, Number(limits.sessionCacheGiB));
    d["cacheMinFreeGiB"] = cacheFlag(cache::kMinFreeSetting.cli, Number(limits.cacheMinFreeGiB));
    d["cacheMaxAgeDays"] = cacheFlag(cache::kSceneMaxAgeSetting.cli, std::to_string(limits.cacheMaxAgeDays));
    d["shaderCacheMaxAgeDays"] =
        cacheFlag(cache::kInstallationMaxAgeSetting.cli, std::to_string(limits.shaderCacheMaxAgeDays));
    d["cacheRecentUseHours"] = cacheFlag(cache::kRecentUseSetting.cli, std::to_string(limits.cacheRecentUseHours));
    d["denoise"] = Quote(o.denoise);
    d["denoiseQuality"] = Quote(prism::device::ToString(o.denoiseSettings.quality));
    d["denoisePrefilter"] = Bool(o.denoiseSettings.prefilter);
    d["denoiseMemoryBudgetMiB"] = std::to_string(o.denoiseSettings.memoryBudgetMiB);
    d["denoiseHdr"] = Bool(o.denoiseSettings.hdr);
    d["debugContributions"] = std::to_string(o.contributions);
    d["neeProbabilityMin"] = Number(o.nee.probabilityMin);
    d["neeFromDepth"] = std::to_string(o.nee.fromDepth);
    d["spatialLights"] = Bool(o.nee.spatialLights);
    d["allLights"] = Bool(o.nee.allLights);
    d["mediumGuiding"] = Bool(o.nee.mediumGuiding);
    d["emissiveSphereNee"] = Bool(o.nee.emissiveSphereNee);
    d["separateDome"] = Bool(o.nee.separateDome);
    d["rouletteMode"] = std::to_string(o.nee.rouletteMode);
    d["sobolGroups"] = std::to_string(o.nee.sobolGroups);
    d["domeFolding"] = Bool(o.nee.domeFolding);
    d["mnee"] = Quote(prism::MneeModeName(o.nee.mnee));
    d["causticPass"] = Quote(prism::CausticPassModeName(o.nee.causticPass));
    d["ocioConfig"] = Quote(o.color.config);
    d["workingSpace"] = Quote(o.color.workingSpace);
    d["display"] = Quote(o.color.display);
    d["view"] = Quote(o.color.view);
    d["renderingColorSpace"] = Quote(o.color.renderingColorSpace);
    d["outputSpace"] = Quote(o.color.outputSpace);
    std::string aovs = "[";
    for (size_t i = 0; i < o.materialAovs.size(); ++i)
        aovs += (i ? ", [" : "[") + Quote(o.materialAovs[i].name) + ", " + Quote(o.materialAovs[i].source) + "]";
    d["materialAovs"] = aovs + "]";
    d["backdrop"] = Quote(prism::BackdropStyleName(o.backdrop));
    d["backdropShape"] = Quote(prism::BackdropShapeName(o.backdropShape));
    d["backdropLightBounce"] = Quote(prism::BackdropLightBounceName(o.backdropLightBounce));
    d["backdropUpAxis"] = o.backdropUpAxis ? Quote(prism::UpAxisName(*o.backdropUpAxis)) : "null";
    d["backdropAzimuth"] = Number(o.backdropAzimuth);
    d["backdropBounds"] = o.backdropBounds
        ? "[" + Number(o.backdropBounds->min[0]) + ", " + Number(o.backdropBounds->min[1]) + ", " +
              Number(o.backdropBounds->min[2]) + ", " + Number(o.backdropBounds->max[0]) + ", " +
              Number(o.backdropBounds->max[1]) + ", " + Number(o.backdropBounds->max[2]) + "]"
        : "null";
    std::string attributes = "[";
    for (size_t i = 0; i < o.oiioAttributes.size(); ++i) {
        auto const &attribute = o.oiioAttributes[i];
        std::string value = std::visit(
            [](auto const &v) {
                if constexpr (std::is_same_v<std::decay_t<decltype(v)>, std::string>) return Quote(v);
                else return Number(double(v));
            },
            attribute.value);
        attributes += (i ? ", [" : "[") + Quote(attribute.name) + ", " + value + "]";
    }
    d["oiioAttributes"] = attributes + "]";
    return d;
}

std::string Object(std::map<std::string, std::string> const &values)
{
    std::string out = "{";
    for (auto const &[key, value] : values) out += (out.size() > 1 ? ", " : "") + Quote(key) + ": " + value;
    return out + "}";
}

std::string ValueJson(VtValue const &value, std::string *type)
{
    if (value.IsHolding<bool>()) return *type = "bool", Bool(value.UncheckedGet<bool>());
    if (value.IsHolding<int>()) return *type = "int", std::to_string(value.UncheckedGet<int>());
    if (value.IsHolding<unsigned>()) return *type = "unsigned", std::to_string(value.UncheckedGet<unsigned>());
    if (value.IsHolding<float>()) return *type = "float", Number(value.UncheckedGet<float>());
    if (value.IsHolding<double>()) return *type = "double", Number(value.UncheckedGet<double>());
    if (value.IsHolding<std::string>()) return *type = "string", Quote(value.UncheckedGet<std::string>());
    if (value.IsHolding<TfToken>()) return *type = "token", Quote(value.UncheckedGet<TfToken>().GetString());
    *type = value.GetTypeName();
    return Quote(TfStringify(value));
}

// A setting's value of `type` from its text (the probes of tools/contract/).
VtValue TypedValue(std::string const &type, std::string const &text)
{
    if (type == "bool") return VtValue(text == "true");
    if (type == "int") return VtValue(std::stoi(text));
    if (type == "unsigned") return VtValue(unsigned(std::stoul(text)));
    if (type == "float") return VtValue(std::stof(text));
    if (type == "double") return VtValue(std::stod(text));
    if (type == "token") return VtValue(TfToken(text));
    return VtValue(text);
}

std::vector<std::string> SplitTabs(std::string const &line)
{
    std::vector<std::string> parts;
    std::string part;
    std::istringstream input(line);
    while (std::getline(input, part, '\t')) parts.push_back(part);
    return parts;
}

// `settings`: every setting the delegate describes, in its order.
int DumpSettings()
{
    PrismTaskDelegate delegate;
    std::cout << "[\n";
    bool first = true;
    for (auto const &descriptor : delegate.AllRenderSettingDescriptors()) {
        std::string type;
        const std::string value = ValueJson(descriptor.defaultValue, &type);
        std::cout << (first ? "" : ",\n") << "  {\"key\": " << Quote(descriptor.key.GetString())
                  << ", \"type\": " << Quote(type) << ", \"default\": " << value << "}";
        first = false;
    }
    std::cout << "\n]\n";
    return 0;
}

// `cli FILE`: a probe per line, tab-separated; prints a JSON object per line.
//   ARG\tARG...            : cli::parse and cli::validate over those arguments
//   @setting\tKEY\tTYPE\tVALUE\tARG... : the same arguments, then the
//                            RenderSettings prim's KEY = VALUE (cli::applyRenderSettings)
int DumpCli(std::string const &file)
{
    std::ifstream input(file);
    if (!input) {
        std::cerr << "cannot read " << file << '\n';
        return 1;
    }
    std::string line;
    while (std::getline(input, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::vector<std::string> parts = SplitTabs(line);
        std::string settingKey, settingType, settingValue;
        if (!parts.empty() && parts[0] == "@setting") {
            if (parts.size() < 4) {
                std::cerr << "bad probe: " << line << '\n';
                return 1;
            }
            settingKey = parts[1];
            settingType = parts[2];
            settingValue = parts[3];
            parts.erase(parts.begin(), parts.begin() + 4);
        }
        std::vector<std::string> args{"PrismRT"};
        args.insert(args.end(), parts.begin(), parts.end());
        std::vector<char *> argv;
        for (auto &arg : args) argv.push_back(arg.data());
        std::string error;
        std::map<std::string, std::string> described;
        try {
            cli::Options options = cli::parse(int(argv.size()), argv.data());
            if (!settingKey.empty()) {
                VtDictionary settings;
                settings[settingKey] = TypedValue(settingType, settingValue);
                cli::applyRenderSettings(settings, options);
            }
            cli::validate(options);
            described = Describe(options);
        } catch (std::exception const &e) {
            error = e.what();
        }
        std::cout << "{\"ok\": " << Bool(error.empty()) << ", \"error\": " << Quote(error)
                  << ", \"options\": " << Object(described) << "}\n";
    }
    return 0;
}

} // namespace

int RunContractDump(int argc, char **argv)
{
    try {
        const std::string what = argc > 2 ? argv[2] : "";
        if (what == "settings" && argc == 3) return DumpSettings();
        if (what == "cli" && argc == 4) return DumpCli(argv[3]);
        // The value of prism:device:settingDescriptors (the usdview
        // extension's settings window reads it).
        if (what == "setting-descriptors" && argc == 3) {
            std::cout << PrismTaskDelegate().SettingDescriptorsJson() << '\n';
            return 0;
        }
        std::cerr << "usage: contract-dump settings | contract-dump setting-descriptors | contract-dump cli PROBES\n";
        return 1;
    } catch (std::exception const &e) {
        std::cerr << "contract-dump: " << e.what() << '\n';
        return 1;
    }
}
