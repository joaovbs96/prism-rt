#pragma once

#include "captured_material.h"
#include "cache/policy.h"
#include "core/internal_export.h"
#include "hdmtlx_names.h"
#include "resolved_resource.h"
#include "udim_resource.h"
#include "material/materialx/mdl_generator.h"
#include "color/color_management.h"
#include "material/mdl/mdl_material.h"
#include "core/resource_limits.h"
#include <pxr/base/gf/vec3f.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/ar/resolverContextBinder.h>
#include <pxr/imaging/hdMtlx/hdMtlx.h>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <set>
#include <unordered_map>

namespace prism::materialx {

struct CompatibleBinding {
    PXR_NS::TfToken node, parameter;
    std::string uniform, type;
    // The uniform was folded into the prototype's program. The template then
    // serves only materials whose captured value equals foldedValue.
    bool folded = false;
    PXR_NS::VtValue foldedValue;
    // A texture that the prototype's program does not read (a surface input
    // without effect, such as an occlusion): it is resolved, but not bound.
    bool unread = false;
    // A texture the prototype declares tex::gamma_srgb (GeneratedUniform::srgb):
    // bound files are sRGB-encoded too, as the structure has the same colour
    // spaces.
    bool srgb = false;
};
struct CompatibleMaterialTemplate {
    mdl::Context* context = nullptr;
    std::string libraries, mdlPath;
    CapturedMaterialGraph structure;
    std::shared_ptr<MDLMaterial> prototype;
    std::vector<CompatibleBinding> bindings;
    // Every value the program can keep as an argument is one (the class
    // compile of an edited material), so no edit of them rejects a binding.
    bool editable = false;
};

inline bool IsCompatibleTemplateValue(const CapturedParameter& parameter) {
    const auto& value=parameter.data.value;
    const bool filename=parameter.name==PXR_NS::TfToken("file") ||
                        parameter.name==PXR_NS::TfToken("filename");
    return value.IsHolding<float>() || value.IsHolding<PXR_NS::GfVec3f>() ||
        (filename && (value.IsHolding<std::string>() ||
                      value.IsHolding<PXR_NS::SdfAssetPath>()));
}
inline bool IsCompatibleTemplateValue(const CapturedNode& node,
                                      const CapturedParameter& parameter) {
    // Authored defaults remain present in the captured USD graph even when a
    // connection supplies the input. Conversion removes those defaults, so
    // they cannot be generated arguments and must not participate in binding.
    if (std::any_of(node.connections.begin(), node.connections.end(),
        [&](const CapturedConnection& connection) {
            return connection.input == parameter.name && !connection.connections.empty();
        })) return false;
    const std::string type=node.type.GetString();
    const std::string name=parameter.name.GetString();
    if ((name=="file" || name=="filename") &&
        type.find("UsdUVTexture")==std::string::npos &&
        type.find("image_")==std::string::npos)
        return false;
    // A UsdUVTexture's wrap mode "black" converts to another mode for UDIM tiles
    // than for an image (ConvertWrapModes), so tiles stay structural there.
    if (name=="file" && type.find("UsdUVTexture")!=std::string::npos &&
        CapturedFile(parameter.data.value).find("<UDIM>")!=std::string::npos &&
        std::any_of(node.parameters.begin(),node.parameters.end(),[](const CapturedParameter& p) {
            const auto& mode=p.data.value;
            return (p.name==PXR_NS::TfToken("wrapS") || p.name==PXR_NS::TfToken("wrapT")) &&
                ((mode.IsHolding<PXR_NS::TfToken>() && mode.UncheckedGet<PXR_NS::TfToken>()==PXR_NS::TfToken("black")) ||
                 (mode.IsHolding<std::string>() && mode.UncheckedGet<std::string>()=="black"));
        })) return false;
    // DocumentLoader may force SSS to zero (PRISM_SSS_FALLBACK). Keeping the
    // authored value structural prevents a bound variant from bypassing that
    // preprocessing rule.
    if ((type.find("standard_surface")!=std::string::npos && name=="subsurface") ||
        (type.find("open_pbr_surface")!=std::string::npos && name=="subsurface_weight"))
        return false;
    // DocumentLoader converts a colour-space-tagged constant on a uniform
    // colour input into the working space (ConvertUniformColors in
    // repairs/value_types.cpp), so the prototype's argument holds the converted colour; a
    // bound variant would bind its authored one. Such values stay structural.
    // gltf_pbr's attenuation_color is the library's only uniform color3 input
    // (materialx_loader_uniform_color checks); the color4 ones are never
    // template values.
    if (type.find("gltf_pbr")!=std::string::npos && name=="attenuation_color" &&
        !parameter.data.colorSpace.IsEmpty())
        return false;
    // DocumentLoader couples the reflection and transmission of transmissive
    // surfaces whose lobes agree (CoupleTransmissionFresnel in repairs/dielectric.cpp);
    // the weight and the inputs it checks stay structural, so a variant never
    // binds onto a prototype coupled (or not) for its seed's values.
    // (Tints choose between a plain and a split coupling; roughness, IORs and
    // the coat's weight and roughness whether a smooth coat becomes a Fresnel
    // layer.)
    struct Coupling { const char* type; const char* weight; std::initializer_list<const char*> inputs; };
    static const Coupling couplings[] = {
        {"open_pbr_surface", "transmission_weight",
         {"specular_color", "thin_film_weight", "transmission_color", "transmission_depth", "specular_roughness",
          "coat_weight", "coat_roughness", "coat_ior", "specular_ior"}},
        {"standard_surface", "transmission",
         {"specular", "specular_color", "transmission_color", "transmission_extra_roughness", "thin_film_thickness",
          "specular_roughness", "coat", "coat_roughness", "coat_IOR", "specular_IOR"}},
        {"gltf_pbr", "transmission",
         {"base_color", "specular", "specular_color", "iridescence", "roughness", "clearcoat", "clearcoat_roughness", "ior"}},
    };
    // DocumentLoader rewrites a UsdPreviewSurface with opacity below one
    // (CoupleUsdPreviewTransmission), and only when the inputs below allow
    // it: opacity always decides, the others while it is below one.
    // LamaDielectric is coupled when its two tints agree.
    if (type.find("UsdPreviewSurface")!=std::string::npos) {
        if (name=="opacity") return false;
        if (name=="opacityThreshold" || name=="roughness" || name=="metallic" || name=="clearcoat") {
            const PXR_NS::TfToken opacity("opacity");
            const bool connected=std::any_of(node.connections.begin(),node.connections.end(),
                [&](const CapturedConnection& c) { return c.input==opacity && !c.connections.empty(); });
            const auto found=std::find_if(node.parameters.begin(),node.parameters.end(),
                [&](const CapturedParameter& p) { return p.name==opacity; });
            if (connected || (found!=node.parameters.end() &&
                !(found->data.value.IsHolding<float>() && found->data.value.UncheckedGet<float>()>=1.0f)))
                return false;
        }
    }
    if (type.find("LamaDielectric")!=std::string::npos &&
        (name=="reflectionTint" || name=="transmissionTint"))
        return false;
    // DocumentLoader tints the EON compensation of an open_pbr_surface whose
    // base_diffuse_roughness is not a constant zero (CompensateOrenNayarEnergy
    // in repairs/energy.cpp): a zero roughness stays structural, so a rough variant
    // never binds onto the library's graph, nor a smooth one onto the repair.
    if (type.find("open_pbr_surface")!=std::string::npos && name=="base_diffuse_roughness" &&
        parameter.data.value.IsHolding<float>() && parameter.data.value.UncheckedGet<float>()==0.0f)
        return false;
    // DocumentLoader looks an anisotropic specular lobe's albedo up along the
    // outgoing direction (the specular-layering repair, repairs/coat_layering.cpp)
    // where the anisotropy is not a constant zero: a zero anisotropy stays
    // structural, so an anisotropic variant never binds onto the isotropic graph.
    if (((type.find("open_pbr_surface")!=std::string::npos && name=="specular_roughness_anisotropy") ||
         (type.find("standard_surface")!=std::string::npos && name=="specular_anisotropy")) &&
        parameter.data.value.IsHolding<float>() && parameter.data.value.UncheckedGet<float>()==0.0f)
        return false;
    // Values whose constant state adds or removes a part of the graph, and
    // with it a kernel feature: DocumentLoader gives a refracting gltf_pbr or
    // open_pbr_surface a wavelength-dependent IOR (repairs/dispersion.cpp)
    // only for a positive dispersion (OpenPBR: scale and Abbe number), treats a
    // gltf_pbr of zero thickness as a thin wall (repairs/gltf_pbr.cpp: no
    // refraction, no dispersion), and layers its medium only for a finite
    // attenuation distance. The disabling state stays structural, so a variant
    // without the part never binds onto a prototype with it (and the kernels'
    // dispersion or media feature), nor one with it onto a prototype without.
    // Likewise a gltf_pbr IOR of at most 1, for which DocumentLoader writes
    // specular 0 (gltf-pbr-unit-ior-specular, repairs/gltf_pbr.cpp).
    struct Switch { const char* type; const char* name; bool (*disables)(float); };
    static const Switch switches[] = {
        {"gltf_pbr", "dispersion", [](float v) { return !(v > 0.0f); }},
        {"gltf_pbr", "ior", [](float v) { return v <= 1.0f; }},
        {"gltf_pbr", "thickness", [](float v) { return v == 0.0f; }},
        {"gltf_pbr", "attenuation_distance", [](float v) { return !(v > 0.0f && v < 1e29f); }},
        {"open_pbr_surface", "transmission_dispersion_scale", [](float v) { return !(v > 0.0f); }},
        {"open_pbr_surface", "transmission_dispersion_abbe_number", [](float v) { return !(v > 0.0f); }},
    };
    for (auto const& s : switches)
        if (type.find(s.type)!=std::string::npos && name==s.name &&
            parameter.data.value.IsHolding<float>() && s.disables(parameter.data.value.UncheckedGet<float>()))
            return false;
    for (auto const& coupling : couplings) {
        if (type.find(coupling.type)==std::string::npos) continue;
        if (name==coupling.weight) return false;
        if (std::find_if(coupling.inputs.begin(),coupling.inputs.end(),
                [&](const char* input) { return name==input; })==coupling.inputs.end()) break;
        const PXR_NS::TfToken weight(coupling.weight);
        const bool connected=std::any_of(node.connections.begin(),node.connections.end(),
            [&](const CapturedConnection& c) { return c.input==weight && !c.connections.empty(); });
        const auto found=std::find_if(node.parameters.begin(),node.parameters.end(),
            [&](const CapturedParameter& p) { return p.name==weight; });
        if (connected || (found!=node.parameters.end() &&
            !(found->data.value.IsHolding<float>() && found->data.value.UncheckedGet<float>()==0.0f)))
            return false;
        break;
    }
    return IsCompatibleTemplateValue(parameter);
}

inline bool CompatibleTemplateStructure(CapturedMaterialGraph graph,
                                         CapturedMaterialGraph* structure) {
    if (!structure || graph.nodes.empty() || graph.terminals.empty()) return false;
    size_t values=0;
    for (auto& node : graph.nodes) for (auto& parameter : node.parameters) {
        if (!IsCompatibleTemplateValue(node,parameter)) continue;
        parameter.data.value=PXR_NS::VtValue(); ++values;
    }
    if (!values) return false;
    *structure=std::move(graph); return true;
}

inline bool BuildCompatibleBindings(const CapturedMaterialGraph& graph,
                                    const std::vector<GeneratedUniform>& uniforms,
                                    std::vector<CompatibleBinding>* bindings) {
    if (!bindings) return false;
    bindings->clear();
    const std::set<std::string> cutouts=CutoutFiles(graph);
    std::unordered_map<std::string,size_t> eligibleParameterCounts;
    for (const auto& node : graph.nodes) for (const auto& parameter : node.parameters)
        if (IsCompatibleTemplateValue(node,parameter))
            ++eligibleParameterCounts[parameter.name.GetString()];
    std::set<size_t> claimedUniforms;
    auto sourceOf=[](const CapturedNode& node) {
        return node.sourceName.IsEmpty() ? node.name : node.sourceName;
    };
    std::vector<PXR_NS::TfToken> sources;
    for (const auto& node : graph.nodes) sources.push_back(sourceOf(node));
    // The same naming the converted documents use (see hdmtlx_names.h).
    const auto shortNames=ShortHdMtlxNodeNames(sources);
    // DocumentLoader may have renamed a node (multi-output-node-names); a name
    // that two nodes could have identifies neither.
    std::unordered_map<std::string,int> nodeNames;
    for (const auto& source : sources) {
        const std::string name=HdMtlxNodeName(source.GetString(),shortNames);
        const std::string renamed=DocumentLoader::MultiOutputNodeName(name);
        ++nodeNames[name];
        if (renamed!=name) ++nodeNames[renamed];
    }
    for (const auto& node : graph.nodes) for (const auto& parameter : node.parameters) {
        if (!IsCompatibleTemplateValue(node,parameter)) continue;
        const std::string parameterName=parameter.name.GetString();
        const std::string mxNode=HdMtlxNodeName(sourceOf(node).GetString(),shortNames);
        std::vector<size_t> matches;
        auto matchNode=[&](const std::string& name) {
            const std::string exactSuffix="/"+name+"/"+parameterName;
            for (size_t i=0;i<uniforms.size();++i) {
                const auto& path=uniforms[i].path;
                if ((path==name+"/"+parameterName ||
                     (path.size()>=exactSuffix.size() && path.ends_with(exactSuffix))) &&
                    !claimedUniforms.contains(i))
                    matches.push_back(i);
            }
        };
        matchNode(mxNode);
        const std::string renamed=DocumentLoader::MultiOutputNodeName(mxNode);
        if (matches.empty() && renamed!=mxNode && nodeNames[renamed]==1) matchNode(renamed);
        // Some generators expose a direct interface port without its source
        // node component. This is safe only when both graph and generated
        // parameter name are globally unique.
        if (matches.empty() && eligibleParameterCounts[parameterName]==1) {
            const std::string suffix="/"+parameterName;
            for (size_t i=0;i<uniforms.size();++i) {
                const auto& path=uniforms[i].path;
                if (!claimedUniforms.contains(i) &&
                    (path==parameterName ||
                     (path.size()>=suffix.size() && path.ends_with(suffix))))
                    matches.push_back(i);
            }
        }
        if (matches.size()!=1) return false;
        const size_t index=matches.front();
        const auto& match=uniforms[index];
        if (match.name.empty()) return false;
        // Another material binds its files as its own network names them: the
        // prototype's document must agree about its cutout.
        if (match.type=="filename" && match.value &&
            prism::cache::IsCutoutFile(match.value->getValueString())!=cutouts.contains(CapturedFile(parameter.data.value)))
            return false;
        claimedUniforms.insert(index);
        CompatibleBinding binding{node.name,parameter.name,match.name,match.type};
        binding.srgb=match.srgb;
        bindings->push_back(std::move(binding));
    }
    return !bindings->empty();
}

inline const CapturedParameter* FindCapturedParameter(
    const CapturedMaterialGraph& graph, const CompatibleBinding& binding,
    const CapturedNode** owner, std::string* error) {
    const CapturedParameter* parameter=nullptr;
    for (const auto& node : graph.nodes) if (node.name==binding.node)
        for (const auto& candidate : node.parameters)
            if (candidate.name==binding.parameter) {
                if (parameter) { *error="ambiguous captured parameter"; return nullptr; }
                parameter=&candidate; if (owner) *owner=&node;
            }
    if (!parameter) *error="captured parameter is missing";
    return parameter;
}

// A folded program has baked in every generated uniform that is not one of its
// runtime parameters. Record the prototype's captured value for those bindings
// so a material with a different value can never reuse the program. Textures
// always stay arguments (CompileSpecification): one that is neither a parameter
// nor in foldedParameters is unread in every material with these folded values.
inline bool RecordFoldedBindings(const CapturedMaterialGraph& graph,
                                 const std::vector<mdl::CompiledProgram::Parameter>& parameters,
                                 const std::vector<std::string>& foldedParameters,
                                 std::vector<CompatibleBinding>* bindings) {
    if (!bindings) return false;
    for (auto& binding : *bindings) {
        if (std::any_of(parameters.begin(),parameters.end(),
                [&](const auto& parameter) { return parameter.name==binding.uniform; }))
            continue;
        if (binding.type=="filename" && !foldedParameters.empty() &&
            std::find(foldedParameters.begin(),foldedParameters.end(),binding.uniform)==foldedParameters.end()) {
            binding.unread=true;
            continue;
        }
        std::string error;
        const CapturedParameter* parameter=FindCapturedParameter(graph,binding,nullptr,&error);
        if (!parameter || parameter->data.value.IsEmpty()) return false;
        binding.folded=true;
        binding.foldedValue=parameter->data.value;
    }
    return true;
}

struct CompatibleBindResult {
    std::shared_ptr<MDLMaterial> material;
    uint64_t bytesRead = 0;
    std::string error;
    // Every folded (node, parameter) whose captured value differs from the
    // template's; a recompile keeping them lets later edits bind again.
    std::vector<std::pair<PXR_NS::TfToken, PXR_NS::TfToken>> differingValues;
};

inline CompatibleBindResult BindCompatibleTemplate(
    const CompatibleMaterialTemplate& prepared,
    const CapturedMaterialGraph& graph, mdl::Context& context,
    const PXR_NS::ArResolverContext& resolverContext,
    const std::string& sourceVersion, const std::filesystem::path& cacheDir,
    prism::VaryingEmitterSignal* varyingEmitters = nullptr,
    prism::color::UntaggedColorPolicy untaggedColors = prism::color::kDefaultUntaggedColorPolicy) {
    CompatibleBindResult result;
    if (!prepared.prototype || !prepared.prototype->is_valid()) {
        result.error="template prototype expired"; return result;
    }
    // The program computes with the prototype's folded values; binding any
    // other value would silently render a different material. Reject before
    // any SDK or resource work, reporting every differing value.
    for (const auto& binding : prepared.bindings) {
        if (!binding.folded) continue;
        const CapturedParameter* parameter=
            FindCapturedParameter(graph,binding,nullptr,&result.error);
        if (!parameter) { result.differingValues.clear(); return result; }
        if (parameter->data.value!=binding.foldedValue)
            result.differingValues.emplace_back(binding.node,binding.parameter);
    }
    if (!result.differingValues.empty()) {
        result.error="folded template parameters differ:";
        for (const auto& [node,parameter] : result.differingValues)
            result.error+=" "+node.GetString()+"."+parameter.GetString();
        return result;
    }
    prism::PreparationAdmission::Reservation admission(
        prism::PreparationAdmission::Shared(),prism::kMaterialBindReservationBytes);
    auto scope=mi::base::make_handle(context.get_database()->get_global_scope());
    auto transaction=mi::base::make_handle(scope ? scope->create_transaction() : nullptr);
    mi::base::Handle<mi::neuraylib::IValue_factory> values;
    if (transaction) values=context.get_factory()->create_value_factory(transaction.get());
    mi::base::Handle<mi::neuraylib::IValue_list> overrides;
    if (values) overrides=values->create_value_list();
    if (!transaction || !values || !overrides) {
        result.error="cannot create template binding transaction"; return result;
    }
    // The files this material reads under their marked name (cutout_textures.h).
    const std::set<std::string> cutouts=CutoutFiles(graph);
    for (const auto& binding : prepared.bindings) {
        if (binding.folded) continue;
        const CapturedNode* capturedNode=nullptr;
        const CapturedParameter* parameter=
            FindCapturedParameter(graph,binding,&capturedNode,&result.error);
        if (!parameter) return result;
        mi::base::Handle<mi::neuraylib::IValue> value;
        const auto& source=parameter->data.value;
        if (source.IsHolding<float>()) value=values->create_float(source.UncheckedGet<float>());
        else if (source.IsHolding<int>()) value=values->create_int(source.UncheckedGet<int>());
        else if (source.IsHolding<bool>()) value=values->create_bool(source.UncheckedGet<bool>());
        else if (source.IsHolding<PXR_NS::GfVec3f>() && binding.type=="color3") {
            auto color=source.UncheckedGet<PXR_NS::GfVec3f>();
            const std::string type=capturedNode ? capturedNode->type.GetString() : "";
            const std::string name=parameter->name.GetString();
            // As ClampStandardSurfaceConductor clamps the value in place: an
            // untagged colour is in the space the loader reads it in.
            const std::string space=parameter->data.colorSpace.IsEmpty()
                ? std::string(prism::color::UntaggedColorSpace(prism::color::UntaggedColorInput::MaterialColor,
                                                               untaggedColors))
                : parameter->data.colorSpace.GetString();
            if (type.find("standard_surface")!=std::string::npos &&
                (name=="base_color" || name=="specular_color") &&
                (space.empty() || space=="none" || space=="lin_rec709"))
                for (int i=0;i<3;++i) color[i]=std::clamp(color[i],0.0f,0.9999f);
            value=values->create_color(color[0],color[1],color[2]);
        } else if (source.IsHolding<PXR_NS::GfVec3f>() && binding.type=="vector3") {
            const auto vector=source.UncheckedGet<PXR_NS::GfVec3f>();
            mi::base::Handle<mi::neuraylib::IType_factory> types(
                values->get_type_factory());
            mi::base::Handle<const mi::neuraylib::IType_float> scalar(
                types ? types->create_float() : nullptr);
            mi::base::Handle<const mi::neuraylib::IType_vector> vectorType(
                types && scalar ? types->create_vector(scalar.get(),3) : nullptr);
            mi::base::Handle<mi::neuraylib::IValue_vector> vectorValue(
                vectorType ? values->create_vector(vectorType.get()) : nullptr);
            bool valid=bool(vectorValue);
            for (mi::Size i=0; valid && i<3; ++i) {
                mi::base::Handle<mi::neuraylib::IValue_float> component(
                    values->create_float(vector[static_cast<int>(i)]));
                valid=component && vectorValue->set_value(i,component.get())==0;
            }
            if (!valid) { result.error="cannot create vector3 template argument"; return result; }
            value=vectorValue;
        } else if ((source.IsHolding<std::string>() ||
                    source.IsHolding<PXR_NS::SdfAssetPath>()) && binding.type=="filename") {
            PXR_NS::ArResolverContextBinder binder(resolverContext);
            // tex::gamma_srgb's effective gamma, which the texture runtime
            // prepares as the sRGB transfer (prism::MdlTexturePrepareOptions).
            const float gamma=binding.srgb ? 2.2f : 1.0f;
            std::string path;
            if (source.IsHolding<std::string>()) path=source.UncheckedGet<std::string>();
            else {
                const auto& asset=source.UncheckedGet<PXR_NS::SdfAssetPath>();
                path=asset.GetResolvedPath().empty()?asset.GetAssetPath():asset.GetResolvedPath();
            }
            if (path.find("<UDIM>") != std::string::npos) {
                std::string authored=path, resolvedPattern;
                if (source.IsHolding<PXR_NS::SdfAssetPath>()) {
                    const auto& asset=source.UncheckedGet<PXR_NS::SdfAssetPath>();
                    authored=asset.GetAssetPath(); resolvedPattern=asset.GetResolvedPath();
                }
                std::string extension=Utf8(Utf8Path(authored).extension());
                auto family=PrepareMaterialUdimResource(authored,resolvedPattern,
                    resolverContext,sourceVersion,cacheDir,extension);
                if (family.mdlPath.empty()) {
                    result.error="template UDIM family could not be enumerated"; return result;
                }
                result.bytesRead+=family.bytesRead;
                if (cutouts.contains(path)) {
                    family.mdlPath=PublishCutoutResource(cacheDir,family.mdlPath);
                    if (family.mdlPath.empty()) { result.error="cannot publish a cutout texture"; return result; }
                }
                value=context.get_factory()->create_texture(transaction.get(),
                    family.mdlPath.c_str(),mi::neuraylib::IType_texture::TS_2D,
                    gamma,nullptr,true,nullptr);
                if (!value ||
                    (!binding.unread && overrides->add_value(binding.uniform.c_str(),value.get())!=0)) {
                    result.error="cannot create template UDIM argument override"; return result;
                }
                continue;
            }
            const auto resolved=PXR_NS::ArGetResolver().Resolve(path);
            if (resolved.empty()) { result.error="template texture did not resolve"; return result; }
            std::string extension=Utf8(Utf8Path(path).extension());
            if (extension.empty()) extension=".bin";
            MaterialResourceResult resource;
            try { resource=PrepareMaterialResource(
                resolved,resolverContext,sourceVersion,cacheDir,extension); }
            catch (const std::exception& error) { result.error=error.what(); return result; }
            if (!resource.resource) { result.error="template texture preparation failed"; return result; }
            result.bytesRead+=resource.bytesRead;
            // A texture served from memory keeps its session folder (cache::SessionDirectory).
            const std::filesystem::path& artifact=resource.resource->path;
            std::string absolute="/"+(prism::cache::InSessionDirectory(artifact)
                ? Utf8Generic(artifact.parent_path().filename()/artifact.filename())
                : Utf8Generic(artifact.filename()));
            if (cutouts.contains(path)) {
                absolute=PublishCutoutResource(cacheDir,absolute);
                if (absolute.empty()) { result.error="cannot publish a cutout texture"; return result; }
            }
            value=context.get_factory()->create_texture(transaction.get(),absolute.c_str(),
                mi::neuraylib::IType_texture::TS_2D,gamma,nullptr,true,nullptr);
        } else { result.error="unsupported template parameter type"; return result; }
        if (!value || (!binding.unread && overrides->add_value(binding.uniform.c_str(),value.get())!=0)) {
            result.error="cannot create template argument override"; return result;
        }
    }
    mdl::BackendCompiler backend(context);
    auto bound=backend.bind_arguments(prepared.prototype->get_target_code(),
                                      overrides.get(),transaction.get());
    transaction->commit(); transaction.reset();
    if (!bound.success) { result.error=bound.error_message; return result; }
    result.material=std::make_shared<MDLMaterial>(std::move(bound), varyingEmitters);
    return result;
}

class CompatibleTemplateRegistry {
public:
    // One per process, in the USD module (src/usd/usd_module_state.cpp).
    PRISM_USD_INTERNAL_API static CompatibleTemplateRegistry& Shared();
    // materialIdentity (MaterialSettings::Identity): compiled code holds the
    // working space's colour transforms. scope: the association scope (a
    // render delegate, a scene load) that published the template; another
    // scope's template keeps other values as arguments, and binding it would
    // make a scene's programs depend on what rendered before it.
    bool find(mdl::Context* context, const std::string& libraries,
              const std::string& mdlPath,
              const CapturedMaterialGraph& structure,
              const std::string& materialIdentity,
              CompatibleMaterialTemplate* result, bool editable = false,
              uint64_t scope = 0) const {
        const std::string& color=materialIdentity;
        std::lock_guard lock(m_mutex);
        for (auto it = m_entries.rbegin(); it != m_entries.rend(); ++it) {
            auto prototype=it->prototype.lock();
            if (it->context == context && it->libraries == libraries && it->color == color &&
                it->mdlPath == mdlPath && it->editable == editable && it->scope == scope &&
                it->structure == structure && prototype && prototype->is_valid()) {
                *result = {it->context,it->libraries,it->mdlPath,it->structure,
                           std::move(prototype),it->bindings,it->editable};
                return true;
            }
        }
        return false;
    }
    // A template is only reusable if bind_arguments can write its bindings:
    // every bound uniform (passed to bind_arguments unchanged) must be a
    // parameter of the compiled program, which then needs a class argument
    // block. A folded binding is instead checked against its recorded value.
    static bool IsBindable(const CompatibleMaterialTemplate& entry) {
        if (!entry.prototype || !entry.prototype->is_valid()) return false;
        const auto& target=entry.prototype->get_target_code();
        if (!target.binding || !target.program || !target.program->target_code) return false;
        const bool bindsArguments=std::any_of(entry.bindings.begin(),entry.bindings.end(),
            [](const CompatibleBinding& binding) { return !binding.folded && !binding.unread; });
        if (bindsArguments && (!target.binding->argument_block ||
            target.program->target_code->get_argument_block_count()==0)) return false;
        const auto& parameters=target.program->parameters;
        return std::all_of(entry.bindings.begin(),entry.bindings.end(),
            [&](const CompatibleBinding& binding) {
                if (binding.folded) return !binding.foldedValue.IsEmpty();
                if (binding.unread) return true;
                return std::any_of(parameters.begin(),parameters.end(),
                    [&](const auto& parameter) { return parameter.name==binding.uniform; });
            });
    }
    void publish(CompatibleMaterialTemplate entry, const std::string& materialIdentity, uint64_t scope = 0) {
        if (!IsBindable(entry)) return;
        const std::string& color=materialIdentity;
        std::lock_guard lock(m_mutex);
        std::erase_if(m_entries, [&](const auto& old) {
            return old.context == entry.context && old.libraries == entry.libraries && old.color == color &&
                old.mdlPath == entry.mdlPath && old.editable == entry.editable &&
                old.scope == scope && old.structure == entry.structure;
        });
        if (m_entries.size() >= 512) m_entries.erase(m_entries.begin());
        m_entries.push_back({entry.context,std::move(entry.libraries),
            std::move(entry.mdlPath),std::move(entry.structure),entry.prototype,
            std::move(entry.bindings),color,entry.editable,scope});
    }
    void eraseContext(mdl::Context* context) {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_entries,
            [&](const auto& entry) { return entry.context == context; });
    }
    void clear() { std::lock_guard lock(m_mutex); m_entries.clear(); }
private:
    struct StoredTemplate {
        mdl::Context* context = nullptr;
        std::string libraries, mdlPath;
        CapturedMaterialGraph structure;
        std::weak_ptr<MDLMaterial> prototype;
        std::vector<CompatibleBinding> bindings;
        std::string color;
        bool editable = false;
        uint64_t scope = 0;
    };
    mutable std::mutex m_mutex;
    std::vector<StoredTemplate> m_entries;
};
}
