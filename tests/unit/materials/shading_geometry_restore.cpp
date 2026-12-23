// The flat-surface override of a normal-mapped program's BSDF calls is undone
// on every way out of a BSDF query.
//
// MDLMaterial's ShadingGeometry (src/material/mdl/mdl_material_shading.h)
// sets the lobes' normal as the state's geometric one and marks the thread's
// adapt_normal hook to adapt against the real surface; the GPU programs do
// the same in shaders/gpu/gpu_mdl_shading.hlsl (gpu_mdl_shading_geometry,
// undone by gpu_mdl_restore_geometry). Left set, the state keeps the mapped
// normal for the vertex's next query, and the hook keeps adapting against a
// stale geometric normal at later vertices.
//
// - The CPU class restores in its destructor, so an early return restores:
//   checked here with a recorded normal and an early exit.
// - The GPU functions restore by hand. The HLSL source (argv[1]) is checked
//   for every function that calls gpu_mdl_shading_geometry: each return after
//   that call must follow a gpu_mdl_restore_geometry call in a block still
//   open at the return (the statement before it, or an earlier one of an
//   enclosing block). gpu_mdl_evaluate's return on libbsdf's NaN once skipped
//   it. A source check: the GPU path itself runs in the GPU tests only.
#include "material/mdl/mdl_material_shading.h"

#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL: %s\n", message.c_str());
    ++failures;
}

// An early exit while the override is active: returns whether it was active.
bool QueryWithEarlyExit(mi::neuraylib::Shading_state_material& state, const mi::Float32_3& k1,
                        const mi::Float32_3& mapped)
{
    ShadingGeometry geometry(true, state, state.geom_normal, k1, [&] {
        auto& thread = mdl::NativeTextureRuntime::Thread();
        thread.capturedNormals = 1;
        thread.capturedNormal[0] = mapped.x;
        thread.capturedNormal[1] = mapped.y;
        thread.capturedNormal[2] = mapped.z;
    });
    const bool active = state.geom_normal.x == mapped.x && state.geom_normal.y == mapped.y &&
                        state.geom_normal.z == mapped.z && mdl::NativeTextureRuntime::Thread().overridesGeometry;
    return active; // before any BSDF call, as a NaN result returns early
}

void CheckCpu()
{
    mi::neuraylib::Shading_state_material state{};
    state.geom_normal = mi::Float32_3(0.0f, 0.0f, 1.0f);
    const mi::Float32_3 mapped(0.6f, 0.0f, 0.8f);
    const mi::Float32_3 k1(0.0f, 0.0f, 1.0f);
    check(QueryWithEarlyExit(state, k1, mapped), "the CPU override was not active inside the query");
    check(state.geom_normal.x == 0.0f && state.geom_normal.y == 0.0f && state.geom_normal.z == 1.0f,
          "the CPU state kept the mapped normal after an early exit");
    check(!mdl::NativeTextureRuntime::Thread().overridesGeometry,
          "the CPU adapt_normal hook still adapts against the overridden normal after an early exit");
}

// A smoothed corner: the interpolated normal leans away from the triangle's and
// from the viewer. Which directions count, by the lobes' normal.
void CheckSmoothedCorner()
{
    const mi::Float32_3 geometric(0.0f, 0.0f, 1.0f), interpolated(-0.6f, 0.0f, 0.8f), k1(0.96f, 0.0f, 0.28f);
    const mi::Float32_3 above(-0.96f, 0.0f, 0.28f), between(-0.96f, 0.0f, -0.28f), awayFromBoth(0.0f, 0.0f, -1.0f);
    const auto record = [](const mi::Float32_3& mapped) {
        return [mapped] {
            auto& thread = mdl::NativeTextureRuntime::Thread();
            thread.capturedNormals = 1;
            thread.capturedNormal[0] = mapped.x;
            thread.capturedNormal[1] = mapped.y;
            thread.capturedNormal[2] = mapped.z;
        };
    };
    mi::neuraylib::Shading_state_material state{};
    state.normal = state.geom_normal = interpolated;
    {
        // The interpolated normal: the state and the BSDFs as they are.
        const ShadingGeometry geometry(true, state, geometric, k1, [] {});
        check(state.geom_normal.x == interpolated.x && geometry.allows(between) && geometry.allows(awayFromBoth),
              "lobes at the interpolated normal were overridden");
    }
    {
        // A map that restores the face: the triangle's surface counts.
        const ShadingGeometry geometry(true, state, geometric, k1, record(geometric));
        check(state.geom_normal.z == 1.0f, "the restored face is not the BSDFs' surface");
        check(geometry.allows(above) && geometry.allows(above, false), "a reflection above the face was rejected");
        check(!geometry.allows(above, true), "a reflection counted as a transmission");
    }
    {
        // Another normal that has the viewer above it: only the triangle has too.
        const mi::Float32_3 mapped(0.1961161f, 0.0f, 0.9805807f);
        const ShadingGeometry geometry(true, state, geometric, k1, record(mapped));
        check(geometry.allows(awayFromBoth) && !geometry.allows(mi::Float32_3(0.9950372f, 0.0f, -0.0995037f)),
              "a direction above the mapped normal and below the triangle counted");
    }
    {
        // A nearly flat map, seen from the interpolated normal's front: no less than no map.
        const mi::Float32_3 view(-0.6f, 0.0f, 0.8f), mapped(-0.6015995f, 0.0f, 0.7987980f);
        const ShadingGeometry geometry(true, state, geometric, view, record(mapped));
        check(geometry.allows(between, false), "a flat map lost a reflection below the triangle");
    }
    check(state.geom_normal.x == interpolated.x, "the CPU state kept a mapped normal");
}

// Two mapped normals at that corner, one near each surface, with the ray between
// the two surfaces: every lobe takes the triangle's.
void CheckTwoMaps()
{
    const float maps[2][3] = {{-0.5552f, 0.0f, 0.8317f}, {0.1f, 0.0f, 0.995f}};
    const mi::Float32_3 geometric(0.0f, 0.0f, 1.0f), interpolated(-0.6f, 0.0f, 0.8f), k1(0.96f, 0.0f, 0.28f);
    mi::neuraylib::Shading_state_material_with_derivs state{};
    state.normal = state.geom_normal = interpolated;
    auto& thread = mdl::NativeTextureRuntime::Thread();
    for (int i = 0; i < 3; ++i) thread.viewOrigin[i] = k1[i];
    // The cosine between a lobe's normal, as the hook returns it, and the viewer.
    const auto facing = [&](int map) {
        float n[3];
        mdl::NativeTextureRuntime::AdaptNormal(n, &state, maps[map]);
        return n[0] * k1.x + n[1] * k1.y + n[2] * k1.z;
    };
    for (int first = 0; first < 2; ++first) {
        const ShadingGeometry geometry(true, reinterpret_cast<mi::neuraylib::Shading_state_material&>(state), geometric,
                                       k1, [&] { facing(first); facing(1 - first); });
        check(state.geom_normal.z == 1.0f, "two maps seen between the surfaces do not take the triangle's");
        check(facing(0) > 0.0f && facing(1) > 0.0f, "a lobe faces away from the viewer beside another map");
    }
    // Seen from the front of both surfaces: the triangle's counts for the map near it, first or not, and both adapt
    // to it.
    const mi::Float32_3 front(0.6f, 0.0f, 0.8f);
    for (int i = 0; i < 3; ++i) thread.viewOrigin[i] = front[i];
    for (int first = 0; first < 2; ++first) {
        const ShadingGeometry geometry(true, reinterpret_cast<mi::neuraylib::Shading_state_material&>(state), geometric,
                                       front, [&] { facing(first); facing(1 - first); });
        check(state.geom_normal.z == 1.0f, "a map near the triangle's normal does not take its surface beside another");
        float n[3];
        mdl::NativeTextureRuntime::AdaptNormal(n, &state, maps[0]);
        check(2.0f * (n[0] * front.x + n[2] * front.z) * n[2] > front.z, "a lobe mirrors the viewer below the triangle");
    }
    check(state.geom_normal.x == interpolated.x, "the CPU state kept the triangle's normal");
}

// The source without comments, newlines kept (line numbers stay).
std::string StripComments(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size();) {
        if (text.compare(i, 2, "//") == 0) {
            while (i < text.size() && text[i] != '\n') ++i;
        } else if (text.compare(i, 2, "/*") == 0) {
            i += 2;
            while (i < text.size() && text.compare(i, 2, "*/") != 0) {
                if (text[i] == '\n') out += '\n';
                ++i;
            }
            i += 2;
        } else {
            out += text[i++];
        }
    }
    return out;
}

bool WordAt(const std::string& s, size_t at, const std::string& word)
{
    if (s.compare(at, word.size(), word) != 0) return false;
    const auto ident = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    if (at > 0 && ident(s[at - 1])) return false;
    return at + word.size() >= s.size() || !ident(s[at + word.size()]);
}

int LineOf(const std::string& s, size_t at)
{
    int line = 1;
    for (size_t i = 0; i < at; ++i) line += s[i] == '\n';
    return line;
}

// Returns the functions checked.
int CheckHlsl(const std::string& path)
{
    std::ifstream file(path, std::ios::binary);
    check(bool(file), "cannot read " + path);
    if (!file) return 0;
    std::stringstream buffer;
    buffer << file.rdbuf();
    const std::string s = StripComments(buffer.str());
    const std::string call = "gpu_mdl_shading_geometry";
    const std::string restore = "gpu_mdl_restore_geometry";
    int checked = 0;
    int depth = 0;
    size_t bodyStart = std::string::npos;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '{') {
            if (depth++ == 0) bodyStart = i;
        } else if (s[i] == '}' && --depth == 0 && bodyStart != std::string::npos) {
            const std::string body = s.substr(bodyStart, i + 1 - bodyStart);
            size_t from = std::string::npos;
            for (size_t k = 0; k < body.size(); ++k)
                if (WordAt(body, k, call) && body.find('(', k) == k + call.size()) { from = k; break; }
            if (from == std::string::npos) continue;
            ++checked;
            // One flag per open block: a restore ran in it.
            std::vector<bool> restored;
            int blocks = 0;
            for (size_t k = 0; k < from; ++k) blocks += body[k] == '{' ? 1 : body[k] == '}' ? -1 : 0;
            restored.assign(size_t(blocks), false);
            for (size_t k = from; k < body.size(); ++k) {
                if (body[k] == '{') restored.push_back(false);
                else if (body[k] == '}') { if (!restored.empty()) restored.pop_back(); }
                else if (WordAt(body, k, restore)) { if (!restored.empty()) restored.back() = true; }
                else if (WordAt(body, k, "return")) {
                    bool ok = false;
                    for (bool flag : restored) ok = ok || flag;
                    check(ok, path + ":" + std::to_string(LineOf(s, bodyStart + k)) +
                                  ": a return after gpu_mdl_shading_geometry without gpu_mdl_restore_geometry");
                }
            }
        }
    }
    return checked;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: %s <shaders/gpu/gpu_mdl_shading.hlsl>\n", argv[0]);
        return 2;
    }
    CheckCpu();
    CheckSmoothedCorner();
    CheckTwoMaps();
    const int functions = CheckHlsl(argv[1]);
    // gpu_mdl_sample and gpu_mdl_evaluate at least.
    check(functions >= 2, "found " + std::to_string(functions) + " functions that override the geometry, expected 2+");
    if (failures) return 1;
    std::printf("geometry restored on every return (CPU, and %d GPU functions)\n", functions);
    return 0;
}
