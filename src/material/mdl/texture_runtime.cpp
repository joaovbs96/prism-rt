#include "texture_runtime.h"
#include "cache/policy.h"
#include "core/utf8_path.h"
#include "renderer/logger.h"
#include "material/program/texcoord_sets.h"

#include <mi/neuraylib/iimage.h>
#include <mi/neuraylib/itexture.h>
#include <tbb/parallel_for.h>

#include <algorithm>
#include <cstring>
#include <iostream>

namespace mdl {

NativeTextureRuntime::NativeTextureRuntime()
    : m_service(prism::TextureService::Acquire())
{ m_handler.vtable = &Vtable(); m_handler.owner=this; }

std::shared_ptr<NativeTextureRuntime> NativeTextureRuntime::CreateForTesting(
    const std::filesystem::path& image)
{
    auto result=std::shared_ptr<NativeTextureRuntime>(new NativeTextureRuntime);
    result->m_textures.resize(2);
    prism::TexturePrepareOptions options;
    options.unassociateAlpha=true;
    auto resource=result->m_service->prepare(image,options);
    if(!resource) return {};
    result->m_textures[1].tiles.emplace(std::pair{0,0},std::move(resource));
    return result;
}

NativeTextureRuntime::ResourceView NativeTextureRuntime::resource(size_t index) const
{
    ResourceView view;
    if (index >= m_textures.size()) return view;
    auto const& entry = m_textures[index];
    view.tiled = entry.tiled;
    view.tiles.assign(entry.tiles.begin(), entry.tiles.end());
    if (entry.dfData) {
        view.owner = entry.dfData;
        view.values = entry.dfData->values.data();
        view.width = entry.dfData->width;
        view.height = entry.dfData->height;
        view.depth = entry.dfData->depth;
        view.components = entry.dfData->components;
    }
    return view;
}

bool NativeTextureRuntime::PrepareDatabaseTexture(const char* dbName,
    mi::neuraylib::ITransaction* transaction, ResourceView* result, std::string* error)
{
    if (!dbName || !transaction || !result) {
        if (error) *error = "invalid texture request";
        return false;
    }
    mi::base::Handle<const mi::neuraylib::ITexture> texture(
        transaction->access<const mi::neuraylib::ITexture>(dbName));
    mi::base::Handle<const mi::neuraylib::IImage> image(texture
        ? transaction->access<const mi::neuraylib::IImage>(texture->get_image()) : nullptr);
    Texture entry;
    if (!prepareImage(texture.get(), image.get(), prism::TextureService::Acquire(),
                      entry, error)) return false;
    *result = {};
    result->tiled = entry.tiled;
    result->tiles.assign(entry.tiles.begin(), entry.tiles.end());
    return true;
}

bool NativeTextureRuntime::IsTexcoordPrimvarName(const char* name)
{
    return name && prism::material::TexcoordSetOfPrimvar(name)==0;
}

bool NativeTextureRuntime::IsCameraPositionName(const char* name)
{
    return name && std::strcmp(name,"CAMERA_POSITION")==0;
}

unsigned NativeTextureRuntime::DispersionWavelengthId(const mi::neuraylib::ITarget_code* code)
{
    for (mi::Size i=1; code && i<code->get_string_constant_count(); ++i)
        if (const char* name=code->get_string_constant(i); name && std::strcmp(name,prism::kDispersionWavelengthName)==0)
            return unsigned(i);
    return 0;
}

unsigned NativeTextureRuntime::OutgoingDirectionId(const mi::neuraylib::ITarget_code* code)
{
    for (mi::Size i=1; code && i<code->get_string_constant_count(); ++i)
        if (const char* name=code->get_string_constant(i); name && std::strcmp(name,prism::kOutgoingDirectionName)==0)
            return unsigned(i);
    return 0;
}

std::shared_ptr<NativeTextureRuntime> NativeTextureRuntime::clone() const
{
    auto copy=std::shared_ptr<NativeTextureRuntime>(new NativeTextureRuntime);
    copy->m_textures=m_textures;
    copy->m_texcoordSceneData=m_texcoordSceneData;
    copy->m_cameraPositionSceneData=m_cameraPositionSceneData;
    copy->m_sceneDataNames=m_sceneDataNames;
    copy->m_dispersionSceneData=m_dispersionSceneData;
    copy->m_outgoingSceneData=m_outgoingSceneData;
    return copy;
}

bool NativeTextureRuntime::prepareImage(const mi::neuraylib::ITexture* texture,
    const mi::neuraylib::IImage* image,
    const std::shared_ptr<prism::TextureService>& service,
    Texture& entry, std::string* fallbackReason)
{
    auto unsupported = [&](std::string reason) {
        if (fallbackReason) *fallbackReason = std::move(reason);
        return false;
    };
    if (!texture) return unsupported("missing texture database entry");
    if (!image) return unsupported("missing image database entry");
    if (image->is_animated()) return unsupported("animated texture");
    entry.tiled = image->is_uvtile();
    const mi::Size count = image->get_frame_length(0);
    struct Tile {
        int u = 0, v = 0;
        std::string filename;
        prism::TexturePrepareOptions options;
        std::shared_ptr<const prism::TextureResource> prepared;
        std::string error, refused;
    };
    std::vector<Tile> tiles(count);
    for (mi::Size tile = 0; tile < count; ++tile) {
        Tile& t = tiles[tile];
        if (image->get_uvtile_uv(0, tile, t.u, t.v) != 0)
            return unsupported("invalid UDIM tile coordinates");
        const char* filename = image->get_filename(0, tile);
        if (!filename || !*filename)
            return unsupported("texture without filesystem backing");
        t.filename = filename;
        t.options = prism::MdlTexturePrepareOptions(texture->get_effective_gamma(0, tile),
                                                    prism::cache::IsCutoutFile(t.filename));
    }
    // UDIM tiles are independent images; preparing them one after another
    // made a family's cold preparation the longest step of a scene load.
    // The service bounds how many cold preparations run at once.
    auto prepareTile = [&](Tile& t) {
        try {
            t.prepared = service->prepare(prism::Utf8Path(t.filename), t.options);
            if (!t.prepared) t.error = "texture preparation failed: " + t.filename;
        } catch (const prism::ImageTooLarge& error) {
            t.refused = error.reason;
        } catch (const std::exception& error) {
            t.error = error.what();
        }
    };
    if (tiles.size() > 1)
        tbb::parallel_for(size_t(0), tiles.size(), [&](size_t i) { prepareTile(tiles[i]); });
    else if (!tiles.empty())
        prepareTile(tiles.front());
    // A refused picture stays an invalid texture, like a file no reader takes:
    // the SDK's own texture handler would decode it at the size it claims.
    const bool anyRefused = std::any_of(tiles.begin(), tiles.end(), [](Tile const& t) { return !t.refused.empty(); });
    for (Tile& t : tiles) {
        if (anyRefused && t.refused.empty()) t.refused = std::move(t.error);
        else if (!t.error.empty()) return unsupported(t.error);
        if (!t.refused.empty()) {
            prism::logging::ReportProblem(t.filename, t.refused);
            continue;
        }
        entry.tiles.emplace(std::pair{t.u, t.v}, std::move(t.prepared));
    }
    if (tiles.empty()) return unsupported("texture has no image tiles");
    return true;
}

bool NativeTextureRuntime::PreflightArgumentResource(
    const mi::neuraylib::IValue_resource* resource,
    mi::neuraylib::ITransaction* transaction,
    ArgumentResourcePreflight& retained,
    std::string* fallbackReason)
{
    mi::base::Handle<const mi::neuraylib::IValue_texture> value(
        resource ? resource->get_interface<const mi::neuraylib::IValue_texture>() : nullptr);
    if (!value || !transaction) {
        if (fallbackReason) *fallbackReason = "invalid texture argument";
        return false;
    }
    const char* valueName = value->get_value();
    if (!valueName || !*valueName) return true; // MDL invalid resource index 0.
    if (value->get_selector() && *value->get_selector()) {
        if (fallbackReason) *fallbackReason = "texture selectors require SDK resource handler";
        return false;
    }
    mi::base::Handle<const mi::neuraylib::IType_texture> type(value->get_type());
    if (!type || type->get_shape() != mi::neuraylib::IType_texture::TS_2D) {
        if (fallbackReason) *fallbackReason = "authored non-2D texture requires SDK resource handler";
        return false;
    }
    const char *name=valueName;
    mi::base::Handle<const mi::neuraylib::ITexture> texture(
        name ? transaction->access<const mi::neuraylib::ITexture>(name) : nullptr);
    mi::base::Handle<const mi::neuraylib::IImage> image(
        texture ? transaction->access<const mi::neuraylib::IImage>(texture->get_image()) : nullptr);
    Texture entry;
    auto service = prism::TextureService::Acquire();
    if (!prepareImage(texture.get(), image.get(), service, entry, fallbackReason)) return false;
    for (const auto& [tile, prepared] : entry.tiles) retained.retained.push_back(prepared);
    return true;
}

mi::Uint32 NativeTextureRuntime::registerTexture(
    const mi::neuraylib::IValue_resource *resource,
    mi::neuraylib::ITransaction *transaction)
{
    mi::base::Handle<const mi::neuraylib::IValue_texture> value(
        resource ? resource->get_interface<const mi::neuraylib::IValue_texture>() : nullptr);
    if (!value || !transaction || (value->get_selector() && *value->get_selector())) return 0;
    mi::base::Handle<const mi::neuraylib::IType_texture> type(value->get_type());
    if (!type || type->get_shape()!=mi::neuraylib::IType_texture::TS_2D) return 0;
    const char *name=value->get_value();
    mi::base::Handle<const mi::neuraylib::ITexture> texture(
        name ? transaction->access<const mi::neuraylib::ITexture>(name) : nullptr);
    mi::base::Handle<const mi::neuraylib::IImage> image(
        texture ? transaction->access<const mi::neuraylib::IImage>(texture->get_image()) : nullptr);
    Texture entry;
    if (!prepareImage(texture.get(), image.get(), m_service, entry, nullptr)) return 0;
    m_textures.push_back(std::move(entry));
    return static_cast<mi::Uint32>(m_textures.size()-1);
}

std::shared_ptr<NativeTextureRuntime> NativeTextureRuntime::Create(
    const mi::neuraylib::ITarget_code *code,
    mi::neuraylib::ITransaction *transaction,std::string *fallbackReason)
{
    auto unsupported=[&](std::string reason)->std::shared_ptr<NativeTextureRuntime> {
        if(fallbackReason) *fallbackReason=std::move(reason);
        return {};
    };
    if (!code || !transaction) return unsupported("missing target or transaction");
    if (code->get_light_profile_count()>1) return unsupported("light-profile resource");
    if (code->get_bsdf_measurement_count()>1) return unsupported("measured-BSDF resource");
    auto result = std::shared_ptr<NativeTextureRuntime>(new NativeTextureRuntime);
    result->m_texcoordSceneData.assign(code->get_string_constant_count(), false);
    result->m_cameraPositionSceneData.assign(code->get_string_constant_count(), false);
    result->m_sceneDataNames.assign(code->get_string_constant_count(), std::string());
    for (mi::Size i=1; i<code->get_string_constant_count(); ++i) {
        result->m_texcoordSceneData[i]=IsTexcoordPrimvarName(code->get_string_constant(i));
        result->m_cameraPositionSceneData[i]=IsCameraPositionName(code->get_string_constant(i));
        if (const char* name=code->get_string_constant(i)) result->m_sceneDataNames[i]=name;
    }
    result->m_dispersionSceneData=DispersionWavelengthId(code);
    result->m_outgoingSceneData=OutgoingDirectionId(code);
    result->m_textures.resize(code->get_texture_count());
    for (mi::Size i=1; i<code->get_texture_count(); ++i) {
        const auto shape=code->get_texture_shape(i);
        if(shape==mi::neuraylib::ITarget_code::Texture_shape_bsdf_data) {
            mi::Size width=0,height=0,depth=0;const char* pixelType=nullptr;
            const float* data=code->get_texture_df_data(i,width,height,depth,pixelType);
            if(prism::logging::Debug("mdl"))
                std::cerr<<"MDL BSDF table "<<i<<" name="
                    <<(code->get_texture(i)?code->get_texture(i):"<null>")
                    <<" kind="<<unsigned(code->get_texture_df_data_kind(i))
                    <<" dimensions="<<width<<'x'<<height<<'x'<<depth
                    <<" pixel="<<(pixelType?pixelType:"<null>")
                    <<" payload="<<(data?"yes":"no")<<'\n';
            std::string tableError;
            result->m_textures[i].dfData=CopyDfData(
                code->get_texture_df_data_kind(i),width,height,depth,pixelType,data,&tableError);
            if(!result->m_textures[i].dfData)
                return unsupported("BSDF data resource "+std::to_string(i)+": "+tableError);
            continue;
        }
        if (shape != mi::neuraylib::ITarget_code::Texture_shape_2d)
            return unsupported("unsupported texture shape " + std::to_string(code->get_texture_shape(i)) +
                " at resource " + std::to_string(i));
        // Selector expressions require channel swizzling during preparation;
        // leave the complete target on the SDK handler until that is present.
        if (const char *selector=code->get_texture_selector(i); selector && *selector)
            return unsupported("texture selector: " + std::string(selector));
        const char *dbName=code->get_texture(i);
        mi::base::Handle<const mi::neuraylib::ITexture> texture(
            dbName ? transaction->access<const mi::neuraylib::ITexture>(dbName) : nullptr);
        if (!texture) return unsupported("missing texture database entry");
        mi::base::Handle<const mi::neuraylib::IImage> image(
            transaction->access<const mi::neuraylib::IImage>(texture->get_image()));
        std::string preparationError;
        if (!prepareImage(texture.get(), image.get(), result->m_service,
                          result->m_textures[i], &preparationError))
            return unsupported(std::move(preparationError));
    }
    return result;
}

} // namespace mdl
