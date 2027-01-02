#pragma once

// A renderer's early notes about the scene it loads, made long before a
// device prepares the scene, so that the renderer's devices can start work
// the scene will need (the Vulkan device compiles the raygen shader variant
// it predicts from them while the materials still load):
// - some material emits with varying emission (Material::variesEmission),
//   noted as soon as the material is classified (Note);
// - a material's traits that select raygen variants: it may bound an
//   interior (nested dielectrics) or let shadow rays through (a cutout),
//   or emit (lights beside a dome: kernel features), refract with dispersion
//   or be smooth glass, noted as each material
//   is made (NoteMaterial), and each distinct MDL
//   program compiled (NoteProgram: their number decides the reorder mode);
// - what a front end knows of the scene before its materials compile
//   (SceneOutlook: lights, domes, spheres; NoteScene);
// - the render settings that select kernel features (SettingsOutlook:
//   culled back faces, texture streaming, manifold estimation, the
//   transparent background; NoteSettings).
// The notes outlive the scene: a later scene of the renderer at worst costs a
// variant that goes unused; they never change an image. Each renderer has its
// own (RendererContext::varyingEmitters); materials note on the one in their
// MaterialSettings.

#include "core/load_profile.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace prism {

// What a front end knows of a scene before its materials are compiled: the
// scene-level inputs of the GPU kernel features (device/gpu/kernel_features.h).
// A guess: a wrong one only costs a shader compile.
struct SceneOutlook {
    bool spheres = false;        // analytic spheres
    bool curves = false;         // basis curves
    bool culling = false;        // prism:geometry:honorDoubleSided (some geometry may be single-sided)
    bool shadowLinks = false;    // shadow link collections (shadow rays then pass linked geometry)
    bool lightLinking = false;   // light or shadow link collections
    bool lightLobes = false;     // a light or dome whose diffuse or specular is not 1
    bool analyticLights = false; // UsdLux lights other than domes
    uint32_t litLights = 0;      // of them, those of some radiance
    bool areaLights = false;     // of them, a sphere, disk or rect light without a texture
    bool shapedLights = false;   // UsdLuxShapingAPI (or IES) on a light that is not distant
    bool texturedLights = false; // a rect light with a texture
    uint32_t domes = 0;
    uint32_t blackDomes = 0;     // of domes, those of no radiance (black colour or zero intensity)
    bool motion = false;         // motion blur over motion samples
    bool textures = false;       // dome or light textures (images besides the materials')
    bool volumes = false;        // density grids
    bool neutralBackdrop = false; // a studio backdrop that keeps bounced light neutral
    bool shadowCatchers = false; // objects marked as shadow catchers
    bool doubleSidedOnly = false; // known to have no single-sided geometry (nothing to cull)
    bool operator==(SceneOutlook const&) const = default;
};

// The render settings a front end knows before the scene's materials compile
// that select GPU kernel features. Kept apart from the scene outlook, which a
// loader replaces as it learns more of the scene.
struct SettingsOutlook {
    bool honorDoubleSided = false; // prism:geometry:honorDoubleSided (back faces of single-sided geometry culled)
    bool textureStreaming = true;  // prism:materials:textureStreaming
    bool mnee = true;              // prism:paths:mnee (manifold next-event estimation)
    bool hiddenDome = false;       // prism:domeLightCameraVisibility off (a transparent background)
    int textureSizeLimit = 0;      // the limit the renders have (prism:materials:textureSizeLimit, the viewport's)
    bool operator==(SettingsOutlook const&) const = default;
};

// A made material's traits that select raygen variants.
struct MaterialTraits {
    bool interior = false;          // may bound an interior (MDLMaterial::mayEnterInterior)
    bool cutout = false;            // may let shadow rays through (not proven opaque)
    bool thinWall = false;          // a thin wall shadow rays cross (Material::thinTransmissive)
    bool emits = false;             // constant or varying emission: its triangles join the light table
    bool connectedEmission = false; // of them, emission that manifold estimation connects (MneeLightsEligible)
    bool dispersive = false;        // Material::dispersive
    bool smoothGlass = false;       // Material::smoothGlassIor
};

class VaryingEmitterSignal {
public:
    // Notes of varying emission made so far.
    uint64_t Notes() const { return m_notes.load(); }

    // Called for each material that emits with varying emission; listeners
    // run on the calling thread.
    void Note()
    {
        if (m_notes.fetch_add(1) == 0) prism::load_profile::Mark("varying_emitter.first");
        notify();
    }

    // Called for each material made. Listeners run when a trait is first seen.
    void NoteMaterial(MaterialTraits const& traits)
    {
        bool changed = false;
        if (traits.interior) changed |= !m_interiors.exchange(true);
        if (traits.cutout) changed |= !m_cutouts.exchange(true);
        if (traits.thinWall) changed |= !m_thinWalls.exchange(true);
        if (traits.emits) changed |= !m_emitters.exchange(true);
        if (traits.connectedEmission) changed |= !m_connectedEmission.exchange(true);
        if (traits.dispersive) changed |= !m_dispersive.exchange(true);
        if (traits.smoothGlass) changed |= !m_smoothGlass.exchange(true);
        if (changed) notify();
    }

    // Called for each distinct MDL program (class) compiled, by identity:
    // counted, also when a device came too late to translate it early.
    // Listeners run for each new one.
    void NoteProgram(std::string const& identity)
    {
        {
            std::lock_guard lock(m_mutex);
            if (!m_programs.insert(identity).second) return;
        }
        notify();
    }

    // A front end's outlook of the scene it loads (the latest replaces the
    // earlier ones). Listeners run when it changed.
    void NoteScene(SceneOutlook const& outlook)
    {
        {
            std::lock_guard lock(m_mutex);
            if (m_scene && *m_scene == outlook) return;
            m_scene = outlook;
        }
        notify();
    }

    // A front end's render settings (the latest replace the earlier ones).
    // Listeners run when they changed.
    void NoteSettings(SettingsOutlook const& settings)
    {
        {
            std::lock_guard lock(m_mutex);
            if (m_settings && *m_settings == settings) return;
            m_settings = settings;
        }
        notify();
    }

    // The notes so far.
    struct Outlook {
        std::optional<SceneOutlook> scene; // none noted yet
        std::optional<SettingsOutlook> settings; // none noted yet
        bool interiors = false;            // some material may bound an interior
        bool cutouts = false;              // some material may let shadow rays through
        bool thinWalls = false;            // some material is a thin wall shadow rays cross
        bool emitters = false;             // some material may emit
        bool connectedEmission = false;    // some material's emission, by manifold estimation
        bool dispersive = false;           // some material refracts with dispersion
        bool smoothGlass = false;          // some material is smooth glass
        uint64_t varyingEmitters = 0;      // Notes()
        uint32_t programs = 0;             // distinct programs noted (NoteProgram)
    };
    Outlook Current() const
    {
        Outlook result;
        {
            std::lock_guard lock(m_mutex);
            result.scene = m_scene;
            result.settings = m_settings;
            result.programs = uint32_t(m_programs.size());
        }
        result.interiors = m_interiors.load();
        result.cutouts = m_cutouts.load();
        result.thinWalls = m_thinWalls.load();
        result.emitters = m_emitters.load();
        result.connectedEmission = m_connectedEmission.load();
        result.dispersive = m_dispersive.load();
        result.smoothGlass = m_smoothGlass.load();
        result.varyingEmitters = m_notes.load();
        return result;
    }

    // Subscribes to every kind of note; returns a token for Unsubscribe. A
    // listener should be cheap and idempotent.
    int Subscribe(std::function<void()> listener)
    {
        std::lock_guard lock(m_mutex);
        const int token = m_nextToken++;
        m_listeners.emplace(token, std::move(listener));
        return token;
    }

    void Unsubscribe(int token)
    {
        std::lock_guard lock(m_mutex);
        m_listeners.erase(token);
    }

private:
    void notify()
    {
        std::vector<std::function<void()>> call;
        {
            std::lock_guard lock(m_mutex);
            for (auto const& [token, listener] : m_listeners) call.push_back(listener);
        }
        for (auto const& listener : call) listener();
    }

    std::atomic<uint64_t> m_notes{0};
    std::atomic<bool> m_interiors{false}, m_cutouts{false}, m_thinWalls{false}, m_emitters{false};
    std::atomic<bool> m_connectedEmission{false}, m_dispersive{false}, m_smoothGlass{false};
    mutable std::mutex m_mutex;
    std::optional<SceneOutlook> m_scene;
    std::optional<SettingsOutlook> m_settings;
    std::set<std::string> m_programs;
    std::map<int, std::function<void()>> m_listeners;
    int m_nextToken = 1;
};

} // namespace prism
