// What GPU devices read of MDL materials (material/program/program_producers.h):
// program records, prepared program images and argument blocks with their
// resource indices, so the per-program layout is assembled without the SDK.

#include "material/program/program_producers.h"

#include "material/mdl/gpu/mdl_gpu_programs.h"
#include "material/mdl/gpu/program_traits.h"
#include "material/mdl/context.h"
#include "material/mdl/mdl_material.h"
#include "material/mdl/texture_runtime.h"

#include <cstring>
#include <map>

namespace prism::material {

namespace {

MDLMaterial const* AsMdl(Material const* material) { return dynamic_cast<MDLMaterial const*>(material); }

ProgramTextureRef TextureRefOf(mdl::NativeTextureRuntime::ResourceView const& view)
{
    ProgramTextureRef ref;
    if (view.values) ref.key.push_back(view.owner.get());
    for (auto const& [tile, resource] : view.tiles) ref.key.push_back(resource.get());
    if (view.values) {
        ref.texture.kind = MdlTexture::Kind::BsdfData;
        ref.texture.owner = view.owner; ref.texture.values = view.values;
        ref.texture.width = view.width; ref.texture.height = view.height;
        ref.texture.depth = view.depth; ref.texture.components = view.components;
    } else {
        ref.texture.kind = MdlTexture::Kind::Image;
        ref.texture.tiled = view.tiled;
        ref.texture.tiles = view.tiles;
    }
    return ref;
}

} // namespace

ProgramMaterial ProgramMaterialOf(Material const* material)
{
    auto const* mdl = AsMdl(material);
    if (!mdl) return ProgramMaterial::None;
    return mdl->is_valid() ? ProgramMaterial::Valid : ProgramMaterial::Invalid;
}

std::optional<float> ProgramConstantCutout(Material const* material)
{
    auto const* mdl = AsMdl(material);
    return mdl ? mdl->constant_cutout() : std::nullopt;
}

std::shared_ptr<const void> ProgramBindingOf(Material const* material)
{
    auto const* mdl = AsMdl(material);
    if (!mdl || !mdl->is_valid()) return nullptr;
    return mdl->get_target_code().binding;
}

void AddProgramShutdownHook(std::function<void()> hook)
{
    mdl::Context::add_shutdown_hook(std::move(hook));
}

ProgramSetMaterial ProgramSetMaterialOf(Material const* material)
{
    ProgramSetMaterial result;
    auto const* mdl = AsMdl(material);
    if (!mdl || !mdl->is_valid()) { result.error = kInvalidMdlMaterialError; return result; }
    auto const* program = mdl->get_target_code().program.get();
    if (!program || program->compiled_material_name.empty()) { result.error = "program has no compiled class"; return result; }
    if (program->builtin_resources) { result.error = "program uses the SDK resource handler"; return result; }
    result.owner = program->owner_identity;
    result.constantCutout = mdl->constant_cutout();
    result.reflectionOnly = mdl->reflectionOnly();
    result.refractionOnly = program->refraction_only;
    result.setsNormals = program->sets_normals;
    result.dispersive = mdl->dispersive();
    result.thinWall = mdl->thinTransmissive();
    result.mayMatchIndex = mdl->mayMatchIndex();
    result.smoothGlassIor = mdl->smoothGlassIor();
    result.diffuseEmission = mdl->diffuseEmission();
    result.smoothLobes = mdl->smoothLobes();
    result.smoothRefractionIor = mdl->smoothRefractionIor();
    result.smoothRefractionDispersion = mdl->smoothRefractionDispersion();
    result.variesEmission = mdl->variesEmission();
    result.mayEnterInterior = mdl->mayEnterInterior();
    return result;
}

bool ResolveProgramImages(void const* owner, std::vector<std::shared_ptr<const MdlProgramCode>> const& programs,
                          std::vector<std::vector<ProgramImage>>* images)
{
    auto const* context = static_cast<mdl::Context const*>(owner);
    bool stale = false;
    images->assign(programs.size(), {});
    mi::base::Handle<mi::neuraylib::IScope> scope(context->get_database()->get_global_scope());
    mi::base::Handle<mi::neuraylib::ITransaction> transaction(scope->create_transaction());
    for (size_t p = 0; p < programs.size(); ++p) {
        auto& row = (*images)[p];
        row.resize(programs[p]->textures.size());
        for (size_t t = 0; t < programs[p]->textures.size(); ++t) {
            auto const& texture = programs[p]->textures[t];
            if (!texture.image) continue;
            mdl::NativeTextureRuntime::ResourceView view;
            if (mdl::NativeTextureRuntime::PrepareDatabaseTexture(texture.name.c_str(), transaction.get(), &view,
                                                                  &row[t].error)) {
                row[t].resolved = true;
                row[t].ref = TextureRefOf(view);
            } else if (programs[p]->fromDisk) {
                mdl_gpu::MarkStale(context, programs[p]->classKey);
                stale = true;
            }
        }
    }
    transaction->commit();
    return !stale;
}

ProgramArguments ProgramArgumentsOf(Material const* material)
{
    ProgramArguments result;
    auto const* mdl = AsMdl(material);
    if (!mdl) return result;
    auto const& target = mdl->get_target_code();
    auto const* block = target.argument_data();
    if (!block || block->get_size() == 0) return result;
    result.bytes.assign(block->get_data(), block->get_data() + block->get_size());
    mi::base::Handle<mi::neuraylib::ITarget_value_layout const> layout(
        target.program->target_code->get_argument_block_layout(0));
    if (!layout) return result;
    auto const* runtime = target.binding ? target.binding->texture_runtime.get() : nullptr;
    std::map<uint32_t, ProgramTextureRef> prepared;
    mdl_gpu::ForEachResource(layout.get(), mi::neuraylib::Target_value_layout_state(), result.bytes.size(),
        [&](mi::neuraylib::IValue::Kind kind, size_t offset) {
            ArgumentResource resource;
            resource.offset = uint32_t(offset);
            std::memcpy(&resource.index, result.bytes.data() + offset, sizeof(resource.index));
            resource.usable = resource.index != 0 && kind == mi::neuraylib::IValue::VK_TEXTURE && runtime &&
                              resource.index < runtime->resourceCount();
            if (resource.usable) {
                auto [found, inserted] = prepared.try_emplace(resource.index);
                const auto view = runtime->resource(resource.index);
                if (inserted) found->second = TextureRefOf(view);
                resource.ref = found->second;
                if (view.invalid()) resource.index = 0;
            }
            result.resources.push_back(std::move(resource));
        });
    return result;
}

} // namespace prism::material
