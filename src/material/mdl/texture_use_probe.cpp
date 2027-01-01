// MDLMaterial::textureUses: where a material reads its images, found by running
// its own code. Lookups at a fixed linear map of the texture coordinates show
// the same map at every probe; anything else (coordinates from the position,
// another primvar, a factor from one, a texture) differs between probes or has no
// differentials, and counts as unknown. Some probes may show no lookup at all, as
// an image that is clear outside [0, 1] is not read there: two that do are enough.

#include "material/mdl/gpu/program_traits.h"
#include "material/mdl/mdl_material.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

using Lookup = mdl::NativeTextureRuntime::Lookup;
using Maps = std::vector<std::array<float, 6>>;

constexpr size_t kMostMaps = 16; // of one image; more count as unknown

bool Same(std::array<float, 6> const& a, std::array<float, 6> const& b)
{
    float scale = 1.0f;
    for (size_t i = 0; i < 6; ++i) scale = std::max({scale, std::abs(a[i]), std::abs(b[i])});
    for (size_t i = 0; i < 6; ++i)
        if (!(std::abs(a[i] - b[i]) <= 1e-4f * scale)) return false;
    return true;
}

// What one probe saw of each resource.
struct Seen {
    Maps maps;
    bool other = false; // a lookup that is no map of the coordinates
};

void Add(std::vector<Seen>& seen, Lookup const& lookup, float u, float v)
{
    if (lookup.texture >= seen.size()) return;
    Seen& entry = seen[lookup.texture];
    const float a = lookup.dsdx, b = lookup.dsdy, c = lookup.dtdx, d = lookup.dtdy;
    const std::array<float, 6> map{a, b, lookup.s - a * u - b * v, c, d, lookup.t - c * u - d * v};
    const bool finite = std::all_of(map.begin(), map.end(), [](float x) { return std::isfinite(x); });
    if (lookup.partial || !finite || (a == 0.0f && b == 0.0f && c == 0.0f && d == 0.0f)) {
        entry.other = true;
        return;
    }
    if (std::none_of(entry.maps.begin(), entry.maps.end(), [&](auto const& known) { return Same(known, map); }))
        entry.maps.push_back(map);
    entry.other = entry.other || entry.maps.size() > kMostMaps;
}

bool SameMaps(Maps const& a, Maps const& b)
{
    return a.size() == b.size() && std::all_of(a.begin(), a.end(), [&](auto const& map) {
        return std::any_of(b.begin(), b.end(), [&](auto const& other) { return Same(map, other); });
    });
}

} // namespace

std::vector<MDLMaterial::TextureReads> MDLMaterial::probeTextures() const
{
    auto const& runtime = *m_target.binding->texture_runtime;
    auto const& functions = m_target.program->functions;
    auto const& code = *m_target.program->target_code;
    const auto missing = ~mi::Size(0);
    const size_t resources = runtime.resourceCount();

    struct Restore {
        mdl::NativeTextureRuntime::ThreadShading saved = mdl::NativeTextureRuntime::Thread();
        ~Restore() { mdl::NativeTextureRuntime::Thread() = saved; }
    } restore;

    auto probeHit = [](float u, float v, float place, bool filtered) {
        RTCRayHit miss{};
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit hit(miss);
        hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
        hit.tangent = Float3(1.0f, 0.0f, 0.0f);
        hit.u = u;
        hit.v = v;
        hit.p = Float3(place, 2.0f * place, -place);
        hit.d = Float3(0.0f, 0.0f, -1.0f);
        hit.o = hit.p - hit.d;
        hit.front_face = true;
        hit.texture_footprint = {1.0f, 0.0f, 0.0f, 1.0f, true, false, prism::TextureFiltering::Filtered};
        if (!filtered) hit.texture_footprint.filtering = prism::TextureFiltering::Bilinear;
        return hit;
    };
    // Every function of the program that may look a texture up; the BSDFs read
    // the results of its init.
    auto run = [&](RayHit const& hit, bool cutout, float value) {
        auto recorder = runtime.recorder();
        recorder.value = value;
        ShadingStateData ss;
        build_shading_state(hit, ss);
        const bool own = cutout && functions.cutout_only_function_index != missing;
        if (code.execute_init(own ? functions.cutout_init_function_index : functions.init_function_index, ss.base(),
                              recorder.handler(), m_target.argument_data()) != 0) return std::move(recorder.lookups);
        // The largest value one of these functions returns is a colour.
        alignas(16) mi::Float32 result[16] = {};
        auto call = [&](mi::Size index) {
            if (index != missing) code.execute(index, ss.base(), recorder.handler(), m_target.argument_data(), result);
        };
        if (cutout) {
            // Without a cutout program of its own the whole init runs for it, at
            // the finest levels.
            call(own ? functions.cutout_only_function_index : functions.cutout_opacity_function_index);
            return std::move(recorder.lookups);
        }
        for (mi::Size index : {functions.thin_walled_function_index, functions.ior_function_index,
                               functions.surface_emission_intensity_function_index,
                               functions.backface_emission_intensity_function_index,
                               functions.volume_absorption_function_index, functions.volume_scattering_function_index,
                               functions.volume_anisotropy_function_index})
            call(index);
        return std::move(recorder.lookups);
    };

    std::vector<Seen> first(resources);
    std::vector<bool> unknown(resources, false), finest(resources, false);
    std::vector<int> read(resources, 0); // the probes that show a map
    // An image that is clear outside its square shows a map only there: the
    // probes are close in the texture coordinates' first square and reach four
    // units from the origin, so that a second, larger square is not missed.
    constexpr int kNear = 16, kProbes = 112;
    for (int k = 0; k < kProbes; ++k) {
        // Even in both coordinates (the R2 sequence).
        const auto even = [&](float start, float step) { return std::fmod(start + step * float(k), 1.0f); };
        const float a = even(0.25f, 0.7548777f), b = even(0.5f, 0.5698403f);
        struct { float u, v, place, value; } const probe{
            k < kNear ? a : 8.0f * a - 4.0f, k < kNear ? b : 8.0f * b - 4.0f,
            float(k % 23 - 11), 0.2f + 0.6f * even(0.0f, 0.618034f)};
        std::vector<Seen> seen(resources);
        for (Lookup const& lookup : run(probeHit(probe.u, probe.v, probe.place, true), false, probe.value))
            Add(seen, lookup, probe.u, probe.v);
        for (size_t i = 0; i < resources; ++i) {
            if (seen[i].other) unknown[i] = true;
            if (seen[i].maps.empty()) continue;
            if (read[i]++ == 0) first[i] = std::move(seen[i]);
            else if (!SameMaps(first[i].maps, seen[i].maps)) unknown[i] = true;
        }
        if (constant_cutout()) continue;
        for (Lookup const& lookup : run(probeHit(probe.u, probe.v, probe.place, false), true, probe.value))
            if (lookup.texture < resources) finest[lookup.texture] = true;
    }
    // Coordinates that change with the position have differentials without the
    // texture coordinates' own.
    {
        RayHit hit = probeHit(0.25f, 0.5f, 1.0f, false);
        hit.dpdx = Float3(1.0f, 0.5f, 0.25f);
        hit.dpdy = Float3(0.25f, 1.0f, 0.5f);
        for (Lookup const& lookup : run(hit, false, 0.5f))
            if (lookup.texture < resources && (lookup.dsdx != 0.0f || lookup.dtdx != 0.0f || lookup.dsdy != 0.0f ||
                                               lookup.dtdy != 0.0f)) unknown[lookup.texture] = true;
    }

    // Materials that share a program also hold the images of the material it was
    // compiled for. Code reads an image that is in its body, or in the arguments.
    std::vector<bool> reached(resources, true);
    mi::base::Handle<mi::neuraylib::ITarget_value_layout const> layout(
        m_target.argument_data() ? code.get_argument_block_layout(0) : nullptr);
    if (layout) {
        for (size_t i = 0; i < resources; ++i)
            reached[i] = i < code.get_texture_count() && code.get_texture_is_body_resource(i);
        char const* arguments = m_target.argument_data()->get_data();
        prism::material::mdl_gpu::ForEachResource(
            layout.get(), mi::neuraylib::Target_value_layout_state(), size_t(m_target.argument_data()->get_size()),
            [&](mi::neuraylib::IValue::Kind kind, size_t offset) {
                mi::Uint32 index = 0;
                std::memcpy(&index, arguments + offset, sizeof(index));
                if (kind == mi::neuraylib::IValue::VK_TEXTURE && index < resources) reached[index] = true;
            });
    }

    using Kind = prism::TextureUse::Kind;
    std::vector<TextureReads> reads(resources);
    for (size_t i = 0; i < resources; ++i) {
        reads[i].kind = finest[i] ? Kind::Finest : unknown[i] || read[i] == 1 ? Kind::Unknown
            : read[i] == 0 ? Kind::Unseen : Kind::Mapped;
        reads[i].reached = reads[i].kind != Kind::Unseen || reached[i];
        if (reads[i].kind == Kind::Mapped) reads[i].maps = std::move(first[i].maps);
    }
    return reads;
}

std::vector<prism::TextureUse> MDLMaterial::textureUses() const
{
    std::vector<prism::TextureUse> uses;
    if (!m_valid || !m_target.program || !m_target.binding || !m_target.binding->texture_runtime) return uses;
    // The code and its arguments do not change: one probing serves every plan.
    std::call_once(m_textureReadsOnce, [&] { m_textureReads = probeTextures(); });
    for (size_t i = 1; i < m_textureReads.size(); ++i) {
        TextureReads const& reads = m_textureReads[i];
        if (!reads.reached) continue;
        const auto view = m_target.binding->texture_runtime->resource(i);
        for (auto const& [tile, image] : view.tiles) {
            prism::TextureUse use;
            use.image = image;
            use.kind = reads.kind;
            use.tiled = view.tiled;
            use.tileU = tile.first;
            use.tileV = tile.second;
            if (reads.kind != prism::TextureUse::Kind::Mapped) uses.push_back(use);
            else for (auto const& map : reads.maps) {
                use.map = map;
                uses.push_back(use);
            }
        }
    }
    return uses;
}
