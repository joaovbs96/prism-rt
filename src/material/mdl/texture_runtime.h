#pragma once

#include "texture/texture_service.h"
#include "core/internal_export.h"
#include "material/program/dispersion.h"
#include "material/program/outgoing_direction.h"

#include <mi/mdl_sdk.h>

#include <map>
#include <memory>
#include <atomic>
#include <utility>
#include <vector>
#include <filesystem>
#include <mutex>
#include <tuple>
#include <string>

namespace mdl {

// A surface point of a mesh and how to read its named primvars.
struct PrimvarContext {
    const void* mesh = nullptr;
    unsigned primitive = 0;
    float u = 0.0f, v = 0.0f;
    bool (*lookup)(const void* mesh, const char* name, unsigned primitive, float u, float v,
                   float* out, int count) = nullptr;
    // The screen differentials of (u, v): du/dx, dv/dx, du/dy, dv/dy (zero
    // when textures are not filtered), and the lookup that also returns the
    // primvar's differentials (dx, dy: count floats each).
    float derivatives[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    bool (*lookupDerivatives)(const void* mesh, const char* name, unsigned primitive, float u, float v,
                              float const derivatives[4], float* out, float* dx, float* dy, int count) = nullptr;
    // The placement's instance-rate primvars, read first.
    const void* instance = nullptr;
    bool (*instanceLookup)(const void* instance, const char* name, float* out, int count) = nullptr;
};

class PRISM_INTERNAL_API NativeTextureRuntime {
public:
    struct ArgumentResourcePreflight {
        // TextureService indexes prepared resources weakly. Retain successful
        // preparation until target translation and runtime construction have
        // consumed the same entries.
        std::vector<std::shared_ptr<const prism::TextureResource>> retained;
    };
    struct Handler : mi::neuraylib::Texture_handler_deriv_base {
        NativeTextureRuntime const *owner = nullptr;
    };
    // A 2D lookup the target code makes: the resource index, the coordinates
    // and their differentials as the code passes them (MDL's, t upwards).
    struct Lookup {
        unsigned texture = 0;
        float s = 0.0f, t = 0.0f;
        float dsdx = 0.0f, dtdx = 0.0f, dsdy = 0.0f, dtdy = 0.0f;
        // A single texel, or a part of the image.
        bool partial = false;
    };
    // The runtime's handler, except that 2D lookups are noted in `lookups` and
    // return `value` without reading the image, and that scene data other than the
    // texture coordinates is there and differs from its default by an amount that
    // depends on `value`. It refers to the runtime.
    struct Recorder : Handler {
        std::vector<Lookup> lookups;
        float value = 0.5f;
        mi::neuraylib::Texture_handler_base* handler()
        {
            return reinterpret_cast<mi::neuraylib::Texture_handler_base*>(static_cast<Handler*>(this));
        }
    };
    Recorder recorder() const;
    static std::shared_ptr<NativeTextureRuntime> Create(
        const mi::neuraylib::ITarget_code *code,
        mi::neuraylib::ITransaction *transaction,
        std::string *fallbackReason = nullptr);
    static bool PreflightArgumentResource(
        const mi::neuraylib::IValue_resource* resource,
        mi::neuraylib::ITransaction* transaction,
        ArgumentResourcePreflight& retained,
        std::string* fallbackReason = nullptr);
    std::shared_ptr<NativeTextureRuntime> clone() const;
    mi::Uint32 registerTexture(const mi::neuraylib::IValue_resource *resource,
                               mi::neuraylib::ITransaction *transaction);
    // Exercises the exact native callback path without requiring an MDL JIT.
    static std::shared_ptr<NativeTextureRuntime> CreateForTesting(
        const std::filesystem::path& image);
    static std::shared_ptr<NativeTextureRuntime> CreateDfDataForTesting(
        mi::neuraylib::Df_data_kind kind, mi::Size width, mi::Size height,
        mi::Size depth, const char* pixelType, const float* data);
    void lookupForTesting(float s,float t,float dsdx,float dtdx,
                          float dsdy,float dtdy,float out[4]) const;
    void lookupForTesting(float s,float t,float dsdx,float dtdx,
                          float dsdy,float dtdy,float out[4],
                          mi::neuraylib::Tex_wrap_mode wrapS,
                          mi::neuraylib::Tex_wrap_mode wrapT,
                          float const cropS[2],float const cropT[2]) const;
    void lookup3dForTesting(float s,float t,float r,float out[4],
                            mi::neuraylib::Tex_wrap_mode wrapS,
                            mi::neuraylib::Tex_wrap_mode wrapT,
                            mi::neuraylib::Tex_wrap_mode wrapR,
                            float const cropS[2],float const cropT[2],
                            float const cropR[2]) const;

    // Read-only view of one entry of the resource table (index 0 is the
    // invalid resource), for render devices that upload the same resources.
    struct ResourceView {
        bool tiled = false;
        // UDIM tile (u, v) -> prepared image; a single (0, 0) tile otherwise.
        std::vector<std::pair<std::pair<int,int>,
                              std::shared_ptr<const prism::TextureResource>>> tiles;
        // BSDF data table, when the resource is one; values are retained by owner.
        std::shared_ptr<const void> owner;
        const float* values = nullptr;
        size_t width = 0, height = 0, depth = 0, components = 0;
        // The invalid resource: also a texture whose pictures were all refused
        // (prism::ImageTooLarge), which keeps an index of its own.
        bool invalid() const { return !values && tiles.empty(); }
    };
    size_t resourceCount() const { return m_textures.size(); }
    // Whether a scene data lookup (MaterialX geompropvalue, UsdPrimvarReader)
    // names the texture coordinates: its id is a string constant of the target code.
    bool isTexcoordSceneData(unsigned id) const {
        return id < m_texcoordSceneData.size() && m_texcoordSceneData[id];
    }
    static bool IsTexcoordPrimvarName(const char* name);
    bool isCameraPositionSceneData(unsigned id) const {
        return id < m_cameraPositionSceneData.size() && m_cameraPositionSceneData[id];
    }
    static bool IsCameraPositionName(const char* name);
    // The string constant of target code that names the path's wavelength
    // (scene data prism::kDispersionWavelengthName, a dispersive material's
    // IOR); 0: the code reads none.
    static unsigned DispersionWavelengthId(const mi::neuraylib::ITarget_code* code);
    // The string constant naming the vertex's outgoing direction (scene data
    // prism::kOutgoingDirectionName, the layer-split repair's); 0: none.
    static unsigned OutgoingDirectionId(const mi::neuraylib::ITarget_code* code);
    // The point being shaded on this thread (MDLMaterial sets it with the
    // shading state and before each BSDF call): the ray's origin (scene data
    // CAMERA_POSITION) and the surface point, for named primvar lookups.
    struct ThreadShading {
        float viewOrigin[3] = {0.0f, 0.0f, 0.0f};
        PrimvarContext primvarContext{};
        // The wavelength (micrometres) dispersive materials refract with
        // (prism::SetDispersionWavelength); 0: none, the lookup's default.
        float dispersionWavelength = 0.0f;
        // The most texels on the larger side of the images lookups read
        // (prism::SetThreadTextureSizeLimit); 0: no limit.
        int textureSizeLimit = 0;
        // The outgoing direction (k1) of the vertex being shaded: set with the
        // shading state and before each BSDF call; zero: none, the default.
        float outgoingDirection[3] = {0.0f, 0.0f, 0.0f};
        // The layer normals the adapt_normal hook returned while `capture` is
        // set (MDLMaterial's ShadingGeometry): the first one other than the
        // state's own, what the material set there, whether another one
        // differed from it, and whether one is nearer to the triangle's normal
        // than to the interpolated one.
        bool captureNormals = false;
        int capturedNormals = 0;
        bool capturedSeveral = false;
        bool capturedTriangle = false;
        float capturedNormal[3] = {0.0f, 0.0f, 0.0f};
        float capturedInput[3] = {0.0f, 0.0f, 0.0f};
        // The triangle's normal at the shaded point; the state's geometric
        // normal is the interpolated one.
        float geometryNormal[3] = {0.0f, 0.0f, 0.0f};
        // While set, ShadingGeometry overrides the state's geometric normal,
        // and the one that mapped normals adapt to beside the triangle's is here.
        bool overridesGeometry = false;
        float shadingNormal[3] = {0.0f, 0.0f, 0.0f};
    };
    // The calling thread's: one thread-local in the core library, which
    // every module of the process sets and the compiled materials read.
    static ThreadShading& Thread();
    // MDL's adapt_normal hook (backend option use_renderer_adapt_normal): the
    // normal the material's init sets, adapted to the view from the thread's
    // viewOrigin (shaders/integrator/shading_normal.h).
    static void AdaptNormal(float out[3], mi::neuraylib::Shading_state_material_with_derivs const* state,
                            float const normal[3]);
    // A handler with only the adapt_normal entry, for target code that uses
    // the SDK's built-in texture runtime.
    static mi::neuraylib::Texture_handler_base* AdaptNormalHandler();
    // Scene data `id` (a string constant) of the current point into out[count].
    bool lookupPrimvar(unsigned id, float* out, int count) const {
        auto const& c = Thread().primvarContext;
        if (id >= m_sceneDataNames.size() || m_sceneDataNames[id].empty()) return false;
        if (id == m_dispersionSceneData) {
            const float wavelength = Thread().dispersionWavelength;
            if (!(wavelength > 0.0f)) return false;
            for (int i = 0; i < count; ++i) out[i] = wavelength;
            return true;
        }
        if (id == m_outgoingSceneData) {
            const float* k1 = Thread().outgoingDirection;
            if (k1[0] == 0.0f && k1[1] == 0.0f && k1[2] == 0.0f) return false;
            for (int i = 0; i < count; ++i) out[i] = i < 3 ? k1[i] : 0.0f;
            return true;
        }
        if (c.instance && c.instanceLookup && c.instanceLookup(c.instance, m_sceneDataNames[id].c_str(), out, count))
            return true;
        if (!c.mesh || !c.lookup) return false;
        return c.lookup(c.mesh, m_sceneDataNames[id].c_str(), c.primitive, c.u, c.v, out, count);
    }
    // lookupPrimvar with the value's screen differentials: those of a mesh
    // primvar over the triangle; zero for instance primvars and the wavelength.
    bool lookupPrimvarDerivatives(unsigned id, float* out, float* dx, float* dy, int count) const {
        auto const& c = Thread().primvarContext;
        for (int i = 0; i < count; ++i) dx[i] = dy[i] = 0.0f;
        if (id >= m_sceneDataNames.size() || m_sceneDataNames[id].empty()) return false;
        if (id == m_dispersionSceneData || id == m_outgoingSceneData) return lookupPrimvar(id, out, count);
        const char* name = m_sceneDataNames[id].c_str();
        if (c.instance && c.instanceLookup && c.instanceLookup(c.instance, name, out, count)) return true;
        if (!c.mesh) return false;
        if (!c.lookupDerivatives) return c.lookup && c.lookup(c.mesh, name, c.primitive, c.u, c.v, out, count);
        return c.lookupDerivatives(c.mesh, name, c.primitive, c.u, c.v, c.derivatives,
                                   out, dx, dy, count);
    }
    ResourceView resource(size_t index) const;
    // Prepares the 2D texture (or UDIM set) stored under a database name, as
    // the runtime does for the textures of its own target code.
    static bool PrepareDatabaseTexture(const char* dbName,
        mi::neuraylib::ITransaction* transaction, ResourceView* result,
        std::string* error = nullptr);

    mi::neuraylib::Texture_handler_base *handler() const {
        return const_cast<mi::neuraylib::Texture_handler_base *>(
            reinterpret_cast<mi::neuraylib::Texture_handler_base const *>(&m_handler));
    }

private:
    struct DfData {
        mi::neuraylib::Df_data_kind kind = mi::neuraylib::DFK_INVALID;
        size_t width = 0, height = 0, depth = 0, components = 0;
        std::string pixelType;
        std::vector<float> values;
    };
    struct Texture {
        bool tiled = false;
        std::map<std::pair<int,int>,
                 std::shared_ptr<const prism::TextureResource>> tiles;
        std::shared_ptr<const DfData> dfData;
    };
    static bool prepareImage(const mi::neuraylib::ITexture* texture,
        const mi::neuraylib::IImage* image,
        const std::shared_ptr<prism::TextureService>& service,
        Texture& result, std::string* fallbackReason);
    NativeTextureRuntime();
    std::shared_ptr<const prism::TextureResource> croppedResource(
        std::shared_ptr<const prism::TextureResource> const& source,
        float const cropS[2],float const cropT[2]) const;
    static mi::neuraylib::Texture_handler_deriv_vtable const &Vtable();
    static mi::neuraylib::Texture_handler_deriv_vtable const &RecordingVtable();
    static std::shared_ptr<const DfData> CopyDfData(
        mi::neuraylib::Df_data_kind kind, mi::Size width, mi::Size height,
        mi::Size depth, const char* pixelType, const float* data,
        std::string* error);

    Handler m_handler{};
    std::shared_ptr<prism::TextureService> m_service;
    std::vector<Texture> m_textures; // index 0 is invalid
    std::vector<bool> m_texcoordSceneData; // by string constant index
    std::vector<bool> m_cameraPositionSceneData;
    std::vector<std::string> m_sceneDataNames;  // by string constant index
    unsigned m_dispersionSceneData = 0;         // its string constant; 0: none
    unsigned m_outgoingSceneData = 0;           // likewise
    mutable std::atomic<bool> m_reportedLookupFailure{false};
    // Most graphs use a single constant crop. Keep a bounded set of prepared
    // crop views; no source pixel arrays survive preparation.
    using CropKey = std::tuple<const prism::TextureResource*,int,int,int,int>;
    struct CropEntry {
        std::shared_ptr<const prism::TextureResource> resource;
        uint64_t lastUse = 0;
    };
    mutable std::mutex m_cropMutex;
    mutable std::map<CropKey,CropEntry> m_crops;
    mutable uint64_t m_cropClock = 0;
};

} // namespace mdl
