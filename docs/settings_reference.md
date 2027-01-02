# Settings by front end

Where each setting lives in the command line, the `prism:` attributes of a `RenderSettings` prim (Hydra and the command line), the C++ SDK and Python. "none" means the front end has no such setting, with the reason in the last column. **missing** is a gap that is not closed yet.

This page is generated from `tests/contract/setting_coverage.json`; `tools/contract/check_coverage.py` fails when a flag, key, field or attribute is not listed there. Python names are the C++ field names in snake_case unless listed otherwise.

| Setting | CLI flag | `prism:` key | C++ field | Python | Notes |
| --- | --- | --- | --- | --- | --- |
| Samples per pixel | `--spp` | `prism:sampling:samples` | `RenderSettings::samples` | `RenderSettings.samples` |  |
| Seed | `--seed` | `prism:sampling:seed` | `RenderSettings::seed` | `RenderSettings.seed` |  |
| Indirect radiance clamp | `--max-indirect-radiance` | `prism:sampling:indirectClamp` | `RenderSettings::indirectClamp` | `RenderSettings.indirect_clamp` |  |
| Direct radiance clamp | `--max-direct-radiance` | `prism:sampling:directClamp` | `RenderSettings::directClamp` | `RenderSettings.direct_clamp` |  |
| Sample radiance clamp | `--max-sample-radiance` | `prism:sampling:sampleClamp` | `RenderSettings::sampleClamp` | `RenderSettings.sample_clamp` |  |
| Adaptive sampling threshold | `--adaptive-threshold` | `prism:sampling:adaptiveThreshold` | `RenderSettings::adaptiveThreshold` | `RenderSettings.adaptive_threshold` |  |
| Adaptive sampling minimum samples | `--adaptive-min-samples` | `prism:sampling:adaptiveMinSamples` | `RenderSettings::adaptiveMinSamples` | `RenderSettings.adaptive_min_samples` |  |
| Time limit | `--time-limit` | `prism:sampling:timeLimitSeconds` | `RenderSettings::timeLimitSeconds` | `RenderSettings.time_limit_seconds` |  |
| Camera rays through pixel centres | `--pixel-centers` | `prism:sampling:pixelCenters` | `RenderSettings::pixelSampling` | `RenderSettings.pixel_sampling` |  |
| Pixel filter | `--pixel-filter` | `prism:sampling:pixelFilter` | `RenderSettings::pixelFilter` | `RenderSettings.pixel_filter` |  |
| Sobol sample groups | `--sobol-groups` | `prism:sampling:sobolGroups` | `NeeSettings::sobolGroups` | `NeeSettings.sobol_groups` |  |
| Debug contributions | `--debug-contributions` | none | `RenderSettings::debugContributions` | `RenderSettings.debug_contributions` | prism: key: a developer aid for finding noise sources, not authored in scenes |
| Shutter | `--shutter` | none | `RenderSettings::shutter` | `RenderSettings.shutter` | prism: key: a RenderSettings prim reads its camera's shutter:open and shutter:close |
| Motion blur on or off | `--motion-blur` | `prism:geometry:motionBlur` | none | none | C++ field: motion blur is the open shutter of RenderSettings or the camera; a closed shutter is off; Python: motion blur is the open shutter of RenderSettings or the camera; a closed shutter is off |
| Maximum depth | `--max-depth` | `prism:paths:maxDepth` | `RenderSettings::maxDepth` | `RenderSettings.max_depth` |  |
| Roulette depth | `--rr-min-depth` | `prism:paths:rouletteDepth` | `RenderSettings::rouletteDepth` | `RenderSettings.roulette_depth` |  |
| Maximum volume depth | `--max-volume-depth` | `prism:paths:maxVolumeDepth` | `RenderSettings::maxVolumeDepth` | `RenderSettings.max_volume_depth` |  |
| Minimum NEE probability | `--nee-probability-min` | `prism:paths:neeMinProbability` | `NeeSettings::probabilityMin` | `NeeSettings.probability_min` |  |
| Probabilistic NEE from depth | `--nee-from-depth` | `prism:paths:neeFromDepth` | `NeeSettings::fromDepth` | `NeeSettings.from_depth` |  |
| Light selection | `--light-selection` | `prism:paths:lightSelection` | `NeeSettings::allLights`, `NeeSettings::spatialLights` | `NeeSettings.all_lights`, `NeeSettings.spatial_lights` |  |
| Environment sampling | `--environment-sampling` | `prism:paths:environmentSampling` | `RenderSettings::environmentMis` | `RenderSettings.environment_mis` |  |
| Boundary probes in media | `--medium-guiding` | `prism:paths:mediumGuiding` | `NeeSettings::mediumGuiding` | `NeeSettings.medium_guiding` |  |
| Emissive spheres as lights | `--emissive-sphere-nee` | `prism:paths:emissiveSphereNee` | `NeeSettings::emissiveSphereNee` | `NeeSettings.emissive_sphere_nee` |  |
| Dome sampled besides one other light | `--separate-dome` | `prism:paths:separateDome` | `NeeSettings::separateDome` | `NeeSettings.separate_dome` |  |
| Dome samples folded above opaque surfaces | `--dome-folding` | `prism:paths:domeFolding` | `NeeSettings::domeFolding` | `NeeSettings.dome_folding` |  |
| Manifold NEE | `--mnee` | `prism:paths:mnee` | `NeeSettings::mnee` | `NeeSettings.mnee` |  |
| Caustic pass | `--caustic-pass` | `prism:paths:causticPass` | `NeeSettings::causticPass` | `NeeSettings.caustic_pass` |  |
| Russian roulette mode | `--roulette-mode` | `prism:paths:rouletteMode` | `NeeSettings::rouletteMode` | `NeeSettings.roulette_mode` |  |
| Dome light camera visibility | `--dome-camera-visibility` | `domeLightCameraVisibility` | `RenderSettings::domeCameraVisibility` | `RenderSettings.dome_camera_visibility` |  |
| Subdivision level | `--subdivision-level` | `prism:geometry:subdivisionLevel` | `SceneOptions::subdivisionLevel` | `SceneOptions.subdivision_level` |  |
| Subdivision faces per mesh | `--subdivision-max-faces` | `prism:geometry:subdivisionMaxFaces` | `SceneOptions::subdivisionMaxFaces` | `SceneOptions.subdivision_max_faces` |  |
| Subdivision faces per scene | `--subdivision-budget-faces` | `prism:geometry:subdivisionBudgetFaces` | `SceneOptions::subdivisionBudgetFaces` | `SceneOptions.subdivision_budget_faces` |  |
| Displacement subdivision level | `--displacement-level` | `prism:geometry:displacementLevel` | `SceneOptions::displacementLevel` | `SceneOptions.displacement_level` |  |
| Displacement faces per mesh | `--displacement-max-faces` | `prism:geometry:displacementMaxFaces` | `SceneOptions::displacementMaxFaces` | `SceneOptions.displacement_max_faces` |  |
| Default curve width | `--default-curve-width` | `prism:geometry:defaultCurveWidth` | `SceneOptions::defaultCurveWidth` | `SceneOptions.default_curve_width` |  |
| Curve acceleration | `--curve-acceleration` | `prism:geometry:curveAcceleration` | `SceneOptions::curveAcceleration` | `SceneOptions.curve_acceleration` |  |
| Shared tangents | `--shared-tangents` | `prism:geometry:sharedTangents` | `SceneOptions::sharedTangents` | `SceneOptions.shared_tangents` |  |
| BVH build quality | `--bvh-quality` | `prism:geometry:bvhQuality` | `SceneOptions::bvhQuality` | `SceneOptions.bvh_quality` |  |
| Honor doubleSided | `--honor-double-sided` | `prism:geometry:honorDoubleSided` | `RenderSettings::honorDoubleSided` | `RenderSettings.honor_double_sided` |  |
| Sphere batching | none | `prism:geometry:sphereBatching` | none | none | CLI flag: experimental Hydra option; C++ field: experimental Hydra option; Python: experimental Hydra option |
| Hidden geometry budget | none | `prism:geometry:hiddenGeometryBudgetMiB` | none | none | CLI flag: hidden geometry is a Hydra viewport edit cache; C++ field: hidden geometry is a Hydra viewport edit cache; Python: hidden geometry is a Hydra viewport edit cache |
| Backdrop style | `--backdrop` | `prism:geometry:backdrop` | `BackdropOptions::style` | `Backdrop.style` |  |
| Backdrop shape | `--backdrop-shape` | `prism:geometry:backdropShape` | `BackdropOptions::shape` | `Backdrop.shape` |  |
| Backdrop light bounce | `--backdrop-light-bounce` | `prism:geometry:backdropLightBounce` | `BackdropOptions::lightBounce` | `Backdrop.light_bounce` |  |
| Backdrop up axis | `--backdrop-up-axis` | `prism:geometry:backdropUpAxis` | `BackdropOptions::upAxis` | `Backdrop.up_axis` |  |
| Backdrop azimuth | `--backdrop-azimuth` | `prism:geometry:backdropAzimuth` | `BackdropOptions::azimuth` | `Backdrop.azimuth` |  |
| Backdrop bounds | `--backdrop-bounds` | none | `BackdropOptions::bounds` | `Backdrop.bounds` | prism: key: the bounds come from the scene, or from the CLI and SDK caller |
| Texture filtering | `--texture-filtering` | `prism:materials:textureFiltering` | `RenderSettings::textureFiltering` | `RenderSettings.texture_filtering` |  |
| SSS renders as diffuse | `--sss-fallback` | `prism:materials:sssFallback` | `MaterialOptions::sssFallback` | `MaterialOptions.sss_fallback` |  |
| MaterialX repairs | `--materialx-repairs` | `prism:materials:materialxRepairs` | `MaterialOptions::materialxRepairs` | `MaterialOptions.materialx_repairs` |  |
| Untagged colours | `--untagged-colors` | `prism:materials:untaggedColors` | `MaterialOptions::untaggedColors` | `MaterialOptions.untagged_colors` |  |
| Material compile mode | `--compile-mode` | `prism:materials:compileMode` | `MaterialOptions::compileMode` | `MaterialOptions.compile_mode` |  |
| Quiet time before edited materials fold | none | `prism:materials:refoldDelay` | none | none | CLI flag: a live-edit timing of the Hydra viewport; C++ field: a live-edit timing of the Hydra viewport; Python: a live-edit timing of the Hydra viewport |
| Texture size limit | `--texture-size-limit` | `prism:materials:textureSizeLimit` | `RenderSettings::textureSizeLimit` | `RenderSettings.texture_size_limit` |  |
| Texture size limit in the viewport | none | `prism:materials:viewportTextureSizeLimit` | none | none | CLI flag: a final render has no viewport; C++ field: a session has its own RenderSettings: a program with a viewport sets textureSizeLimit there; Python: a session has its own RenderSettings: a program with a viewport sets texture_size_limit there |
| GPU texture budget | `--gpu-texture-budget-mib` | `prism:materials:gpuTextureBudgetMiB` | `RenderSettings::gpuTextureBudgetMiB` | `RenderSettings.gpu_texture_budget_mib` |  |
| GPU texture precision | `--gpu-texture-precision` | `prism:materials:gpuTexturePrecision` | `RenderSettings::gpuTexturePrecision` | `RenderSettings.gpu_texture_precision` |  |
| GPU texture filter | `--gpu-texture-filter` | `prism:materials:gpuTextureFilter` | `RenderSettings::gpuTextureFilter` | `RenderSettings.gpu_texture_filter` |  |
| GPU texture streaming | `--texture-streaming` | `prism:materials:textureStreaming` | `RenderSettings::textureStreaming` | `RenderSettings.texture_streaming` |  |
| Settle streamed textures before rendering | none | `prism:materials:textureStreamingPrepass` | none | none | CLI flag: a restart policy of the Hydra viewport; C++ field: a restart policy of the Hydra viewport; Python: a restart policy of the Hydra viewport |
| Media units | `--media-units` | `prism:materials:mediaUnits` | `MaterialOptions::mediaUnits` | `MaterialOptions.media_units` |  |
| Metres per scene unit | `--meters-per-unit` | `prism:materials:metersPerUnit` | `SceneOptions::metersPerUnit` | `SceneOptions.meters_per_unit` |  |
| Resource revision | none | `prism:materials:resourceRevision` | none | none | CLI flag: set by the Hydra host or delegate; not a scene or render choice; C++ field: set by the Hydra host or delegate; not a scene or render choice; Python: set by the Hydra host or delegate; not a scene or render choice |
| Device | `--device` | `prism:device:type` | `SessionOptions::device` | `SessionOptions.device` |  |
| Persistent caches on or off | `--no-cache` | `prism:device:cacheEnabled` | `RendererOptions::cacheEnabled` | `RendererOptions.cache_enabled` |  |
| Scene cache budget | `--cache-budget-gb` | `prism:device:cacheBudgetGB` | `Limits::diskCacheGiB` | `Limits.cache_budget_gb` |  |
| Shader cache budget | `--shader-cache-budget-gb` | `prism:device:shaderCacheBudgetGB` | `Limits::shaderCacheGiB` | `Limits.shader_cache_budget_gb` |  |
| Cache writes per session | `--session-cache-gb` | `prism:device:sessionCacheGB` | `Limits::sessionCacheGiB` | `Limits.session_cache_gb` |  |
| Scene cache maximum age | `--cache-max-age-days` | `prism:device:cacheMaxAgeDays` | `Limits::cacheMaxAgeDays` | `Limits.cache_max_age_days` |  |
| Shader cache maximum age | `--shader-cache-max-age-days` | `prism:device:shaderCacheMaxAgeDays` | `Limits::shaderCacheMaxAgeDays` | `Limits.shader_cache_max_age_days` |  |
| Cache recent-use grace | `--cache-recent-use-hours` | `prism:device:cacheRecentUseHours` | `Limits::cacheRecentUseHours` | `Limits.cache_recent_use_hours` |  |
| Free space the caches leave | `--cache-min-free-gb` | `prism:device:cacheMinFreeGB` | `Limits::cacheMinFreeGiB` | `Limits.cache_min_free_gb` |  |
| Cache directory | `--cache-dir` | none | `RendererOptions::cacheDirectory` | `RendererOptions.cache_directory` | prism: key: a machine-wide location, set by the host, flag or PRISM_CACHE_DIR |
| Background preparation | none | `prism:device:backgroundPreparation` | `MaterialOptions::prewarm` | `MaterialOptions.prewarm` | CLI flag: a final render waits for its materials; there is nothing to prepare in the background |
| CPU preview while the GPU prepares | none | `prism:device:gpuPreparationPreview` | `ProgressiveOptions::gpuPreparationPreview` | `ProgressiveOptions.gpu_preparation_preview` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| CPU preview scene limit | none | `prism:device:gpuPreparationPreviewMaxMiB` | `ProgressiveOptions::gpuPreparationPreviewMaxMiB` | `ProgressiveOptions.gpu_preparation_preview_max_mib` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| CPU threads left free | `--cpu-reserved-threads` | `prism:device:cpuReservedThreads` | `ProgressiveOptions::cpuReservedThreads` | `ProgressiveOptions.cpu_reserved_threads` |  |
| CPU render thread priority | `--cpu-worker-priority` | `prism:device:cpuWorkerPriority` | `ProgressiveOptions::cpuWorkerPriority` | `ProgressiveOptions.cpu_worker_priority` |  |
| Threads | `--threads` | none | `Limits::threads` | `Limits.threads` | prism: key: the host process owns its threads |
| Denoise | `--denoise` | `prism:denoise:enabled` | `SessionOptions::denoise`, `SessionOptions::denoisedColor` | `SessionOptions.denoise`, `SessionOptions.denoised_color` |  |
| Denoise every N passes | none | `prism:denoise:interval` | `ProgressiveOptions::denoiseInterval` | `ProgressiveOptions.denoise_interval` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| Denoise quality | `--denoise-quality` | `prism:denoise:quality` | `DenoiseSettings::quality` | `DenoiseSettings.quality` |  |
| Denoiser memory limit | `--denoise-memory-budget-mib` | `prism:denoise:memoryBudgetMiB` | `DenoiseSettings::memoryBudgetMiB` | `DenoiseSettings.memory_budget_mib` |  |
| Denoise prefilter | `--denoise-prefilter` | `prism:denoise:prefilter` | `DenoiseSettings::prefilter` | `DenoiseSettings.prefilter` |  |
| Denoise HDR | none | none | `DenoiseSettings::hdr` | `DenoiseSettings.hdr` | CLI flag: the colour layers are linear HDR, the default; prism: key: the colour layers are linear HDR, the default |
| Preview | none | `prism:preview:enabled` | `ProgressiveOptions::previewEnabled` | `ProgressiveOptions.preview_enabled` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| Adaptive preview | none | `prism:preview:adaptive` | `ProgressiveOptions::adaptivePreview` | `ProgressiveOptions.adaptive_preview` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| Preview target time | none | `prism:preview:targetMs` | `ProgressiveOptions::previewTargetMs` | `ProgressiveOptions.preview_target_ms` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| Preview maximum dimension | none | `prism:preview:maxDimension` | `ProgressiveOptions::previewMaxDimension` | `ProgressiveOptions.preview_max_dimension` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| Refinement delay | none | `prism:preview:refinementDelayMs` | `ProgressiveOptions::refinementDelayMs` | `ProgressiveOptions.refinement_delay_ms` | CLI flag: interactive viewport behaviour; a final render has no live preview |
| Preview shading | none | `prism:preview:mode` | none | none | CLI flag: interactive viewport behaviour; a final render has no live preview; C++ field: a Hydra viewport preview; sessions keep the path-traced preview; Python: a Hydra viewport preview; sessions keep the path-traced preview |
| Preview minimum scale | none | `prism:preview:minScale` | none | none | CLI flag: interactive viewport behaviour; a final render has no live preview; C++ field: a Hydra viewport preview; sessions keep the path-traced preview; Python: a Hydra viewport preview; sessions keep the path-traced preview |
| Samples before the render replaces the preview | none | `prism:preview:holdSamples` | none | none | CLI flag: interactive viewport behaviour; a final render has no live preview; C++ field: a Hydra viewport preview; sessions keep the path-traced preview; Python: a Hydra viewport preview; sessions keep the path-traced preview |
| Longest preview hold | none | `prism:preview:holdMs` | none | none | CLI flag: interactive viewport behaviour; a final render has no live preview; C++ field: a Hydra viewport preview; sessions keep the path-traced preview; Python: a Hydra viewport preview; sessions keep the path-traced preview |
| Selection outline | none | `prism:selection:outline` | none | none | CLI flag: selection display of the Hydra viewport; C++ field: selection display of the Hydra viewport; Python: selection display of the Hydra viewport |
| Selection outline radius | none | `prism:selection:outlineRadius` | none | none | CLI flag: selection display of the Hydra viewport; C++ field: selection display of the Hydra viewport; Python: selection display of the Hydra viewport |
| Use the host's selection settings | none | `prism:selection:useHostSettings` | none | none | CLI flag: selection display of the Hydra viewport; C++ field: selection display of the Hydra viewport; Python: selection display of the Hydra viewport |
| Prism's own Hydra tasks | none | `prism:hydra:nativeTasks` | none | none | CLI flag: task handling of a Hydra host; C++ field: task handling of a Hydra host; Python: task handling of a Hydra host |
| Keep the picture on the GPU | none | `prism:hydra:gpuPresentation` | none | none | CLI flag: viewport of a Hydra host; C++ field: viewport of a Hydra host; Python: viewport of a Hydra host |
| Host render thread priority | none | `prism:hydra:hostThreadPriority` | none | none | CLI flag: the priority of a Hydra host's own render thread; C++ field: the priority of a Hydra host's own render thread; Python: the priority of a Hydra host's own render thread |
| Keep the render storage between camera moves | none | `prism:hydra:keepPassScratch` | `ProgressiveOptions::keepPassScratch` | `ProgressiveOptions.keep_pass_scratch` | CLI flag: interactive viewport behaviour; a final render renders once |
| OpenColorIO config | `--ocio-config` | `prism:color:ocioConfig` | `ColorOptions::config` | `ColorOptions.config` |  |
| Working space | `--working-space` | `prism:color:workingSpace` | `ColorOptions::workingSpace` | `ColorOptions.working_space` |  |
| Display | `--display` | `prism:color:display` | `ColorOptions::display` | `ColorOptions.display` |  |
| View | `--view` | `prism:color:view` | `ColorOptions::view` | `ColorOptions.view` |  |
| Output space | `--output-space` | `prism:color:outputSpace` | `ColorOptions::outputSpace` | `ColorOptions.output_space` |  |
| Rendering colour space | none | `renderingColorSpace` | `ColorOptions::renderingColorSpace` | `ColorOptions.rendering_color_space` | CLI flag: read from the RenderSettings prim's renderingColorSpace attribute; --working-space overrides it |
| Exposure | `--exposure` | `prism:color:exposure` | `RenderSettings::exposure` | `RenderSettings.exposure` |  |
| Image width | `--width` | none | `SessionOptions::width` | `SessionOptions.width` | prism: key: a RenderSettings prim's resolution attribute (UsdRender) sets it |
| Image height | `--height` | none | `SessionOptions::height` | `SessionOptions.height` | prism: key: a RenderSettings prim's resolution attribute (UsdRender) sets it |
| Data window | `--data-window` | none | `SessionOptions::dataWindow` | `SessionOptions.data_window` | prism: key: a RenderSettings prim's dataWindowNDC attribute (UsdRender) sets it |
| Pixel aspect ratio | none | none | `SessionOptions::pixelAspectRatio` | `SessionOptions.pixel_aspect_ratio` | CLI flag: a RenderSettings prim's pixelAspectRatio attribute (UsdRender) sets it; prism: key: UsdRender's pixelAspectRatio attribute |
| Aspect ratio conform policy | none | none | `SessionOptions::conformPolicy` | `SessionOptions.conform_policy` | CLI flag: a RenderSettings prim's aspectRatioConformPolicy attribute (UsdRender) sets it; prism: key: UsdRender's aspectRatioConformPolicy attribute |
| Camera | `--camera` | none | `SessionOptions::camera`, `SessionOptions::cameraDesc` | `SessionOptions.camera`, `SessionOptions.camera_desc` | prism: key: a RenderSettings prim's camera relationship (UsdRender) sets it |
| Rendered AOVs | none | none | `SessionOptions::aovs` | `SessionOptions.aovs` | CLI flag: a RenderProduct's render vars select them; prism: key: UsdRender's RenderVar prims select them |
| Material AOVs | `--material-aov` | none | `SessionOptions::materialAovs`, `SceneOptions::materialOutputs` | `SessionOptions.material_aovs`, `SceneOptions.material_outputs` | prism: key: a RenderProduct's render vars select them |
| UV layout output | none | none | `SessionOptions::uvLayout` | `SessionOptions.uv_layout` | CLI flag: an SDK feature for baking; prism: key: an SDK feature for baking |
| Device fallback | none | none | `SessionOptions::allowFallback` | `SessionOptions.allow_fallback` | CLI flag: a named device that cannot be created is an error; --device auto falls back to the CPU; prism: key: the delegate always falls back to the CPU, with a warning |
| Strict mode | `--strict` | none | `SceneOptions::strict` | `SceneOptions.strict` | prism: key: a mode of the tool, not a render setting |
| Default dome | `--default-dome` | **missing** | `SceneOptions::defaultDome` | `SceneOptions.default_dome` | prism: key: a Hydra host's own dome (usdview's) lights the scene; a prism: key for the default dome is not decided |
| Default dome texture | none | none | `SceneOptions::defaultDomeTexture` | `SceneOptions.default_dome_texture` | CLI flag: the CLI uses the shipped texture; prism: key: the delegate uses the shipped texture |
| Time codes per second | none | none | `SceneOptions::timeCodesPerSecond` | `SceneOptions.time_codes_per_second` | CLI flag: read from the stage; prism: key: read from the stage |
| glTF light scale | `--gltf-light-scale` | none | `gltf::LoadOptions::lightScale` | `gltf.load(light_scale)` | prism: key: an import option of one file format |
| glTF material variant | `--gltf-variant` | none | `gltf::LoadOptions::variant` | `gltf.load(variant)` | prism: key: an import option of one file format |
| Time code | `--time` | none | `usd::LoadOptions::time` | `usd.load(time)` | prism: key: the Hydra host owns the frame time |
| Material binding purposes | none | none | `usd::LoadOptions::bindingPurposes` | `usd.load(binding_purposes)` | CLI flag: a RenderSettings prim's materialBindingPurposes attribute sets them; prism: key: UsdRender's materialBindingPurposes attribute |
| Included purposes | none | none | `usd::LoadOptions::includedPurposes` | `usd.load(included_purposes)` | CLI flag: a RenderSettings prim's includedPurposes attribute sets them; prism: key: UsdRender's includedPurposes attribute |
| Dome lights of the stage | `--env` | none | `usd::LoadOptions::domes` | `usd.load(domes)` | prism: key: an input of the tool: an environment image replaces the stage's domes |
| Load the stage's cameras | none | none | `usd::LoadOptions::cameras` | `usd.load(cameras)` | CLI flag: the CLI reads the camera it renders with; prism: key: the Hydra host owns its cameras |
| Motion over the cameras' shutters | none | none | `usd::LoadOptions::cameraShutters` | `usd.load(camera_shutters)` | CLI flag: the CLI always reads motion over its views' shutters; prism: key: the Hydra host owns the cameras and their shutters |
| Material overrides | none | none | `usd::LoadOptions::materialOverrides` | `usd.load(material_overrides)` | CLI flag: used by the material preview (--material); prism: key: the material preview binds its material this way |
| Shadow catchers of a USD load | `--shadow-catcher` | none | `usd::LoadOptions::shadowCatchers` | `usd.load(shadow_catchers)` | prism: key: the scene marks them: primvars:prism:shadowCatcher |
| Shutter of a USD load | none | none | `usd::LoadOptions::shutter` | `usd.load(shutter)` | CLI flag: --shutter sets it; prism: key: the camera's shutter attributes |
| Environment image | `--env` | none | none | none | prism: key: a DomeLight in the scene; C++ field: Scene::addEnvironment; Python: Scene.add_environment |
| Environment colour | `--env-color` | none | none | none | prism: key: a DomeLight in the scene; C++ field: Scene::addEnvironment; Python: Scene.add_environment |
| Environment exposure | `--env-exposure` | none | `EnvironmentDesc::exposure` | `EnvironmentDesc.exposure` | prism: key: a DomeLight's exposure attribute |
| Log level | none | none | `RendererOptions::logLevel` | `RendererOptions.log_level` | CLI flag: the CLI prints warnings and errors to standard error; prism: key: the host's diagnostics |
| Log sink | none | none | `RendererOptions::log` | none | CLI flag: the CLI prints to standard error; prism: key: the host's diagnostics; Python: Python sends diagnostics to its logger (log=True) or reads Scene.diagnostics() |
| Debug categories | none | none | `RendererOptions::debugCategories` | `RendererOptions.debug_categories` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Device option disableMetal | none | none | `DeviceOptions::disableMetal` | `DeviceOptions.disable_metal` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Device option disableVulkan | none | none | `DeviceOptions::disableVulkan` | `DeviceOptions.disable_vulkan` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Device option initialTextureBudgetMiB | none | none | `DeviceOptions::initialTextureBudgetMiB` | `DeviceOptions.initial_texture_budget_mib` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Device option initialTexturePrecision | none | none | `DeviceOptions::initialTexturePrecision` | `DeviceOptions.initial_texture_precision` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit materialCacheMiB | none | none | `Limits::materialCacheMiB` | `Limits.material_cache_mib` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit materialThreads | none | none | `Limits::materialThreads` | `Limits.material_threads` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit preparationMiB | none | none | `Limits::preparationMiB` | `Limits.preparation_mib` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit textureCacheMiB | none | none | `Limits::textureCacheMiB` | `Limits.texture_cache_mib` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit textureOpenFiles | none | none | `Limits::textureOpenFiles` | `Limits.texture_open_files` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit texturePrepareMiB | none | none | `Limits::texturePrepareMiB` | `Limits.texture_prepare_mib` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit textureThreads | none | none | `Limits::textureThreads` | `Limits.texture_threads` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Limit textureWriterThreads | none | none | `Limits::textureWriterThreads` | `Limits.texture_writer_threads` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Material option generationCache | none | none | `MaterialOptions::generationCache` | `MaterialOptions.generation_cache` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Material option materialxLibraries | none | none | `MaterialOptions::materialxLibraries` | `MaterialOptions.materialx_libraries` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Material option materialxMdlPath | none | none | `MaterialOptions::materialxMdlPath` | `MaterialOptions.materialx_mdl_path` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Material option mdlResourceMode | none | none | `MaterialOptions::mdlResourceMode` | `MaterialOptions.mdl_resource_mode` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Material option parallelTexturePreparation | none | none | `MaterialOptions::parallelTexturePreparation` | `MaterialOptions.parallel_texture_preparation` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Texture option backgroundWrites | none | none | `TextureOptions::backgroundWrites` | `TextureOptions.background_writes` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Texture option compression | none | none | `TextureOptions::compression` | `TextureOptions.compression` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |
| Texture option nativeSampler | none | none | `TextureOptions::nativeSampler` | `TextureOptions.native_sampler` | CLI flag: environment variable only (PRISM_*); prism: key: environment variable only (PRISM_*) |

## Command-line flags that are not settings

| Flag | What it is |
| --- | --- |
| `--cache-info` | command |
| `--cache-trim` | command |
| `--camera-position` | explicit camera |
| `--camera-target` | explicit camera |
| `--camera-up` | explicit camera |
| `--clear-cache` | command |
| `--defocus-angle` | explicit camera lens |
| `--export-mtlx` | writes the converted document |
| `--focus-distance` | explicit camera lens |
| `--help` | command |
| `--list-devices` | command |
| `--material` | input material (the preview scene) |
| `--material-name` | input selection |
| `--no-banner` | terminal output |
| `--no-progress` | terminal output |
| `--output` | output file |
| `--output-dir` | output folder |
| `--output-oiio-attrib` | output file attribute (per product setting prism:output:oiioAttributes) |
| `--profile` | terminal output |
| `--render-settings` | selects the RenderSettings prim |
| `--scene` | input file |
| `--self-test` | command |
| `--version` | command |
| `--vfov` | explicit camera lens |
| `-h` | command |
