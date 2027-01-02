// PrismRT's --help text, option parsing and checks, and the prism:* render
// settings of the RenderSettings prim (cli_options.h).
#include "cli_options.h"
#include <prism/gltf.h>
#include <prism/io.h>
#include <prism/obj.h>
#include <prism/renderer.h>
#include <prism/session.h>
#include <prism/usd.h>
#include "renderer/render_defaults.h"
#include "renderer/render_setting_table.h"
#include "motion/motion.h"
#include "cache/cache.h"
// Internal: option parsing helpers (device and denoise names), the loading
// progress model and the GPU program report (diagnostic hooks).
#include "scene/scene_internal.h"
#include "color/color_management.h"
#include "renderer/renderer_context.h"
#include "renderer/install_paths.h"
#include "usd/render_products.h"
#include "usd/render_settings_resolver.h"
#include "session/session_internal.h"
#include "core/load_profile.h"
#include "usd/material_service/material_service.h"
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdRender/settings.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/base/plug/plugin.h>
#include <pxr/base/plug/registry.h>
#include <pxr/base/gf/camera.h>
#include <tbb/global_control.h>
#include <charconv>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <array>
#include <sstream>
#include <chrono>
#include <set>
#include <tuple>
#include <type_traits>
#include <condition_variable>
#include <future>
#include <mutex>
#include <thread>
#include "core/progress.h"
#include "core/render_profile.h"
PXR_NAMESPACE_USING_DIRECTIVE

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace cli {

void help() {
    std::cout << "PrismRT --scene FILE --camera /Camera [options]\n"
        "PrismRT --scene FILE --camera-position x,y,z --camera-target x,y,z [options]\n"
        "PrismRT --material FILE.mtlx|FILE.mtl [--material-name NAME] [options]\n"
        "  Supported scene formats: USD, glTF, GLB, OBJ; pbrt-v4 (.pbrt) and Mitsuba 3 (.xml) with their\n"
        "                 OpenUSD plugins, which the packages include (docs/scene_plugins.md)\n"
        "  A USD, pbrt or Mitsuba scene whose render settings name a camera renders without a camera option\n"
        "  --material renders a MaterialX document, or a material of a Wavefront .mtl file\n"
        "                 converted to MaterialX (docs/obj.md), on the built-in shaderball (the USD-WG\n"
        "                 StandardShaderBall in its own lit box, with its camera; default 512x512;\n"
        "                 docs/material_preview.md). --material-name picks one of the file's\n"
        "                 materials (default: the first). --export-mtlx FILE writes the document an\n"
        "                 .mtl material was converted to\n"
        "  Options take precedence over the RenderSettings prim's prism:<group>:<name> settings\n"
        "  (the groups below), which take precedence over PRISM_* environment variables\n"
        "  (docs/hydra_settings.md)\n"
        "\n"
        "Scene, camera and output:\n"
        "  glTF scenes: --camera NAME|INDEX takes a camera of the file (its name, else its node's, or its\n"
        "                 index in the file; perspective or orthographic, with the image's aspect ratio and\n"
        "                 the file's vertical field of view); it excludes --camera-position/--camera-target\n"
        "                 and the lens options. --gltf-light-scale F multiplies KHR_lights_punctual\n"
        "                 intensities (default 1: candela and lux as radiant intensity and irradiance;\n"
        "                 1/683 is Blender's lumens to watts).\n"
        "                 --gltf-variant NAME draws a KHR_materials_variants variant (default: each\n"
        "                 primitive's own material)\n"
        "  --camera-up 0,1,0 --vfov 40 --focus-distance 10 --defocus-angle 0\n"
        "  --env FILE --env-exposure STOPS (or --env-color r,g,b)\n"
        "  --width 1280 --height 720 --output output.exr\n"
        "  --render-settings /Render/Settings (default: the stage's renderSettingsPrimPath)\n"
        "  --output-dir DIR (where relative render product names are written; default .)\n"
        "  --output-oiio-attrib NAME=VALUE (repeatable: an OpenImageIO attribute of --output and of every\n"
        "                 render product, e.g. compression=dwaa:45 (EXR), compression=jpeg:90 or\n"
        "                 jpeg:subsampling=4:4:4 (JPEG), png:compressionLevel=6; the value is an int, a\n"
        "                 float or else a string; formats ignore attributes they do not use; the colour\n"
        "                 space tags are PrismRT's own. 8-bit colour outputs are dithered by default:\n"
        "                 oiio:dither=0 turns it off; data layers never are; docs/hydra.md)\n"
        "                 USD scenes with RenderSettings take resolution, camera, pixel aspect\n"
        "                 ratio, data window, material binding purposes and prism:* settings from\n"
        "                 it; without --output or a camera option, each RenderProduct is written\n"
        "                 with its RenderVars (see docs/hydra.md). A prism: attribute that is not a\n"
        "                 setting (an old or misspelled name) is a warning, an error with --strict\n"
        "  --data-window X0,Y0,X1,Y1 (render only a window of the image, in NDC with y up: 0,0 is the\n"
        "                 bottom left corner, 1,1 the top right; the pixels whose centres lie inside are\n"
        "                 rendered and written, equal to the same pixels of the full render; the\n"
        "                 RenderSettings' dataWindowNDC otherwise; docs/hydra.md)\n"
        "  --time T (USD time code of animated attributes, transforms and skinning; default: the\n"
        "                 default time)\n"
        "  --default-dome true|false (default true: a scene with no lights, emissive geometry or\n"
        "                 environment is lit by USD's default dome, as in usdview, or by PrismRT's own\n"
        "                 sky where USD's texture is not installed)\n"
        "  --material-aov NAME[=SOURCE] (repeatable: a material value written as the EXR layer NAME,\n"
        "                 channels NAME.Y, NAME.R/G/B or NAME.X/Y/Z, evaluated once at each pixel centre's\n"
        "                 first hit; SOURCE is a surface shader input (default NAME, e.g. base_color) or a\n"
        "                 MaterialX element path (NodeGraph/node/input); every MaterialX material that\n"
        "                 has the source declares it, others and misses are 0; docs/hydra.md)\n"
        "  --threads N (limit the CPU threads used for rendering and loading, a tbb::global_control;\n"
        "                 default $PRISM_THREADS, else all the hardware threads; the image is the same;\n"
        "                 GPU compile workers, the denoiser and the MDL compiler keep their own pools)\n"
        "  --no-progress (no progress line on stderr; on a terminal it updates in place, otherwise\n"
        "                 a line per 10%)\n"
        "  --profile (print a [PrismProfile] JSON line on stdout after the render: stage times, sample\n"
        "                 counts and texture counters; also enabled by PRISM_PROFILE=1)\n"
        "  --no-banner (no version header on stderr: version, commit, build, devices, libraries, the MDL SDK, the colour set-up)\n"
        "  --version (print the version, how this build was made and the MDL SDK it loads, then exit)\n"
        "  --strict (fail instead of rendering magenta or without a texture: a material that fails\n"
        "                 to load, a texture that cannot be found or read, or a missing volume file ends\n"
        "                 the run with a message naming the prim and the file, exit status 1, before the render;\n"
        "                 CLI only, usdview keeps showing magenta; docs/hydra_settings.md)\n"
        "                 Without --strict, a material that failed (magenta) still renders and the image is\n"
        "                 written, but the exit status is 1, with a final line saying how many failed\n"
        "\n"
        "Sampling (prism:sampling:*):\n"
        "  --spp 2048 (with adaptive sampling, the per-pixel maximum) --seed 0\n"
        "  --max-indirect-radiance 0 (light reaching the camera through a bounce: each such\n"
        "                 contribution is scaled down to this brightest channel, e.g. 10\n"
        "                 against fireflies; 0 disables)\n"
        "  --max-direct-radiance 0 (the same for lights seen by the camera and light reaching\n"
        "                 the first hit; 0 disables)\n"
        "  --max-sample-radiance 0 (the same for the whole camera sample; 0 disables)\n"
        "  --adaptive-threshold 0.01 (0 disables: every pixel gets --spp samples)\n"
        "  --adaptive-min-samples 64 (samples before a pixel may stop)\n"
        "  --sobol-groups N (default 4: the first N groups of 4 sample numbers are Sobol points)\n"
        "  --time-limit SECONDS (default 0: none; sampling stops at the first sample past it,\n"
        "                 at least one sample per pixel; scene loading is not counted)\n"
        "                 Rendering stops at whichever comes first: the threshold, --spp, the limit\n"
        "  --pixel-filter blackmanHarris|box (default blackmanHarris: a pixel's samples lie around its centre, 3 pixels\n"
        "                 wide, which smooths thin lines; box: evenly over the pixel, the sharpest picture;\n"
        "                 default $PRISM_PIXEL_FILTER)\n"
        "  --pixel-centers true|false (default false: samples follow the pixel filter; true: every\n"
        "                 camera sample goes through the pixel centre, so a texel-to-pixel camera\n"
        "                 reads exact texels; no anti-aliasing; default $PRISM_PIXEL_CENTERS)\n"
        "\n"
        "Paths (prism:paths:*):\n"
        "  --max-depth 32 --rr-min-depth 4\n"
        "  --max-volume-depth 1024 (scattering events in volumes per path, 0 to 1024, besides\n"
        "                 --max-depth; 0: volumes only attenuate, 1: single scattering)\n"
        "  --nee-probability-min 0 --nee-from-depth 2 (from that depth on, lights are\n"
        "                 sampled with probability clamp(path weight, min, 1); min 0 always samples)\n"
        "  --light-selection all|spatial|power (default all: light tables of 2 or 3 analytic lights\n"
        "                 and nothing else sample every light at the first hit, others as spatial;\n"
        "                 spatial: one light, analytic lights by their estimated irradiance at the\n"
        "                 shading point, mixed with power; power: one light by power only)\n"
        "  --environment-sampling mis|bsdf (default mis)\n"
        "  --medium-guiding true|false (default true: random walks in media behind sharp interfaces\n"
        "                 fork probes towards the lights through the boundary, and their exits sample\n"
        "                 every light of small tables; behind index-matched boundaries their scattering\n"
        "                 events sample a light; PRISM_GPU_MEDIUM_GUIDING=0 turns it off on GPUs)\n"
        "  --emissive-sphere-nee true|false (default true: emissive analytic spheres are sampled as\n"
        "                 lights too, with MIS; false: BSDF sampling alone finds them)\n"
        "  --separate-dome true|false (default true: where one light is chosen per vertex, the dome is\n"
        "                 sampled besides one other light; false: the dome is one entry of the table)\n"
        "  --roulette-mode clamped|unclamped (default clamped: survival at surfaces at most 0.95;\n"
        "                 unclamped: paths of weight 1 or more always survive)\n"
        "  --dome-folding true|false (default false; true: dome samples below a surface whose material\n"
        "                 only reflects are mirrored above it)\n"
        "  --mnee auto|on|off (default auto: manifold next-event estimation connects surfaces to small lights\n"
        "                 (sphere, disk and rect lights, emissive meshes) through smooth solid glass, such as a\n"
        "                 bulb inside a glass globe; auto: used when the scene has smooth solid glass and such a\n"
        "                 light; on: also where the automatic choice would skip it; off: never; the dome, distant\n"
        "                 and point lights are not connected this way; default $PRISM_MNEE)\n"
        "  --caustic-pass auto|on|off (default off: light paths from small lights through smooth\n"
        "                 mirrors and glass are connected to the camera and weighed against the path\n"
        "                 tracer; auto and on: used when the scene has such a light and a smooth material\n"
        "                 (dispersive glass does not count); on warns when a render does not use it;\n"
        "                 CPU, Vulkan and Metal devices; default $PRISM_CAUSTIC_PASS)\n"
        "  --debug-contributions all|visible|direct|indirect (noise analysis: keep only light seen\n"
        "                 directly, reaching the first hit, or bounced more often; comma-separated)\n"
        "\n"
        "Geometry (prism:geometry:*):\n"
        "  --subdivision-level 2 --subdivision-max-faces 65536 --subdivision-budget-faces 25165824\n"
        "                 (subdivision surfaces refine uniformly to the level, each mesh within the\n"
        "                 maximum faces and all of them within the budget; 0 renders control hulls)\n"
        "  --displacement-level 4 --displacement-max-faces 262144 (meshes their material displaces)\n"
        "                 Defaults: $PRISM_SUBDIVISION_LEVEL etc. (docs/hydra_settings.md)\n"
        "  --default-curve-width W (default 1 scene unit, $PRISM_DEFAULT_CURVE_WIDTH): the diameter of\n"
        "                 curves that author no widths\n"
        "  --curve-acceleration compact|balanced|fast (default balanced, $PRISM_CURVE_ACCELERATION):\n"
        "                 how finely cubic curves are divided for tracing: memory against speed, the same shape\n"
        "  --shared-tangents off|auto|on (default auto, the same as on: merges the corners of every mesh by\n"
        "                 position, normal, UV and primvars first, then derives one tangent per merged vertex;\n"
        "                 off keeps per-corner tangents; default $PRISM_SHARED_TANGENTS)\n"
        "  --bvh-quality auto|low|medium|high (default auto: the build quality of the CPU device's BVHs;\n"
        "                 auto is high, which builds slower and traces faster on dense or overlapping geometry,\n"
        "                 except medium for scenes with deforming meshes; the image does not change;\n"
        "                 default $PRISM_BVH_QUALITY)\n"
        "  --honor-double-sided true|false (default false: USD doubleSided is ignored; true: back faces of\n"
        "                 single-sided meshes are not hit, unless their material transmits)\n"
        "  --dome-camera-visibility true|false (default true: camera rays see the domes; false: those\n"
        "                 that escape the scene are transparent, --output has alpha, and the domes still light it;\n"
        "                 glass is see-through too, except in files without alpha, such as JPEG)\n"
        "  --shadow-catcher PRIMPATH (repeatable: the geometry at or under a prim of the scene shows the\n"
        "                 camera only the shadow on it, over what lies behind it and in the image's alpha,\n"
        "                 as primvars:prism:shadowCatcher = true does in the file; docs/shadow_catcher.md)\n"
        "  --backdrop none|light|dark (default none, $PRISM_BACKDROP: puts the scene on a studio\n"
        "                 backdrop, a floor curving up into a back wall under the world bounds of its\n"
        "                 geometry, lit by a key light and an ambient dome instead of the scene's lights\n"
        "                 and domes; light is a light grey backdrop with a cool key light, dark a charcoal\n"
        "                 one with a warm key light. Without --camera or --camera-position a camera frames\n"
        "                 the subject for the image size, and the render settings' camera and products are\n"
        "                 not used; docs/site/cli.md)\n"
        "  --backdrop-shape cyclorama|wall (default cyclorama: the floor curves up into the wall; wall: a\n"
        "                 flat vertical wall in a sharp corner, standing where the curve would start)\n"
        "  --backdrop-light-bounce color|neutral (default color: light the subject bounces to the backdrop\n"
        "                 keeps the subject's colour; neutral: as bright, without the subject's colour)\n"
        "  --backdrop-up-axis y|z (default: the USD stage's upAxis; y for glTF and OBJ)\n"
        "  --backdrop-azimuth DEGREES (default 0: turns the backdrop, its key light and its camera about\n"
        "                 the up axis, counter-clockwise seen from above; 0 puts the wall at -Z, or +Y\n"
        "                 when Z is up)\n"
        "  --backdrop-bounds X0,Y0,Z0,X1,Y1,Z1 (the subject's world bounds; default the scene's, which a\n"
        "                 ground plane or a sky sphere of the scene would widen)\n"
        "  --shutter OPEN,CLOSE (time code offsets around --time; default: the camera's\n"
        "                 shutter:open/close) --motion-blur true|false (default true): with --time\n"
        "                 and an open shutter, moving and deforming geometry and cameras blur on the\n"
        "                 CPU, Vulkan and Metal devices (docs/motion_blur.md); false, a closed shutter or the\n"
        "                 render settings' disableMotionBlur render the frame time's instant\n"
        "\n"
        "Materials (prism:materials:*):\n"
        "  --texture-filtering filtered|bilinear (default filtered)\n"
        "  --sss-fallback true|false (default false: subsurface scattering is traced; true renders\n"
        "                 its diffuse lobe instead; default $PRISM_SSS_FALLBACK)\n"
        "  --materialx-repairs all|none|-name,+name,... (default all: the MaterialX document repairs\n"
        "                 of docs/materialx_compatibility.md; none compiles documents as MaterialX's MDL\n"
        "                 generator alone would; a list disables (-) or enables (+) single repairs;\n"
        "                 default $PRISM_MATERIALX_REPAIRS)\n"
        "  --untagged-colors lin_rec709|working (default lin_rec709: colours and images authored\n"
        "                 without a colour space are linear Rec.709, as USD and MaterialX define them;\n"
        "                 working reads them as working-space values; a tag\n"
        "                 always wins; default $PRISM_UNTAGGED_COLORS)\n"
        "  --media-units scene|auto (default scene: subsurface radius, transmission depth, glTF\n"
        "                 attenuation distance and volume coefficients are in scene units, as\n"
        "                 authored; auto reads each in its specification's unit (OpenPBR lengths in\n"
        "                 cm, MaterialX and MDL coefficients per metre, glTF in metres) and converts it\n"
        "                 with the scene's metres per unit; docs/site/media_units.md; default\n"
        "                 $PRISM_MEDIA_UNITS)\n"
        "  --meters-per-unit M (default 0: the scene's, the USD stage's metersPerUnit, 0.01 when\n"
        "                 unauthored; glTF and OBJ 1): the metres per scene unit auto media units\n"
        "                 convert media values with; ignored with --media-units scene\n"
        "  --compile-mode auto|class|shared (default auto: class parameters no material of a batch rebinds are\n"
        "                 folded into the compiled code; class keeps them runtime arguments; shared compiles\n"
        "                 one program per material class, folding what its materials agree on; default\n"
        "                 $PRISM_MDL_COMPILE_MODE)\n"
        "  --texture-size-limit N (default $PRISM_TEXTURE_SIZE_LIMIT, else 0: none): the most texels on the\n"
        "                 larger side of a material's textures; larger ones render from their mip level that\n"
        "                 fits (domes, light textures and displacement keep their full size)\n"
        "  --gpu-texture-budget-mib N (default 0: 45% of device memory; textures beyond it upload at\n"
        "                 reduced resolution; default $PRISM_GPU_TEXTURE_BUDGET_MIB)\n"
        "  --gpu-texture-precision 8|16 (default 8: GPU images whose texels are all k/255 are\n"
        "                 stored in 8 bits, which rounds their filtered mip levels; 16 keeps them\n"
        "                 as the CPU filters them at twice the memory; default $PRISM_GPU_TEXTURE_PRECISION)\n"
        "  --gpu-texture-filter hardware|reference (default hardware: GPU devices filter textures with\n"
        "                 their sampler; reference runs the CPU's filter in software, matching the CPU,\n"
        "                 slower, for tests and comparisons; default $PRISM_GPU_TEXTURE_FILTER)\n"
        "  --texture-streaming true|false (default true: large textures load only the mip levels\n"
        "                 that the camera needs; false loads them whole, or halves the largest until they fit;\n"
        "                 PRISM_GPU_TEXTURE_STREAMING=0 makes false the default)\n"
        "\n"
        "Device (prism:device:*):\n"
        "  --device auto|cpu|vulkan|metal (default $PRISM_DEVICE, else auto: GPU if available, else CPU;\n"
        "                 vulkan and metal fail when that device is not available)\n"
        "  --cpu-worker-priority normal|below (the CPU render threads' priority on Windows; below\n"
        "                 keeps the host responsive; default $PRISM_CPU_WORKER_PRIORITY, else normal)\n"
        "  --cpu-reserved-threads N (CPU threads a render leaves free for the host; default\n"
        "                 $PRISM_CPU_RESERVED_THREADS, else 0; the image is the same)\n"
        "  --no-cache (use no persistent cache: nothing is read from or written to the cache\n"
        "                 folders, this run's files go to a temporary folder removed at exit;\n"
        "                 also prism:device:cacheEnabled false or PRISM_CACHE=off; docs/caches.md)\n"
        "  --cache-dir DIR (the persistent caches' folder; default $PRISM_CACHE_DIR, else the\n"
        "                 platform's cache folder)\n"
        "  --cache-budget-gb N (scene pool: prepared textures, materials; default $PRISM_DISK_CACHE_GB,\n"
        "                 else min(16, 5% of the volume), at least 4)\n"
        "  --shader-cache-budget-gb N (installation pool: shaders, GPU programs, generated MDL;\n"
        "                 default $PRISM_SHADER_CACHE_GB, else min(8, 2.5% of the volume), at least 2)\n"
        "  --session-cache-gb N (GiB this run may add to the scene pool; beyond it entries last\n"
        "                 until the run ends; default $PRISM_SESSION_CACHE_GB, else 0: no cap)\n"
        "  --cache-max-age-days N, --shader-cache-max-age-days N (days unused files are kept; default\n"
        "                 $PRISM_CACHE_MAX_AGE_DAYS, else 30; $PRISM_SHADER_CACHE_MAX_AGE_DAYS, else 60;\n"
        "                 0: no age limit)\n"
        "  --cache-recent-use-hours N (files used within N hours are kept under budget pressure;\n"
        "                 default $PRISM_CACHE_RECENT_USE_HOURS, else 24; 0: none)\n"
        "  --cache-min-free-gb N (free space the caches leave on their volume; default\n"
        "                 $PRISM_CACHE_MIN_FREE_GB, else min(10, 10% of the volume), at least 2)\n"
        "                 A scene's RenderSettings never set the cache settings.\n"
        "  PrismRT --list-devices\n"
        "  PrismRT --self-test [FILE] (renders small test scenes on the CPU and the GPU and writes a report\n"
        "                 to FILE, default a dated name, to attach to an issue; docs/self_test.md)\n"
        "  PrismRT --cache-info (the caches' pools, budgets, free space and running users)\n"
        "  PrismRT --cache-trim (trims the caches now, as the automatic clean-ups do)\n"
        "  PrismRT --clear-cache [textures|materials|shaders|all] (removes cached files that no\n"
        "                 running PrismRT process uses, and lists the others; docs/caches.md)\n"
        "                 The --cache-* commands run alone, with --cache-dir and the settings above.\n"
        "\n"
        "Denoise (prism:denoise:*):\n"
        "  --denoise none|aov|replace (default none; docs/denoising.md): aov adds a 'denoised' layer\n"
        "                 to the EXR output, replace writes the denoised colour instead of the raw one\n"
        "                 (render products: their colour vars). 'denoised' render vars are always\n"
        "                 denoised. prism:denoise:enabled true in the render settings means replace\n"
        "  --denoise-quality fast|balanced|high (default high)\n"
        "  --denoise-prefilter true|false (default true: denoise the albedo and normal guides first)\n"
        "  --denoise-memory-budget-mib N (default $PRISM_DENOISE_MEMORY_BUDGET_MIB, else 1024: the\n"
        "                 denoiser's own working memory, not the whole process's. Less memory takes\n"
        "                 a little more time; 0 is unlimited, and 512 the smallest that has an\n"
        "                 effect. Not read by the Vulkan denoiser)\n"
        "\n"
        "Color (prism:color:*):\n"
        "  --ocio-config FILE|URI (default $OCIO, else ocio://studio-config-latest)\n"
        "  --working-space NAME (default $PRISM_WORKING_SPACE, else the render settings'\n"
        "                 renderingColorSpace, else lin_rec709; acescg renders in ACEScg)\n"
        "  --display NAME --view NAME (8-bit outputs; default the config's display (sRGB - Display) and,\n"
        "                 with the built-in config, Un-tone-mapped; a config of your own keeps its default\n"
        "                 view. ACES 2.0 SDR is --view \"ACES 2.0 - SDR 100 nits (Rec.709)\". The earlier\n"
        "                 gamma 2.2 output is --display \"Gamma 2.2 Rec.709 - Display\" --view Un-tone-mapped)\n"
        "  --output-space NAME (default the working space: the scene-linear space of EXR images,\n"
        "                 e.g. lin_rec709 or acescg; the colour and light AOVs convert to it and the file\n"
        "                 is tagged with it)\n"
        "  --exposure STOPS (default 0, prism:color:exposure: stops on top of the camera's exposure;\n"
        "                 scales the colour, denoised colour and radiance AOVs)\n"
        "\n"
        "EXR output is linear in the working space (or --output-space) after the clamps; other formats go\n"
        "through the display and view. Light colors are linear Rec.709.\n"
        "--env lights like an untransformed USD DomeLight of FILE at intensity 1: radiance is the\n"
        "texel (linear Rec.709) times 2^--env-exposure. --env-color r,g,b is a constant dome of\n"
        "that radiance (also times 2^--env-exposure).\n"
        "Without --env, USD scenes use their authored dome lighting, and a scene with no lights,\n"
        "emissive geometry or environment gets USD's default dome (--default-dome false: black).\n";
}

namespace {

// The readers of an option's value; `key` names the option in their errors.
int integer(const std::string& key, const std::string& s) {
    int v;
    auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), v);
    if (error != std::errc() || end != s.data() + s.size())
        throw std::runtime_error(key + " takes a whole number: " + s);
    return v;
}
template <class Read>
auto finite(const std::string& key, const std::string& s, Read read) {
    size_t used = 0;
    decltype(read(s, &used)) v = 0;
    try {
        v = read(s, &used);
    } catch (std::exception const&) {
        used = 0;
    }
    if (used == 0 || used != s.size() || !std::isfinite(v))
        throw std::runtime_error(key + " takes a number: " + s);
    return v;
}
float number(const std::string& key, const std::string& s) {
    return finite(key, s, [](const std::string& text, size_t* used) { return std::stof(text, used); });
}
double real(const std::string& key, const std::string& s) {
    return finite(key, s, [](const std::string& text, size_t* used) { return std::stod(text, used); });
}

bool boolean(const std::string& key, const std::string& s) {
    if (s != "true" && s != "false") throw std::runtime_error(key + " takes true or false");
    return s == "true";
}

Float3 triple(const std::string& key, const std::string& s) {
    std::string text = s;
    std::replace(text.begin(), text.end(), ',', ' ');
    std::istringstream input(text);
    std::string x, y, z, extra;
    if (!(input >> x >> y >> z) || (input >> extra))
        throw std::runtime_error(key + " takes three numbers x,y,z: " + s);
    return Float3(number(key, x), number(key, y), number(key, z));
}

struct UnknownOption : std::runtime_error {
    using std::runtime_error::runtime_error;
};

} // namespace

Options parse(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string key = argv[i];
        if (key == "--no-progress") { o.progress = false; continue; }
        if (key == "--profile") { o.profile = true; continue; }
        if (key == "--no-banner") { o.banner = false; continue; }
        if (key == "--strict") { o.strict = true; o.given.insert(key); continue; }
        if (key == "--no-cache") { o.cacheEnabled = false; o.given.insert(key); continue; }
        if (i + 1 == argc) {
            // Only an option that exists lacks a value: with one, parsing tells the two apart.
            char empty[] = "";
            char* withValue[] = {argv[0], argv[i], empty};
            try {
                (void)parse(3, withValue);
            } catch (UnknownOption const&) {
                throw;
            } catch (std::exception const&) {
            }
            throw std::runtime_error("Missing value for " + key);
        }
        const std::string value = argv[++i];
        o.given.insert(key);
        if (o.cacheFlags.parse(key, value)) continue;
        if (key == "--scene") o.scene = value;
        else if (key == "--material") o.material = value;
        else if (key == "--material-name") o.materialName = value;
        else if (key == "--export-mtlx") o.exportMtlx = value;
        else if (key == "--camera") o.camera = value;
        else if (key == "--gltf-variant") o.gltfVariant = value;
        else if (key == "--shadow-catcher") {
            if (!SdfPath::IsValidPathString(value) || !SdfPath(value).IsAbsolutePath() ||
                !SdfPath(value).IsAbsoluteRootOrPrimPath())
                throw std::runtime_error("--shadow-catcher takes a prim path: " + value);
            o.shadowCatchers.push_back(value);
        }
        else if (key == "--gltf-light-scale") o.gltfLightScale = float(number(key, value));
        else if (key == "--camera-position") o.cameraPosition = triple(key, value);
        else if (key == "--camera-target") o.cameraTarget = triple(key, value);
        else if (key == "--camera-up") { o.cameraUp = triple(key, value); o.explicitLens = true; }
        else if (key == "--vfov") { o.verticalFov = number(key, value); o.explicitLens = true; }
        else if (key == "--focus-distance") { o.focusDistance = number(key, value); o.explicitLens = true; }
        else if (key == "--defocus-angle") { o.defocusAngle = number(key, value); o.explicitLens = true; }
        else if (key == "--environment-sampling") o.environmentSampling = value;
        else if (key == "--texture-filtering") o.textureFiltering = value;
        else if (key == "--honor-double-sided") {
            if (value != "true" && value != "false")
                throw std::runtime_error("--honor-double-sided takes true or false");
            o.honorDoubleSided = value == "true";
        }
        else if (key == "--pixel-centers") o.pixelCenters = boolean(key, value);
        else if (key == "--pixel-filter") {
            if (!prism::defaults::ParsePixelFilter(value, &o.pixelFilter))
                throw std::runtime_error("--pixel-filter takes blackmanHarris or box");
        }
        else if (key == "--dome-camera-visibility") o.domeCameraVisibility = boolean(key, value);
        else if (key == "--default-dome") {
            if (value != "true" && value != "false")
                throw std::runtime_error("--default-dome takes true or false");
            o.defaultDome = value == "true";
        }
        else if (key == "--device") {
            if (!prism::device::ParseDevicePreference(value, &o.device)) {
                const std::string removed = prism::device::RemovedDeviceMessage(value);
                throw std::runtime_error(removed.empty() ? "--device must be auto, cpu, vulkan or metal"
                                                         : "--device: " + removed);
            }
        }
        else if (key == "--cpu-worker-priority") {
            if (!prism::ParseCpuWorkerPriority(value, &o.cpuWorkerPriority))
                throw std::runtime_error("--cpu-worker-priority must be normal or below");
        }
        else if (key == "--cpu-reserved-threads") {
            o.cpuReservedThreads = integer(key, value);
            if (o.cpuReservedThreads < 0) throw std::runtime_error("--cpu-reserved-threads must be 0 or more");
            o.cpuReservedThreadsSet = true;
        }
        else if (key == "--threads") {
            o.threads = integer(key, value);
            if (*o.threads < 1 || *o.threads > 4096) throw std::runtime_error("--threads must be between 1 and 4096");
        }
        else if (key == "--data-window") {
            std::string text = value;
            std::replace(text.begin(), text.end(), ',', ' ');
            std::istringstream input(text);
            std::string part[4], extra;
            if (!(input >> part[0] >> part[1] >> part[2] >> part[3]) || (input >> extra))
                throw std::runtime_error("--data-window takes X0,Y0,X1,Y1 (NDC, y up): " + value);
            float v[4];
            for (int k = 0; k < 4; ++k) v[k] = number(key, part[k]);
            if (!(v[0] < v[2]) || !(v[1] < v[3]))
                throw std::runtime_error("--data-window: X0,Y0 must be below X1,Y1: " + value);
            o.dataWindow = GfRange2f(GfVec2f(v[0], v[1]), GfVec2f(v[2], v[3]));
        }
        else if (key == "--backdrop") {
            if (!prism::ParseBackdropStyle(value, &o.backdrop))
                throw std::runtime_error("--backdrop takes none, light or dark");
        }
        else if (key == "--backdrop-shape") {
            if (!prism::ParseBackdropShape(value, &o.backdropShape))
                throw std::runtime_error("--backdrop-shape takes cyclorama or wall");
        }
        else if (key == "--backdrop-light-bounce") {
            if (!prism::ParseBackdropLightBounce(value, &o.backdropLightBounce))
                throw std::runtime_error("--backdrop-light-bounce takes color or neutral");
        }
        else if (key == "--backdrop-up-axis") {
            prism::UpAxis axis;
            if (!prism::ParseUpAxis(value, &axis)) throw std::runtime_error("--backdrop-up-axis takes y or z");
            o.backdropUpAxis = axis;
        }
        else if (key == "--backdrop-azimuth") {
            o.backdropAzimuth = real(key, value);
        }
        else if (key == "--backdrop-bounds") {
            std::string text = value;
            std::replace(text.begin(), text.end(), ',', ' ');
            std::istringstream input(text);
            std::string part[6], extra;
            if (!(input >> part[0] >> part[1] >> part[2] >> part[3] >> part[4] >> part[5]) || (input >> extra))
                throw std::runtime_error("--backdrop-bounds takes X0,Y0,Z0,X1,Y1,Z1: " + value);
            prism::Bounds bounds;
            for (int k = 0; k < 3; ++k) {
                bounds.min[size_t(k)] = number(key, part[k]);
                bounds.max[size_t(k)] = number(key, part[k + 3]);
            }
            if (bounds.empty()) throw std::runtime_error("--backdrop-bounds: X0,Y0,Z0 must not exceed X1,Y1,Z1: " + value);
            o.backdropBounds = bounds;
        }
        else if (key == "--material-aov") {
            const auto equals = value.find('=');
            prism::MaterialOutputDesc output{value.substr(0, equals),
                                             equals == std::string::npos ? std::string() : value.substr(equals + 1)};
            if (output.name.empty() || (equals != std::string::npos && output.source.empty()))
                throw std::runtime_error("--material-aov takes NAME or NAME=SOURCE: " + value);
            for (auto const& other : o.materialAovs)
                if (other.name == output.name) throw std::runtime_error("--material-aov " + output.name + " is given twice");
            o.materialAovs.push_back(std::move(output));
        }
        else if (key == "--output-oiio-attrib") {
            prism::output::MergeOiioAttributes(o.oiioAttributes, {prism::output::ParseOiioAttribute(value)});
        }
        else if (key == "--env") o.environment = value;
        else if (key == "--env-color") o.environmentColor = triple(key, value);
        else if (key == "--output") o.output = value;
        else if (key == "--render-settings") o.renderSettings = value;
        else if (key == "--output-dir") o.outputDirectory = value;
        else if (key == "--ocio-config") o.color.config = value;
        else if (key == "--working-space") o.color.workingSpace = value;
        else if (key == "--display") o.color.display = value;
        else if (key == "--view") o.color.view = value;
        else if (key == "--output-space") o.color.outputSpace = value;
        else if (key == "--exposure") o.renderExposure = number(key, value);
        else if (key == "--width") { o.width = integer(key, value); o.widthSet = true; }
        else if (key == "--height") { o.height = integer(key, value); o.heightSet = true; }
        else if (key == "--spp") o.samples = integer(key, value);
        else if (key == "--max-depth") o.depth = integer(key, value);
        else if (key == "--rr-min-depth") o.roulette = integer(key, value);
        else if (key == "--max-volume-depth") o.volumeDepth = integer(key, value);
        else if (key == "--seed") {
            auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), o.seed);
            if (error != std::errc() || end != value.data() + value.size())
                throw std::runtime_error("--seed takes a whole number, at least 0: " + value);
        }
        else if (key == "--env-exposure") o.exposure = number(key, value);
        else if (key == "--max-sample-radiance") o.clamp = number(key, value);
        else if (key == "--max-indirect-radiance") o.indirectClamp = number(key, value);
        else if (key == "--max-direct-radiance") o.directClamp = number(key, value);
        else if (key == "--adaptive-threshold") o.adaptiveThreshold = number(key, value);
        else if (key == "--adaptive-min-samples") o.adaptiveMinSamples = integer(key, value);
        else if (key == "--time-limit") o.timeLimit = number(key, value);
        else if (key == "--texture-streaming") o.textureStreaming = boolean(key, value);
        else if (key == "--denoise") {
            if (value != "none" && value != "aov" && value != "replace")
                throw std::runtime_error("--denoise takes none, aov or replace");
            o.denoise = value;
        }
        else if (key == "--denoise-quality") {
            if (!prism::device::ParseDenoiseQuality(value, &o.denoiseSettings.quality))
                throw std::runtime_error("--denoise-quality takes fast, balanced or high");
        }
        else if (key == "--denoise-prefilter") o.denoiseSettings.prefilter = boolean(key, value);
        else if (key == "--denoise-memory-budget-mib") o.denoiseSettings.memoryBudgetMiB = integer(key, value);
        else if (key == "--texture-size-limit") o.textureSizeLimit = integer(key, value);
        else if (key == "--gpu-texture-budget-mib") o.gpuTextureBudgetMiB = integer(key, value);
        else if (key == "--gpu-texture-precision") o.gpuTexturePrecision = integer(key, value);
        else if (key == "--gpu-texture-filter") o.gpuTextureFilter = value;
        else if (key == "--sss-fallback") o.sssFallback = boolean(key, value);
        else if (key == "--materialx-repairs") o.materialxRepairs = value;
        else if (key == "--compile-mode") {
            if (!prism::defaults::ParseCompileMode(value, &o.compileMode))
                throw std::runtime_error("--compile-mode takes auto, class or shared");
        }
        else if (key == "--media-units") {
            if (!prism::materials::ParseMediaUnits(value, &o.mediaUnits))
                throw std::runtime_error("--media-units takes scene or auto");
        }
        else if (key == "--untagged-colors") {
            if (!prism::color::ParseUntaggedColorPolicy(value, &o.untaggedColors))
                throw std::runtime_error("--untagged-colors takes lin_rec709 or working");
        }
        else if (key == "--shared-tangents") {
            if (!prism::ParseSharedTangents(value, &o.sharedTangents))
                throw std::runtime_error("--shared-tangents takes off, auto or on");
        }
        else if (key == "--bvh-quality") {
            if (!prism::ParseBvhQuality(value, &o.bvhQuality))
                throw std::runtime_error("--bvh-quality takes auto, low, medium or high");
        }
        else if (key == "--meters-per-unit") o.metersPerUnit = number(key, value);
        else if (key == "--medium-guiding") o.nee.mediumGuiding = boolean(key, value);
        else if (key == "--emissive-sphere-nee") o.nee.emissiveSphereNee = boolean(key, value);
        else if (key == "--separate-dome") o.nee.separateDome = boolean(key, value);
        else if (key == "--dome-folding") o.nee.domeFolding = boolean(key, value);
        else if (key == "--mnee") {
            if (!prism::ParseMneeMode(value, &o.nee.mnee))
                throw std::runtime_error("--mnee takes auto, on or off");
        }
        else if (key == "--caustic-pass") {
            if (!prism::ParseCausticPassMode(value, &o.nee.causticPass))
                throw std::runtime_error("--caustic-pass takes auto, on or off");
        }
        else if (key == "--roulette-mode") {
            if (value != "clamped" && value != "unclamped")
                throw std::runtime_error("--roulette-mode takes clamped or unclamped");
            o.nee.rouletteMode = value == "unclamped" ? 1 : 0;
        }
        else if (key == "--sobol-groups") o.nee.sobolGroups = std::max(4, integer(key, value));
        else if (key == "--subdivision-level") o.subdivisionLevel = integer(key, value);
        else if (key == "--subdivision-max-faces") o.subdivisionMaxFaces = integer(key, value);
        else if (key == "--subdivision-budget-faces") o.subdivisionBudgetFaces = integer(key, value);
        else if (key == "--displacement-level") o.displacementLevel = integer(key, value);
        else if (key == "--displacement-max-faces") o.displacementMaxFaces = integer(key, value);
        else if (key == "--default-curve-width") o.defaultCurveWidth = number(key, value);
        else if (key == "--curve-acceleration") {
            if (!prism::ParseCurveAcceleration(value, &o.curveAcceleration))
                throw std::runtime_error("--curve-acceleration takes compact, balanced or fast");
        }
        else if (key == "--shutter") {
            const auto comma = value.find(',');
            if (comma == std::string::npos) throw std::runtime_error("--shutter takes OPEN,CLOSE time code offsets");
            const double open = number(key, value.substr(0, comma)), close = number(key, value.substr(comma + 1));
            if (close < open) throw std::runtime_error("--shutter: close must not be before open");
            o.shutter = prism::Shutter{open, close};
        }
        else if (key == "--motion-blur") o.motionBlur = boolean(key, value);
        else if (key == "--time") o.time = real(key, value);
        else if (key == "--nee-probability-min") o.nee.probabilityMin = number(key, value);
        else if (key == "--nee-from-depth") o.nee.fromDepth = integer(key, value);
        else if (key == "--light-selection") {
            if (value != "all" && value != "spatial" && value != "power")
                throw std::runtime_error("--light-selection takes all, spatial or power");
            o.nee.spatialLights = value != "power";
            o.nee.allLights = value == "all";
        }
        else if (key == "--debug-contributions") {
            o.contributions = 0;
            std::stringstream list(value);
            for (std::string part; std::getline(list, part, ',');) {
                if (part == "all") o.contributions |= 7;
                else if (part == "visible") o.contributions |= 1;
                else if (part == "direct") o.contributions |= 2;
                else if (part == "indirect") o.contributions |= 4;
                else throw std::runtime_error("--debug-contributions takes all, visible, direct or indirect");
            }
        }
        else throw UnknownOption("Unknown option: " + key);
    }
    if (!o.materialName.empty() && o.material.empty())
        throw std::runtime_error("--material-name requires --material");
    if (!o.exportMtlx.empty() && o.material.empty())
        throw std::runtime_error("--export-mtlx requires --material");
    if (!o.material.empty()) {
        // The preview has its scene, camera and settings.
        for (const char* flag : {"--scene", "--camera", "--camera-position", "--camera-target", "--camera-up",
                                 "--vfov", "--focus-distance", "--defocus-angle", "--render-settings", "--output-dir"})
            if (o.given.count(flag))
                throw std::runtime_error(std::string("--material renders the built-in preview scene; ") + flag +
                                         " does not apply");
        if (!o.widthSet) o.width = 512;
        if (!o.heightSet) o.height = 512;
        return o;
    }
    // The camera may also come from the stage's render settings.
    if (o.scene.empty())
        throw std::runtime_error("--scene FILE or --material FILE is required (see --help)");
    const bool explicitCamera = o.cameraPosition.has_value() && o.cameraTarget.has_value();
    if ((!o.camera.empty() && (o.cameraPosition || o.cameraTarget || o.explicitLens)) ||
        (o.cameraPosition.has_value() != o.cameraTarget.has_value()))
        throw std::runtime_error("Choose --camera or both --camera-position and --camera-target");
    if (explicitCamera) {
        if (o.verticalFov <= 0 || o.verticalFov >= 179)
            throw std::runtime_error("--vfov must be above 0 and below 179 degrees");
        if (o.focusDistance <= 0) throw std::runtime_error("--focus-distance must be above 0");
        if (o.defocusAngle < 0 || o.defocusAngle >= 179)
            throw std::runtime_error("--defocus-angle must be at least 0 and below 179 degrees");
        const Float3 view = *o.cameraPosition - *o.cameraTarget;
        if (view.is_near_zero()) throw std::runtime_error("--camera-position and --camera-target are the same point");
        if (o.cameraUp.is_near_zero()) throw std::runtime_error("--camera-up must not be 0,0,0");
        if (cross(view, o.cameraUp).is_near_zero()) {
            // An axis the view is not along.
            const bool alongZ = std::abs(view.z()) > std::abs(view.x()) + std::abs(view.y());
            throw std::runtime_error(std::string("The camera looks along --camera-up, which leaves its turn open; "
                                                 "give another one, such as --camera-up ") +
                                     (alongZ ? "0,1,0" : "0,0,-1"));
        }
    }
    return o;
}

// Range checks, after the render settings filled what the command line left.
void validate(Options const& o) {
    if (o.textureFiltering != "filtered" && o.textureFiltering != "bilinear")
        throw std::runtime_error("--texture-filtering must be filtered or bilinear");
    if (o.environmentSampling != "mis" && o.environmentSampling != "bsdf")
        throw std::runtime_error("--environment-sampling must be mis or bsdf");
    if (o.environmentColor && (!o.environment.empty() || o.environmentColor->x() < 0 ||
        o.environmentColor->y() < 0 || o.environmentColor->z() < 0))
        throw std::runtime_error("--env-color requires nonnegative linear RGB and conflicts with --env");
    // Each may come from a flag or from the render settings.
    auto check = [](bool valid, const char* flag, const char* expected, auto value) {
        if (valid) return;
        std::ostringstream text;
        text << flag << " must be " << expected << ": " << value;
        throw std::runtime_error(text.str());
    };
    check(o.width > 0, "--width", "at least 1", o.width);
    check(o.height > 0, "--height", "at least 1", o.height);
    check(o.samples > 0, "--spp", "at least 1", o.samples);
    check(o.depth > 0, "--max-depth", "at least 1", o.depth);
    check(o.roulette >= 0, "--rr-min-depth", "at least 0", o.roulette);
    check(o.clamp >= 0, "--max-sample-radiance", "at least 0", o.clamp);
    check(o.indirectClamp >= 0, "--max-indirect-radiance", "at least 0", o.indirectClamp);
    check(o.directClamp >= 0, "--max-direct-radiance", "at least 0", o.directClamp);
    if (o.volumeDepth < 0 || o.volumeDepth > prism::defaults::kMaxVolumeDepth)
        throw std::runtime_error("--max-volume-depth must be in [0, 1024]");
    if (!(o.nee.probabilityMin >= 0 && o.nee.probabilityMin <= 1) || o.nee.fromDepth < 0)
        throw std::runtime_error("--nee-probability-min must be in [0, 1] and --nee-from-depth nonnegative");
    if (o.adaptiveThreshold < 0 || o.adaptiveMinSamples < 1)
        throw std::runtime_error("--adaptive-threshold must be nonnegative and --adaptive-min-samples positive");
    if (!std::isfinite(o.renderExposure)) throw std::runtime_error("--exposure must be finite");
    if (!(o.timeLimit >= 0) || !std::isfinite(o.timeLimit))
        throw std::runtime_error("--time-limit must be a nonnegative number of seconds");
    if (o.denoiseSettings.memoryBudgetMiB < 0)
        throw std::runtime_error("--denoise-memory-budget-mib must be nonnegative (0: no limit)");
    if (o.textureSizeLimit < 0)
        throw std::runtime_error("--texture-size-limit must be nonnegative (0: no limit)");
    if (o.gpuTextureBudgetMiB < 0)
        throw std::runtime_error("--gpu-texture-budget-mib must be nonnegative (0: automatic)");
    if (!prism::defaults::ValidCurveWidth(o.defaultCurveWidth))
        throw std::runtime_error("--default-curve-width must be positive");
    if (!(o.metersPerUnit >= 0) || !std::isfinite(o.metersPerUnit))
        throw std::runtime_error("--meters-per-unit must be nonnegative (0: the scene's)");
    if (!prism::defaults::ValidGpuTexturePrecision(o.gpuTexturePrecision))
        throw std::runtime_error("--gpu-texture-precision must be 8 or 16");
    if (prism::GpuTextureFilter filter; !prism::defaults::ParseGpuTextureFilter(o.gpuTextureFilter, &filter))
        throw std::runtime_error("--gpu-texture-filter must be hardware or reference");
    if (o.subdivisionLevel < 0 || o.displacementLevel < 0 || o.subdivisionMaxFaces < 1 ||
        o.subdivisionBudgetFaces < 1 || o.displacementMaxFaces < 1)
        throw std::runtime_error("Subdivision and displacement levels must be nonnegative and their face limits positive");
    if (static_cast<uint64_t>(o.width) * o.height > std::numeric_limits<unsigned>::max() / 4)
        throw std::runtime_error("Image dimensions are too large");
}

namespace {

// The flag that sets each render setting the CLI reads: a setting whose
// flag is given is not read (flag > RenderSettings prim > environment).
const char* SettingFlag(std::string_view name) {
    namespace key = prism::settings::key;
    static const std::pair<std::string_view, const char*> flags[] = {
        {key::samples, "--spp"}, {key::maxDepth, "--max-depth"}, {key::rouletteDepth, "--rr-min-depth"},
        {key::maxVolumeDepth, "--max-volume-depth"},
        {key::seed, "--seed"}, {key::sampleClamp, "--max-sample-radiance"}, {key::exposure, "--exposure"},
        {key::indirectClamp, "--max-indirect-radiance"}, {key::directClamp, "--max-direct-radiance"},
        {key::adaptiveThreshold, "--adaptive-threshold"}, {key::adaptiveMinSamples, "--adaptive-min-samples"},
        {key::neeMinProbability, "--nee-probability-min"}, {key::metersPerUnit, "--meters-per-unit"},
        {key::neeFromDepth, "--nee-from-depth"}, {key::lightSelection, "--light-selection"},
        {key::environmentSampling, "--environment-sampling"}, {key::textureFiltering, "--texture-filtering"},
        {key::honorDoubleSided, "--honor-double-sided"},
        {key::domeCameraVisibilityAttribute, "--dome-camera-visibility"}, {key::pixelCenters, "--pixel-centers"},
        {key::pixelFilter, "--pixel-filter"},
        {key::denoiseEnabled, "--denoise"}, {key::denoiseQuality, "--denoise-quality"},
        {key::denoisePrefilter, "--denoise-prefilter"}, {key::denoiseMemoryBudgetMiB, "--denoise-memory-budget-mib"},
        {key::timeLimitSeconds, "--time-limit"},
        {key::textureStreaming, "--texture-streaming"}, {key::gpuTextureBudgetMiB, "--gpu-texture-budget-mib"},
        {key::textureSizeLimit, "--texture-size-limit"},
        {key::gpuTexturePrecision, "--gpu-texture-precision"}, {key::gpuTextureFilter, "--gpu-texture-filter"},
        {key::sssFallback, "--sss-fallback"}, {key::materialxRepairs, "--materialx-repairs"},
        {key::compileMode, "--compile-mode"}, {key::untaggedColors, "--untagged-colors"},
        {key::mediaUnits, "--media-units"}, {key::sharedTangents, "--shared-tangents"},
        {key::bvhQuality, "--bvh-quality"}, {key::backdrop, "--backdrop"}, {key::backdropShape, "--backdrop-shape"},
        {key::backdropLightBounce, "--backdrop-light-bounce"},
        {key::backdropUpAxis, "--backdrop-up-axis"}, {key::backdropAzimuth, "--backdrop-azimuth"},
        {key::mediumGuiding, "--medium-guiding"}, {key::emissiveSphereNee, "--emissive-sphere-nee"},
        {key::separateDome, "--separate-dome"}, {key::domeFolding, "--dome-folding"}, {key::mnee, "--mnee"},
        {key::causticPass, "--caustic-pass"}, {key::rouletteMode, "--roulette-mode"},
        {key::sobolGroups, "--sobol-groups"},
        // cacheEnabled false is --no-cache; true does not undo the flag.
        {key::cacheEnabled, "--no-cache"},
        {key::subdivisionLevel, "--subdivision-level"}, {key::subdivisionMaxFaces, "--subdivision-max-faces"},
        {key::subdivisionBudgetFaces, "--subdivision-budget-faces"},
        {key::displacementLevel, "--displacement-level"}, {key::displacementMaxFaces, "--displacement-max-faces"},
        {key::defaultCurveWidth, "--default-curve-width"}, {key::curveAcceleration, "--curve-acceleration"},
        {key::deviceType, "--device"}, {key::cpuWorkerPriority, "--cpu-worker-priority"},
        {key::cpuReservedThreads, "--cpu-reserved-threads"}, {key::colorConfig, "--ocio-config"},
        {key::colorWorkingSpace, "--working-space"}, {key::colorDisplay, "--display"}, {key::colorView, "--view"},
        {key::colorOutputSpace, "--output-space"}};
    for (auto const& [setting, flag] : flags)
        if (setting == name) return flag;
    return nullptr;
}

} // namespace

prism::usd::detail::OverriddenSetting flagOverrides(Options const& o) {
    return [&o](std::string_view name) {
        const char* flag = SettingFlag(name);
        return flag && o.given.count(flag) != 0;
    };
}

// The RenderSettings prim's values the resolver read (those of settings no
// given flag sets) into the options. Settings only the Hydra delegate
// applies (interactive previews, selection and so on) are not in it.
void applyResolvedSettings(prism::usd::ResolvedRenderSettings const& r, Options& o) {
    o.ignoredCacheSettings.insert(o.ignoredCacheSettings.end(), r.ignoredSettings.begin(), r.ignoredSettings.end());
    auto set = [](auto const& value, auto& field) {
        if (value) field = static_cast<std::remove_reference_t<decltype(field)>>(*value);
    };
    set(r.samples, o.samples);
    set(r.maxDepth, o.depth);
    set(r.rouletteDepth, o.roulette);
    set(r.maxVolumeDepth, o.volumeDepth);
    set(r.seed, o.seed);
    set(r.sampleClamp, o.clamp);
    set(r.exposure, o.renderExposure);
    set(r.indirectClamp, o.indirectClamp);
    set(r.directClamp, o.directClamp);
    set(r.adaptiveThreshold, o.adaptiveThreshold);
    set(r.adaptiveMinSamples, o.adaptiveMinSamples);
    set(r.neeMinProbability, o.nee.probabilityMin);
    set(r.metersPerUnit, o.metersPerUnit);
    set(r.neeFromDepth, o.nee.fromDepth);
    if (r.lightSelection) {
        o.nee.spatialLights = *r.lightSelection != "power";
        o.nee.allLights = *r.lightSelection == "all";
    }
    if (r.environmentMis) o.environmentSampling = *r.environmentMis ? "mis" : "bsdf";
    if (r.textureFiltering)
        o.textureFiltering = *r.textureFiltering == prism::TextureFiltering::Bilinear ? "bilinear" : "filtered";
    set(r.honorDoubleSided, o.honorDoubleSided);
    set(r.domeCameraVisibility, o.domeCameraVisibility);
    set(r.pixelCenters, o.pixelCenters);
    set(r.pixelFilter, o.pixelFilter);
    // Denoising, as the delegate's: denoise:enabled shows the denoised colour.
    if (r.denoise && *r.denoise) o.denoise = "replace";
    set(r.denoiseQuality, o.denoiseSettings.quality);
    set(r.denoisePrefilter, o.denoiseSettings.prefilter);
    set(r.denoiseMemoryBudgetMiB, o.denoiseSettings.memoryBudgetMiB);
    set(r.timeLimitSeconds, o.timeLimit);
    set(r.textureStreaming, o.textureStreaming);
    set(r.textureSizeLimit, o.textureSizeLimit);
    set(r.gpuTextureBudgetMiB, o.gpuTextureBudgetMiB);
    set(r.gpuTexturePrecision, o.gpuTexturePrecision);
    if (!prism::defaults::ValidGpuTexturePrecision(o.gpuTexturePrecision))
        throw std::runtime_error(std::string(prism::settings::key::gpuTexturePrecision) + " must be 8 or 16");
    if (r.gpuTextureFilter) o.gpuTextureFilter = prism::defaults::GpuTextureFilterName(*r.gpuTextureFilter);
    set(r.sssFallback, o.sssFallback);
    set(r.materialxRepairs, o.materialxRepairs);
    set(r.compileMode, o.compileMode);
    if (r.untaggedColors) prism::color::ParseUntaggedColorPolicy(*r.untaggedColors, &o.untaggedColors);
    if (r.mediaUnits) prism::materials::ParseMediaUnits(*r.mediaUnits, &o.mediaUnits);
    set(r.sharedTangents, o.sharedTangents);
    set(r.bvhQuality, o.bvhQuality);
    set(r.backdrop, o.backdrop);
    set(r.backdropShape, o.backdropShape);
    if (r.backdropUpAxis) o.backdropUpAxis = *r.backdropUpAxis;
    set(r.backdropAzimuth, o.backdropAzimuth);
    set(r.backdropLightBounce, o.backdropLightBounce);
    set(r.mediumGuiding, o.nee.mediumGuiding);
    set(r.emissiveSphereNee, o.nee.emissiveSphereNee);
    set(r.separateDome, o.nee.separateDome);
    set(r.domeFolding, o.nee.domeFolding);
    set(r.mnee, o.nee.mnee);
    set(r.causticPass, o.nee.causticPass);
    set(r.rouletteMode, o.nee.rouletteMode);
    set(r.sobolGroups, o.nee.sobolGroups);
    o.nee.sobolGroups = std::max(4, o.nee.sobolGroups);
    if (r.cacheEnabled) o.cacheEnabled = *r.cacheEnabled;
    // Mesh conversion, as the delegate's.
    set(r.subdivisionLevel, o.subdivisionLevel);
    set(r.subdivisionMaxFaces, o.subdivisionMaxFaces);
    set(r.subdivisionBudgetFaces, o.subdivisionBudgetFaces);
    set(r.displacementLevel, o.displacementLevel);
    set(r.displacementMaxFaces, o.displacementMaxFaces);
    set(r.defaultCurveWidth, o.defaultCurveWidth);
    set(r.curveAcceleration, o.curveAcceleration);
    set(r.device, o.device);
    set(r.cpuWorkerPriority, o.cpuWorkerPriority);
    set(r.cpuReservedThreads, o.cpuReservedThreads);
    if (r.cpuReservedThreads) o.cpuReservedThreadsSet = true;
    set(r.colorConfig, o.color.config);
    set(r.colorWorkingSpace, o.color.workingSpace);
    set(r.colorDisplay, o.color.display);
    set(r.colorView, o.color.view);
    set(r.colorOutputSpace, o.color.outputSpace);
}

// The Hydra delegate's prism:* render settings that the CLI honours, from
// a RenderSettings prim's settings (the resolver's reader); command-line
// options take precedence. An attribute no setting uses, an old name for
// one, is a warning, and an error with --strict like any other authored
// input that cannot be honoured.
void applyRenderSettings(VtDictionary const& settings, Options& o) {
    prism::usd::ResolvedRenderSettings resolved;
    prism::usd::detail::ReadRenderSettings(settings, o.strict, flagOverrides(o), resolved);
    for (auto const& warning : resolved.warnings) std::cerr << "PrismRT: " << warning << '\n';
    applyResolvedSettings(resolved, o);
}

} // namespace cli
