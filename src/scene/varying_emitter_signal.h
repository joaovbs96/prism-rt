#pragma once

// A renderer's early notes about the scene it loads, made long before a
// device prepares the scene, so that the renderer's devices can start work
// the scene will need (the Vulkan device compiles the raygen shader variant
// it predicts from them while the materials still load):
// - some material emits with varying emission (Material::variesEmission),
//   noted as soon as the material is classified (Note);
// - a material's traits that select raygen variants: it may bound an
//   interior (nested dielectrics) or let shadow rays through (a cutout),
//   or emit (lights beside a dome: kernel features), noted as each material
//   is made (NoteMaterial), and each distinct MDL
//   program compiled (NoteProgram: their number decides the reorder mode);
// - what a front end knows of the scene before its materials compile
//   (SceneOutlook: lights, domes, spheres; NoteScene);
// - the render settings that select kernel features (SettingsOutlook:
//   culled back faces, texture streaming; NoteSettings).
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
    bool shapedLights = false;   // UsdLuxShapingAPI (or IES) on a light that is not distant
    bool texturedLights = false; // a rect light with a texture
    uint32_t domes = 0;
    uint32_t blackDomes = 0;     // of domes, those of no radiance (black colour or zero intensity)
    bool motion = false;         // motion blur over motion samples
    bool textures = false;       // dome or light textures (images besides the materials')
    bool volumes = false;        // density grids
    bool doubleSidedOnly = false; // known to have no single-sided geometry (nothing to cull)
    bool operator==(SceneOutlook const&) const = default;
};

// The render settings a front end knows before the scene's materials compile
// that select GPU kernel features. Kept apart from the scene outlook, which a
// loader replaces as it learns more of the scene.
struct SettingsOutlook {
    bool honorDoubleSided = false; // prism:geometry:honorDoubleSided (back faces of single-sided geometry culled)
    bool textureStreaming = true;  // prism:materials:textureStreaming
    bool operator==(SettingsOutlook const&) const = default;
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

    // Called for each material made: whether it may bound an interior
    // (MDLMaterial::mayEnterInterior) and whether it may let shadow rays
    // through (not proven opaque), and whether it is a thin wall shadow rays
    // cross (Material::thinTransmissive), and whether it may emit (constant
    // or varying emission: its triangles join the light table). Listeners run
    // when a trait is first seen.
    void NoteMaterial(bool mayEnterInterior, bool mayCutOut, bool thinWall = false, bool emits = false)
    {
        bool changed = false;
        if (mayEnterInterior) changed |= !m_interiors.exchange(true);
        if (mayCutOut) changed |= !m_cutouts.exchange(true);
        if (thinWall) changed |= !m_thinWalls.exchange(true);
        if (emits) changed |= !m_emitters.exchange(true);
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
    mutable std::mutex m_mutex;
    std::optional<SceneOutlook> m_scene;
    std::optional<SettingsOutlook> m_settings;
    std::set<std::string> m_programs;
    std::map<int, std::function<void()>> m_listeners;
    int m_nextToken = 1;
};

} // namespace prism
