// MDLMaterial's construction: the MaterialX -> MDL -> native code pipeline,
// the uniform evaluations of the compiled program, and the declared outputs.

#include "material/mdl/mdl_material.h"
#include "core/exit_guard.h"
#include "material/mdl/class_programs.h"
#include "material/mdl/material_compiler_internal.h"
#include "core/numeric_locale.h"
#include "motion/motion_layer.h"
#include "integrator/cpp/hlsl_math.h"
#include "integrator/dispersion.h"

#include <cstdio>

bool ResolveObjectSpace(prism::ObjectSpace const& space, prism::ObjectTransform* out)
{
    if (space.moving && !space.moving->transform.empty()) {
        *out = prism::ObjectTransformOf(space.moving->object * space.moving->transformAt(space.time));
        return true;
    }
    if (!space.fixed) return false;
    *out = prism::ObjectTransformOf(*space.fixed);
    return true;
}

// Where a document's textures are: beside it, or where the SDK looks for the
// textures of its module.
static std::vector<std::filesystem::path> TextureFolders(std::string const& mtlxPath, mdl::Context const& context)
{
    std::vector<std::filesystem::path> folders{prism::Utf8Path(mtlxPath).parent_path()};
    for (std::string const& directory : context.get_resource_paths()) folders.push_back(prism::Utf8Path(directory));
    return folders;
}

class MDLMaterial::OutputPrograms final : public prism::MaterialOutputs {
public:
    OutputPrograms(const std::vector<prism::MaterialOutputDesc>& outputs, const MaterialX::DocumentPtr& doc,
                   const std::string& materialName, const std::string& mtlxPath, MDLGenerator& generator,
                   mdl::MaterialCompiler& compiler, mdl::Context& context,
                   const prism::MaterialSettings& settings)
        : m_infos(outputs.size()), m_failures(outputs.size()), m_targets(outputs.size()),
          m_seconds(outputs.size(), 0.0)
    {
        for (size_t k = 0; k < outputs.size(); ++k) {
            const auto start = std::chrono::steady_clock::now();
            prism::MaterialOutputInfo& info = m_infos[k];
            std::string& failure = m_failures[k];
            info.name = outputs[k].name;
            info.source = outputs[k].source.empty() ? outputs[k].name : outputs[k].source;
            prism::materialx::OutputElement element;
            failure = prism::materialx::AddOutputElement(doc, materialName, info.source,
                                                         "prism_output_" + std::to_string(k), element);
            info.type = element.type;
            info.channels = element.channels;
            GeneratedMDL gen;
            if (failure.empty()) {
                gen = generator.generate(element.output, *settings.color, settings.mediaUnits);
                if (!gen.success) failure = "MDL generation failed: " + gen.error_message;
                else if (!prism::materialx::UnscaleOutputIntensity(gen.mdl_source))
                    failure = std::string("the MDL generator of MaterialX ") + MaterialX::getVersionString() +
                              " no longer wraps outputs as 'intensity : finalOutput__ * math::PI,'";
            }
            if (failure.empty()) {
                mdl::CompiledMaterial compiled = compiler.compile(gen, mtlxPath);
                if (!compiled.success) {
                    failure = "MDL compilation failed: " + compiled.error_message;
                } else {
                    mdl::ClassObserverPause pause;
                    mdl::BackendCompiler backend(context, settings.mdlResourceMode, nullptr);
                    m_targets[k] = backend.generate_target_code(compiled);
                    if (!m_targets[k].success)
                        failure = "backend compilation failed: " + m_targets[k].error_message;
                }
                compiled.release();
            }
            info.valid = failure.empty() && m_targets[k].program &&
                         m_targets[k].program->functions.surface_emission_intensity_function_index != ~mi::Size(0);
            if (failure.empty() && !info.valid) failure = "the compiled output has no value";
            if (info.valid && m_targets[k].program->uniform_emission) {
                // The same everywhere: evaluated once, at any point.
                RTCRayHit miss{};
                miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
                RayHit hit(miss);
                hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
                hit.tangent = Float3(1.0f, 0.0f, 0.0f);
                hit.front_face = true;
                std::vector<float> value(info.channels);
                if (run(k, hit, value.data())) info.constant = std::move(value);
            }
            m_seconds[k] = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (PrismMdlVerbose())
                std::cout << std::format("[MDLMaterial] output '{}' ({}): {} in {:.3f} s\n", info.name,
                                         info.source, info.valid ? "compiled" : failure, m_seconds[k]);
        }
    }

    std::vector<prism::MaterialOutputInfo> const& infos() const override { return m_infos; }
    std::string const& failure(size_t k) const override { return m_failures[k]; }
    bool evaluate(size_t k, RayHit const& hit, float* values) const override
    {
        auto const& info = m_infos[k];
        if (info.constant) {
            std::copy(info.constant->begin(), info.constant->end(), values);
            return true;
        }
        if (!info.valid) {
            std::fill_n(values, info.channels, prism::material_outputs::kFailedValue);
            return false;
        }
        if constexpr (prism::material_outputs::kZeroDerivatives) {
            RayHit sharp = hit;
            sharp.texture_footprint = {};
            sharp.dpdx = sharp.dpdy = Float3(0.0f);
            return run(k, sharp, values);
        } else {
            return run(k, hit, values);
        }
    }
    // Compile seconds of output k (generation, MDL and native code).
    double seconds(size_t k) const { return m_seconds[k]; }
    // Keeps the compiler of outputs compiled without a render program.
    void own(std::unique_ptr<mdl::MaterialCompiler> compiler) { m_ownedCompiler = std::move(compiler); }
    // Some output's program may read object space (mdl::ReadsObjectSpace).
    bool readsObjectSpace() const
    {
        return std::any_of(m_targets.begin(), m_targets.end(), [](mdl::TargetCode const& target) {
            return target.program && mdl::ReadsObjectSpace(*target.program);
        });
    }

private:
    std::unique_ptr<mdl::MaterialCompiler> m_ownedCompiler;
    bool run(size_t k, RayHit const& hit, float* values) const
    {
        mdl::TargetCode const& target = m_targets[k];
        const unsigned channels = m_infos[k].channels;
        ShadingStateData ss;
        BuildShadingState(hit, ss, target.program->ro_data_segment, target.program->texture_spaces,
                          target.program->uses_transforms);
        auto const& code = *target.program->target_code;
        auto const& functions = target.program->functions;
        mi::Float32_3 value(0.0f, 0.0f, 0.0f);
        if (code.execute_init(functions.init_function_index, ss.base(), target.texture_handler(),
                              target.argument_data()) != 0 ||
            code.execute(functions.surface_emission_intensity_function_index, ss.base(), target.texture_handler(),
                         target.argument_data(), &value) != 0) {
            std::fill_n(values, channels, prism::material_outputs::kFailedValue);
            return false;
        }
        const float v[3] = {value.x, value.y, value.z};
        std::copy_n(v, channels, values);
        return true;
    }

    std::vector<prism::MaterialOutputInfo> m_infos;
    std::vector<std::string> m_failures;
    std::vector<mdl::TargetCode> m_targets;
    std::vector<double> m_seconds;
};

bool MDLMaterial::readsObjectSpace() const
{
    return m_valid && ((m_target.program && mdl::ReadsObjectSpace(*m_target.program)) ||
                       (m_outputs && m_outputs->readsObjectSpace()));
}

prism::MaterialTraits MDLMaterial::traits() const
{
    prism::MaterialTraits traits;
    traits.interior = mayEnterInterior();
    traits.cutout = !provenOpaque();
    traits.thinWall = thinTransmissive();
    traits.emits = m_varyingEmission || m_uniformEmission.has_value();
    traits.connectedEmission = m_uniformEmission.has_value() || (m_varyingEmission && diffuseEmission());
    traits.dispersive = dispersive();
    traits.smoothGlass = smoothGlassIor() > 0.0f;
    return traits;
}

void MDLMaterial::noteTraits(prism::VaryingEmitterSignal& signal) const
{
    if (!m_valid) return;
    if (m_varyingEmission) signal.Note();
    signal.NoteMaterial(traits());
}

MDLMaterial::MDLMaterial(mdl::TargetCode boundTarget, prism::VaryingEmitterSignal* varyingEmitters)
    : m_target(std::move(boundTarget)), m_valid(m_target.success)
{
    evaluateEmittingSides();
    evaluateUniformThinWalled();
    evaluateUniformCutout();
    evaluateUniformEmission();
    if (m_varyingEmission && varyingEmitters) varyingEmitters->Note();
    evaluateTransmission();
    evaluateVolume();
    evaluateIndexMatch();
    evaluateSmoothGlass();
    evaluateSmoothLobes();
    evaluateDiffuseEmission();
    if (varyingEmitters && m_valid) varyingEmitters->NoteMaterial(traits());
}

MDLMaterial::MDLMaterial(const std::string& mtlx_path,
                         mdl::Context& mdl_context,
                         const std::string& mx_libraries_path,
                         const std::string& mx_mdl_path,
                         const prism::MaterialSettings& settings,
                         const std::string& material_name,
                         CompilationTimings* timings,
                         const CompileSelector& select,
                         const std::string& log_label,
                         const std::vector<prism::MaterialOutputDesc>& outputs,
                         const std::vector<prism::MaterialOutputDesc>& scene_outputs)
{
    prism::ScopedCNumericLocale numericLocale;
    if (!settings.color) throw std::invalid_argument("MDLMaterial needs a colour management");
    // The compile reports to the renderer's logger (the calling thread's
    // if the settings carry none).
    prism::logging::Bind logBinding(settings.logger ? settings.logger : &prism::logging::Current());
    // Textures the compiler cannot use name this material, unless the
    // caller named it already (strict mode, prism::MaterialProblem).
    std::optional<prism::logging::ProblemScope> problemScope;
    if (!prism::logging::ProblemScope::Active())
        problemScope.emplace(log_label.empty() ? mtlx_path : log_label);
    prism::PreparationAdmission::Reservation admission(
        prism::PreparationAdmission::Shared(), prism::kMaterialCompileReservationBytes);
    if (PrismMdlVerbose())
        std::cout << "[MDLMaterial] Compiling: " << mtlx_path << "\n";

    // Load and repair the document, then generate MDL from it.
    // Shared across materials: constructing a generator loads the whole
    // MaterialX standard library.
    const auto generationStart = std::chrono::steady_clock::now();
    MDLGenerator& generator = *MDLGenerator::workerLocal(mx_libraries_path, settings.color.get());
    DocumentLoader doc_loader(generator.get_stdlib(), true, settings.sssFallback);
    ConfigureLoader(doc_loader, settings, mx_libraries_path, mx_mdl_path, log_label);
    doc_loader.setMaterial(material_name);

    MaterialX::DocumentPtr doc = doc_loader.load(mtlx_path);
    if (doc) m_documentTangentFree = prism::materialx::tangent::FreeDocument(*doc) ? 1 : 0;
    if (timings) timings->loadSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - generationStart).count();
    if (!doc) {
        std::cerr << "[MDLMaterial] ERROR: Failed to load " << mtlx_path << "\n";
        m_valid = false;
        return;
    }

    // Resolve material name — use provided name or find the first material node
    std::string mat_name = material_name;
    if (mat_name.empty()) {
        auto materials = doc->getMaterialNodes();
        if (materials.empty()) {
            std::cerr << "[MDLMaterial] ERROR: No material nodes found in " << mtlx_path << "\n";
            m_valid = false;
            return;
        }
        mat_name = materials[0]->getName();
        if (PrismMdlVerbose())
            std::cout << "[MDLMaterial] Auto-detected material: " << mat_name << "\n";
    }

    // Generated wrapper identifiers otherwise inherit scene material names
    // (Material_0, Material_1, ...), making equivalent standalone and
    // Hydra graphs compile as distinct MDL classes. Resolve the selected
    // node first, then give only that terminal wrapper a stable name.
    const std::optional<std::array<float, 3>> baseAlbedo = doc_loader.baseAlbedo(mat_name);
    MaterialX::NodePtr selectedMaterial;
    for (const auto& material : doc->getMaterialNodes()) {
        if (material->getName() == mat_name) {
            selectedMaterial = material;
            break;
        }
    }
    if (selectedMaterial) {
        selectedMaterial->setName("PrismMaterial");
        mat_name = selectedMaterial->getName();
    }
    MDLGenerator::prepareTextures(doc, mat_name, TextureFolders(mtlx_path, mdl_context));

    GeneratedMDL gen = generator.generate(doc, mat_name, *settings.color, settings.generationCache,
                                          settings.mediaUnits);
    m_generated_uniforms = gen.uniforms;
    if (timings) timings->generationSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - generationStart).count();
    if (timings) timings->persistentGenerationCacheHit =
        gen.generationPersistentCacheHit;
    if (timings) {
        timings->generationCalls = gen.generationCacheHit ? 0 : 1;
        timings->templateCacheHit = gen.generationCacheHit;
    }
    if (!gen.success) {
        std::cerr << "[MDLMaterial] ERROR: MDL generation failed: " << gen.error_message << "\n";
        m_valid = false;
        return;
    }
    // The process exits (core/exit_guard.h): no further SDK work, the result
    // is never used.
    if (prism::exit_guard::Exiting()) {
        m_valid = false;
        return;
    }

    // Class compile: load the MDL module into the SDK and compile it.
    const auto compilationStart = std::chrono::steady_clock::now();
    m_compiler = std::make_unique<mdl::MaterialCompiler>(mdl_context, mx_mdl_path);
    m_compiled = m_compiler->compile(gen, mtlx_path,
        select ? select(gen) : mdl::CompileSpecification{});
    m_foldedParameters = !m_compiled.folded_parameters.empty();
    if (timings) timings->classCompilationSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - compilationStart).count();
    if (timings) timings->foldedParameters = m_foldedParameters;

    if (!m_compiled.success) {
        std::cerr << "[MDLMaterial] ERROR: Compilation failed: " << m_compiled.error_message << "\n";
        m_valid = false;
        return;
    }
    if (prism::exit_guard::Exiting()) {
        m_valid = false;
        return;
    }

    // Native JIT: the class as native CPU code.
    mdl::BackendCompiler backend(mdl_context, settings.mdlResourceMode, settings.varyingEmitters.get(),
                                 settings.programEvents.get());
    m_target = backend.generate_target_code(m_compiled);
    if (timings) timings->nativeJitSeconds = m_target.nativeJitSeconds;

    if (!m_target.success) {
        std::cerr << "[MDLMaterial] ERROR: Backend compilation failed: " << m_target.error_message << "\n";
        m_compiled.release();
        m_valid = false;
        return;
    }

    // Native target code and its copied argument block are self-contained.
    // Commit and release the compiled DAG/transaction now instead of
    // retaining one SDK transaction for every live scene material.
    m_compiled.release();
    m_valid = true;
    evaluateEmittingSides();
    evaluateUniformThinWalled();
    evaluateUniformCutout();
    evaluateUniformEmission();
    if (m_varyingEmission && settings.varyingEmitters) settings.varyingEmitters->Note();
    evaluateTransmission();
    evaluateVolume();
    evaluateIndexMatch();
    evaluateSmoothGlass();
    evaluateSmoothLobes();
    evaluateDiffuseEmission();
    if (settings.varyingEmitters) settings.varyingEmitters->NoteMaterial(traits());
    if (baseAlbedo && gen.texture_paths.empty())
        checkBaseAlbedo(*baseAlbedo, log_label.empty() ? mtlx_path : log_label);
    // Declared outputs: on the document as repaired and rendered, after
    // the render program (which they leave unchanged).
    if (const auto declared = DeclaredOutputs(outputs, scene_outputs, doc, mat_name); !declared.empty())
        m_outputs = std::make_unique<OutputPrograms>(declared, doc, mat_name, mtlx_path, generator,
                                                     *m_compiler, mdl_context, settings);
    // NOTE: prints the *resolved* name (material_name may be empty)
    if (PrismMdlVerbose())
        std::cout << "[MDLMaterial] OK: " << m_target.program->target_code->get_callable_function_count()
                  << " functions compiled from '" << mat_name << "'\n";
}

MDLMaterial::~MDLMaterial() {
    m_compiled.release();
}

std::vector<prism::MaterialOutputDesc> MDLMaterial::DeclaredOutputs(
    const std::vector<prism::MaterialOutputDesc>& declared,
    const std::vector<prism::MaterialOutputDesc>& sceneLevel, const MaterialX::DocumentPtr& doc,
    const std::string& materialName)
{
    prism::ScopedCNumericLocale numericLocale;
    std::vector<prism::MaterialOutputDesc> result = declared;
    for (const auto& output : sceneLevel) {
        const bool named = std::any_of(result.begin(), result.end(),
                                       [&](const auto& other) { return other.name == output.name; });
        const std::string& source = output.source.empty() ? output.name : output.source;
        if (!named && prism::materialx::HasOutputSource(doc, materialName, source)) result.push_back(output);
    }
    return result;
}

std::shared_ptr<prism::MaterialOutputs> MDLMaterial::CompileOutputs(
    const std::string& mtlx_path, mdl::Context& mdl_context, const std::string& mx_libraries_path,
    const std::string& mx_mdl_path, const prism::MaterialSettings& settings, const std::string& material_name,
    const std::vector<prism::MaterialOutputDesc>& scene_outputs, const std::string& log_label)
{
    prism::ScopedCNumericLocale numericLocale;
    if (!settings.color || scene_outputs.empty()) return nullptr;
    prism::logging::Bind logBinding(settings.logger ? settings.logger : &prism::logging::Current());
    std::optional<prism::logging::ProblemScope> problemScope;
    if (!prism::logging::ProblemScope::Active())
        problemScope.emplace(log_label.empty() ? mtlx_path : log_label);
    MDLGenerator& generator = *MDLGenerator::workerLocal(mx_libraries_path, settings.color.get());
    DocumentLoader doc_loader(generator.get_stdlib(), true, settings.sssFallback);
    ConfigureLoader(doc_loader, settings, mx_libraries_path, mx_mdl_path, log_label);
    doc_loader.setMaterial(material_name);
    MaterialX::DocumentPtr doc = doc_loader.load(mtlx_path);
    if (!doc) throw std::runtime_error("cannot load " + mtlx_path);
    std::string mat_name = material_name;
    if (mat_name.empty()) {
        const auto materials = doc->getMaterialNodes();
        if (materials.empty()) return nullptr;
        mat_name = materials[0]->getName();
    }
    // As the constructor names the selected material.
    for (const auto& material : doc->getMaterialNodes())
        if (material->getName() == mat_name) {
            material->setName("PrismMaterial");
            mat_name = material->getName();
            break;
        }
    const auto declared = DeclaredOutputs({}, scene_outputs, doc, mat_name);
    if (declared.empty()) return nullptr;
    auto compiler = std::make_unique<mdl::MaterialCompiler>(mdl_context, mx_mdl_path);
    auto programs = std::make_shared<OutputPrograms>(declared, doc, mat_name, mtlx_path, generator, *compiler,
                                                     mdl_context, settings);
    programs->own(std::move(compiler));
    return programs;
}

std::unique_ptr<MDLMaterial::ClassProbe> MDLMaterial::ProbeClass(
    const std::string& mtlx_path, mdl::Context& mdl_context, const std::string& mx_libraries_path,
    const std::string& mx_mdl_path, const prism::MaterialSettings& settings, const std::string& material_name,
    const std::string& log_label)
{
    prism::ScopedCNumericLocale numericLocale;
    if (!settings.color) throw std::invalid_argument("MDLMaterial needs a colour management");
    prism::logging::Bind logBinding(settings.logger ? settings.logger : &prism::logging::Current());
    std::optional<prism::logging::ProblemScope> problemScope;
    if (!prism::logging::ProblemScope::Active())
        problemScope.emplace(log_label.empty() ? mtlx_path : log_label);
    prism::PreparationAdmission::Reservation admission(
        prism::PreparationAdmission::Shared(), prism::kMaterialCompileReservationBytes);
    MDLGenerator& generator = *MDLGenerator::workerLocal(mx_libraries_path, settings.color.get());
    DocumentLoader doc_loader(generator.get_stdlib(), true, settings.sssFallback);
    ConfigureLoader(doc_loader, settings, mx_libraries_path, mx_mdl_path, log_label);
    doc_loader.setMaterial(material_name);
    MaterialX::DocumentPtr doc;
    {
        DocumentLoader::PruneKeep keep({}, true);
        doc = doc_loader.load(mtlx_path);
    }
    if (!doc) return nullptr;
    std::string mat_name = material_name;
    if (mat_name.empty()) {
        const auto materials = doc->getMaterialNodes();
        if (materials.empty()) return nullptr;
        mat_name = materials[0]->getName();
    }
    // As the constructor names the selected material.
    for (const auto& material : doc->getMaterialNodes())
        if (material->getName() == mat_name) {
            material->setName("PrismMaterial");
            mat_name = material->getName();
            break;
        }
    MDLGenerator::prepareTextures(doc, mat_name, TextureFolders(mtlx_path, mdl_context));
    GeneratedMDL gen = generator.generate(doc, mat_name, *settings.color, settings.generationCache);
    if (!gen.success || prism::exit_guard::Exiting()) return nullptr;
    mdl::MaterialCompiler compiler(mdl_context, mx_mdl_path);
    mdl::CompiledMaterial compiled = compiler.compile(gen, mtlx_path);
    if (!compiled.success) return nullptr;
    auto probe = std::make_unique<ClassProbe>();
    auto* transaction = compiled.transaction.get();
    const auto& material = compiled.compiled_material;
    probe->key = mdl::detail::ClassProgramHash(material.get(), mdl_context.get_factory(), transaction);
    {
        mi::base::Handle<mi::neuraylib::IValue_factory> values(
            mdl_context.get_factory()->create_value_factory(transaction));
        for (mi::Size i = 0; i < material->get_parameter_count(); ++i) {
            ClassProbe::Parameter parameter;
            const char* name = material->get_parameter_name(i);
            parameter.name = name ? name : "";
            for (const auto& uniform : gen.uniforms)
                if (uniform.name == parameter.name) parameter.path = uniform.path;
            mi::base::Handle<const mi::neuraylib::IValue> value(material->get_argument(i));
            parameter.resource = !value || mdl::detail::ContainsResource(value.get());
            if (value) parameter.value = mdl::detail::ValueText(value.get(), values.get());
            probe->parameters.push_back(std::move(parameter));
        }
    }
    compiled.release();
    probe->uniforms = std::move(gen.uniforms);
    return probe;
}

Color3 MDLMaterial::checkBaseAlbedo(const std::array<float, 3>& expected, const std::string& label)
{
    RTCRayHit raw{};
    raw.ray.org_z = 1.0f;
    raw.ray.dir_z = -1.0f;
    raw.ray.tfar = 1.0f;
    raw.hit.Ng_z = 1.0f;
    raw.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(raw, nullptr, RTC_GEOMETRY_TYPE_USER);
    hit.n_s = hit.n;
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.5f;
    Material::PreparedShadingContext context;
    if (!prepare(hit, context)) return Color3(0.0f);
    context.hasXi = true;
    constexpr int kSamples = 64;
    Color3 sum(0.0f);
    unsigned seed = 1;
    for (int i = 0; i < kSamples; ++i) {
        // A rank-1 lattice over the four sample dimensions.
        constexpr int kGenerator[4] = {1, 19, 27, 41};
        for (int k = 0; k < 4; ++k)
            context.xi[k] = (float((i * kGenerator[k]) % kSamples) + 0.5f) / float(kSamples);
        const BRDFSample b = samplePrepared(hit, seed, context);
        if (b.scattered && !b.null_event && b.wi.z() > 0.0f) sum = sum + b.color;
    }
    const Color3 albedo = sum / float(kSamples);
    const float measured = std::max({albedo.x(), albedo.y(), albedo.z()});
    const float authored = std::max({expected[0], expected[1], expected[2]});
    if (measured < 0.2f * authored)
        std::cerr << std::format("[MDLMaterial] WARNING: {} reflects {:.3f} at normal incidence although its "
                                 "base colour is ({:.3f}, {:.3f}, {:.3f}): its diffuse lobe was lost in code "
                                 "generation (MaterialX {})\n",
                                 label, measured, expected[0], expected[1], expected[2],
                                 MaterialX::getVersionString());
    return albedo;
}


void MDLMaterial::ConfigureLoader(DocumentLoader& doc_loader, const prism::MaterialSettings& settings,
                                  const std::string& mx_libraries_path, const std::string& mx_mdl_path,
                                  const std::string& log_label)
{
    doc_loader.setVerbose(PrismMdlVerbose());
    doc_loader.setDistributeLibraryLayers(MDLGenerator::dropsLayerBaseUnderMix(mx_libraries_path));
    doc_loader.setZeroUnitIorReflections(MDLGenerator::reflectsAtUnitIor(mx_mdl_path));
    doc_loader.setLabel(log_label);
    doc_loader.setRepairs(MaterialXRepairs::Parse(settings.materialxRepairs));
    doc_loader.setUntaggedColorPolicy(settings.untaggedColors);
    doc_loader.setMediaUnits(settings.mediaUnits);
    if (!settings.images.empty()) {
        std::map<std::string, DocumentLoader::ImageSubstitution> images;
        for (auto const& [name, image] : settings.images) images[name] = {image.file, image.colorSpace};
        doc_loader.setImageSubstitutions(std::move(images));
    }
    if (settings.textureResolver)
        doc_loader.setTextureResolver([resolve = settings.textureResolver](
            std::string const& name, std::string const& source, std::string const& document) -> std::optional<std::string> {
            const prism::ResolvedMaterialTexture texture = resolve(name, source, document);
            if (texture.keep) return std::nullopt;
            if (!texture.problem.empty()) prism::logging::ReportProblem(name, texture.problem);
            // Problems the MDL compiler reports name the published copy.
            if (!texture.file.empty()) prism::logging::Current().aliasFile(texture.file, name);
            return texture.file;
        });
    const auto color = settings.color;
    doc_loader.setUniformColorConversion({color->materialXSpace(),
        [color](const std::string& space, std::array<float, 3>& rgb) {
            // Linear Rec.709 as the glTF converter's attenuation
            // colour (gltf_scene.cpp); other spaces through OpenColorIO.
            if (space == prism::color::kLightColorSpace) {
                const Float3 c = color->FromRec709(Float3(rgb[0], rgb[1], rgb[2]));
                rgb = {c.x(), c.y(), c.z()};
                return true;
            }
            if (color->Resolve(space).empty()) return false;
            color->ToWorkingSpace(space, rgb.data(), 1, 3);
            return true;
        }});
}

prism::MaterialOutputs const* MDLMaterial::outputs() const { return m_outputs.get(); }

double MDLMaterial::outputSeconds(size_t k) const { return m_outputs ? m_outputs->seconds(k) : 0.0; }

void MDLMaterial::evaluateEmittingSides() {
    m_surfaceEmits = m_backEmits = false;
    if (!m_valid || !m_target.program) return;
    auto const& program = *m_target.program;
    m_surfaceEmits = !program.emission_zero &&
        program.functions.surface_edf_function_index != ~mi::Size(0);
    m_backEmits = program.backface_emission &&
        program.functions.backface_edf_function_index != ~mi::Size(0);
}

void MDLMaterial::evaluateUniformThinWalled() {
    m_uniformThinWalled.reset();
    if (!m_valid || !m_target.program) return;
    if (m_target.program->functions.thin_walled_function_index == ~mi::Size(0)) {
        m_uniformThinWalled = false;
        return;
    }
    if (!m_target.program->uniform_thin_walled) return;
    RTCRayHit miss{};
    miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(miss);
    hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.0f;
    hit.front_face = true;
    ShadingStateData ss;
    build_shading_state(hit, ss);
    if (m_target.program->target_code->execute_init(m_target.program->functions.init_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return;
    m_uniformThinWalled = evaluate_thin_walled(ss.base());
}

void MDLMaterial::evaluateUniformCutout() {
    if (!m_valid || !m_target.program || !m_target.program->uniform_cutout ||
        (m_target.binding && m_target.binding->constant_cutout_opacity)) return;
    RTCRayHit miss{};
    miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(miss);
    hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.0f;
    hit.front_face = true;
    ShadingStateData ss;
    build_shading_state(hit, ss);
    if (m_target.program->target_code->execute_init(m_target.program->functions.init_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return;
    mi::Float32 opacity = 1.0f;
    if (m_target.program->target_code->execute(m_target.program->functions.cutout_opacity_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data(), &opacity) == 0 &&
        isFinite(opacity))
        m_uniformCutout = std::clamp(opacity, 0.0f, 1.0f);
}

void MDLMaterial::evaluateTransmission() {
    m_transmissive = false;
    m_thinTransmissive = false;
    if (!m_valid || !m_target.program) return;
    // Thin walls go on looking for a transmission that keeps its direction.
    const bool thin = m_uniformThinWalled && *m_uniformThinWalled;
    // The probes below sample one shading point. When the scattering varies
    // over the surface (a texture in a weight or tint), that point says
    // nothing about the others: a material that may transmit is taken to
    // transmit. Wrongly opaque, its walls would stop shadow rays the rest of
    // the surface lets through (provenOpaque), its single-sided back faces
    // would be culled and its interior left out of nested dielectrics;
    // wrongly transmissive, it only costs evaluations.
    if (!m_target.program->uniform_scattering && !m_target.program->reflection_only) {
        m_transmissive = true;
        m_thinTransmissive = thin;
        return;
    }
    for (const bool front : {true, false}) {
        for (const float cosine : {1.0f, 0.5f}) {
            RTCRayHit miss{};
            miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            RayHit hit(miss);
            hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
            hit.tangent = Float3(1.0f, 0.0f, 0.0f);
            hit.u = hit.v = 0.5f;
            hit.front_face = front;
            const float sine = std::sqrt(1.0f - cosine * cosine);
            hit.d = Float3(sine, 0.0f, -cosine);
            hit.o = hit.p - hit.d;
            for (int i = 0; i < 16; ++i) {
                const float xi[4] = {(float(i % 4) + 0.5f) / 4.0f, (float(i / 4) + 0.5f) / 4.0f,
                                     (float(i) + 0.5f) / 16.0f, (float(15 - i) + 0.5f) / 16.0f};
                unsigned seed = 1u + unsigned(i);
                const BRDFSample s = sampleWithState(hit, seed, nullptr, xi);
                if (s.scattered && s.transmitted && !s.null_event) {
                    m_transmissive = true;
                    const float length = s.wi.length();
                    if (thin && length > 0.0f && dot(s.wi, hit.d) >= (1.0f - 1e-4f) * length) {
                        m_thinTransmissive = true;
                        return;
                    }
                    if (!thin) return;
                }
            }
        }
    }
}

// Material::smoothGlassIor: how far (1 - cosine) a sampled event of smooth
// solid glass may leave the mirror or Snell direction. About 0.1 degree:
// manifold next-event estimation treats the glass as specular, and the path
// tracer leaves to it the paths within a degree of its solution.
static constexpr float kSmoothGlassSharp = 2e-6f;
// Below this |IOR - 1| the generalised half vector vanishes.
static constexpr float kSmoothGlassMinIorContrast = 0.02f;

void MDLMaterial::evaluateSmoothGlass() {
    m_smoothGlassIor = 0.0f;
    if (!m_valid || !m_target.program || !mayEnterInterior() || m_hasMedium || !m_uniformThinWalled ||
        dispersive())
        return;
    const auto cutout = constant_cutout();
    if (!cutout || *cutout < 1.0f) return;
    auto probeHit = [](float u, bool front, float cosine) {
        RTCRayHit miss{};
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit hit(miss);
        hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
        hit.tangent = Float3(1.0f, 0.0f, 0.0f);
        hit.u = hit.v = u;
        hit.front_face = front;
        const float sine = std::sqrt(std::max(0.0f, 1.0f - cosine * cosine));
        hit.d = Float3(sine, 0.0f, -cosine);
        hit.o = hit.p - hit.d;
        return hit;
    };
    float ior = 0.0f;
    for (const float u : {0.5f, 0.173f}) {
        PreparedShadingContext context;
        const std::optional<float> value = interiorIor(probeHit(u, true, 1.0f), context);
        if (!value || !(*value > 0.0f) || !isFinite(*value)) return;
        if (ior == 0.0f) ior = *value;
        else if (std::abs(*value - ior) > 1e-5f * ior) return;
    }
    if (!(std::abs(ior - 1.0f) > kSmoothGlassMinIorContrast)) return;
    float worst = 0.0f;
    bool transmits = false;
    for (const float u : {0.5f, 0.173f}) {
        for (const bool front : {true, false}) {
            const float eta = front ? 1.0f / ior : ior; // incident over transmitted IOR
            for (const float cosine : {1.0f, 0.8f, 0.5f}) {
                const RayHit hit = probeHit(u, front, cosine);
                const Float3 n(0.0f, 0.0f, 1.0f);
                const Float3 mirror = hit.d + n * (2.0f * cosine);
                const float sin2t = eta * eta * (1.0f - cosine * cosine);
                const bool refracts = sin2t < 1.0f;
                const Float3 snell =
                    refracts ? hit.d * eta + n * (eta * cosine - std::sqrt(1.0f - sin2t)) : Float3(0.0f);
                for (int i = 0; i < 16; ++i) {
                    const float xi[4] = {(float(i % 4) + 0.5f) / 4.0f, (float(i / 4) + 0.5f) / 4.0f,
                                         (float(i) + 0.5f) / 16.0f, (float(15 - i) + 0.5f) / 16.0f};
                    unsigned seed = 1u + unsigned(i);
                    const BRDFSample s = sampleWithState(hit, seed, nullptr, xi);
                    if (!s.scattered) continue;
                    if (s.null_event) return;
                    const float length = s.wi.length();
                    if (!(length > 0.0f)) return;
                    if (s.transmitted && !refracts) return;
                    const Float3 expected = s.transmitted ? snell : mirror;
                    const float deviation = 1.0f - dot(s.wi, expected) / (length * expected.length());
                    worst = std::max(worst, deviation);
                    transmits = transmits || s.transmitted;
                }
            }
        }
    }
    if (const char* debug = std::getenv("PRISM_MNEE_DEBUG"); debug && *debug == '1')
        std::fprintf(stderr, "[MNEE] glass candidate: ior %g, widest lobe 1 - cos %g, transmits %d\n", ior,
                     worst, int(transmits));
    if (transmits && worst <= kSmoothGlassSharp) m_smoothGlassIor = ior;
}

namespace {

// Sets the wavelength this thread's materials refract with, and restores the
// former one on every way out: a probe that left its own behind would have the
// thread's next evaluations refract with it.
class DispersionWavelengthScope {
public:
    explicit DispersionWavelengthScope(float micrometres)
        : m_former(mdl::NativeTextureRuntime::Thread().dispersionWavelength)
    {
        prism::SetDispersionWavelength(micrometres);
    }
    ~DispersionWavelengthScope() { prism::SetDispersionWavelength(m_former); }
    DispersionWavelengthScope(DispersionWavelengthScope const&) = delete;
    DispersionWavelengthScope& operator=(DispersionWavelengthScope const&) = delete;

private:
    float m_former;
};

} // namespace

void MDLMaterial::evaluateSmoothLobes() {
    m_smoothLobes = false;
    m_smoothRefractionIor = 0.0f;
    m_dispersiveLobes = {};
    if (!m_valid || !m_target.program || m_hasMedium || !m_uniformThinWalled) return;
    if (!noCutout()) return;
    auto probeHit = [](float u, bool front, float cosine) {
        RTCRayHit miss{};
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit hit(miss);
        hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
        hit.tangent = Float3(1.0f, 0.0f, 0.0f);
        hit.u = hit.v = u;
        hit.front_face = front;
        const float sine = std::sqrt(std::max(0.0f, 1.0f - cosine * cosine));
        hit.d = Float3(sine, 0.0f, -cosine);
        hit.o = hit.p - hit.d;
        return hit;
    };
    // The interior's IOR at the thread's wavelength, the same at both points
    // (closed materials only); -1: none a refraction can be tested with.
    auto interior = [&]() {
        float ior = 0.0f;
        for (const float u : {0.5f, 0.173f}) {
            PreparedShadingContext context;
            const std::optional<float> value = interiorIor(probeHit(u, true, 1.0f), context);
            if (!value || !(*value > 0.0f) || !isFinite(*value) ||
                (ior != 0.0f && std::abs(*value - ior) > 1e-5f * ior))
                return -1.0f;
            ior = *value;
        }
        return std::abs(ior - 1.0f) > kSmoothGlassMinIorContrast ? ior : -1.0f;
    };
    // The smooth events among the samples at the thread's wavelength, whose
    // interior IOR is `ior` (none: not positive).
    struct Events {
        bool smooth = false;
        bool refracts = false;
        float widest = 0.0f;
    };
    auto sampleEvents = [&](float ior) {
        Events events;
        for (const float u : {0.5f, 0.173f}) {
            for (const bool front : {true, false}) {
                const float eta = ior > 0.0f ? (front ? 1.0f / ior : ior) : 1.0f;
                for (const float cosine : {1.0f, 0.8f, 0.5f}) {
                    const RayHit hit = probeHit(u, front, cosine);
                    const Float3 n(0.0f, 0.0f, 1.0f);
                    const Float3 mirror = hit.d + n * (2.0f * cosine);
                    const float sin2t = eta * eta * (1.0f - cosine * cosine);
                    const Float3 snell = ior > 0.0f && sin2t < 1.0f
                                             ? hit.d * eta + n * (eta * cosine - std::sqrt(1.0f - sin2t))
                                             : Float3(0.0f);
                    for (int i = 0; i < 16; ++i) {
                        const float xi[4] = {(float(i % 4) + 0.5f) / 4.0f, (float(i / 4) + 0.5f) / 4.0f,
                                             (float(i) + 0.5f) / 16.0f, (float(15 - i) + 0.5f) / 16.0f};
                        unsigned seed = 1u + unsigned(i);
                        const BRDFSample s = sampleWithState(hit, seed, nullptr, xi);
                        if (!s.scattered || s.null_event) continue;
                        const float length = s.wi.length();
                        if (!(length > 0.0f)) continue;
                        const Float3 expected = s.transmitted ? snell : mirror;
                        if (expected.length() == 0.0f) continue;
                        const float deviation = 1.0f - dot(s.wi, expected) / (length * expected.length());
                        if (!(deviation <= kSmoothGlassSharp)) continue;
                        events.smooth = true;
                        events.refracts = events.refracts || s.transmitted;
                        events.widest = std::max(events.widest, deviation);
                    }
                }
            }
        }
        return events;
    };
    Events events;
    float ior = 0.0f, strength = 0.0f;
    if (dispersive()) {
        // The IOR must follow the "dispersion" repair's n(l) from one end of
        // the paths' wavelengths (400 to 700 nm) to the other, on one side of
        // 1: a strong dispersion can carry it to 1 or below, where the
        // material's evaluation stops at 1. n is monotonic in l, so the ends
        // decide.
        if (!mayEnterInterior()) return;
        constexpr float kLambdaF = 0.4861f, kLambdaC = 0.6563f;
        auto interiorAt = [&](float l) {
            const DispersionWavelengthScope scope(l);
            return interior();
        };
        ior = interiorAt(0.0f);
        const float iorF = interiorAt(kLambdaF), iorC = interiorAt(kLambdaC);
        if (!(ior > 0.0f) || !(iorF > 0.0f) || !(iorC > 0.0f)) return;
        strength = (iorF - iorC) / (1.0f / (kLambdaF * kLambdaF) - 1.0f / (kLambdaC * kLambdaC));
        for (const float l : {0.4f, 0.7f}) {
            const float value = interiorAt(l);
            if (!(value > 0.0f) || (value > 1.0f) != (ior > 1.0f) ||
                !(std::abs(dispersedIor(ior, strength, l) - value) <= 1e-5f * value))
                return;
        }
        // Smooth, and smoothly refracting, only if it is at each wavelength.
        events.smooth = events.refracts = true;
        for (const float l : {0.4f, 0.5876f, 0.7f}) {
            const DispersionWavelengthScope scope(l);
            const Events at = sampleEvents(dispersedIor(ior, strength, l));
            events.smooth = events.smooth && at.smooth;
            events.refracts = events.refracts && at.refracts;
            events.widest = std::max(events.widest, at.widest);
        }
    } else {
        if (mayEnterInterior()) ior = interior();
        events = sampleEvents(ior);
    }
    if (const char* debug = std::getenv("PRISM_CAUSTIC_DEBUG"); debug && *debug != '\0' && events.smooth)
        std::fprintf(stderr, "[caustic] smooth lobes: refraction ior %g, widest smooth event 1 - cos %g\n",
                     events.refracts ? ior : 0.0f, events.widest);
    if (dispersive()) {
        m_dispersiveLobes.smooth = events.smooth;
        if (events.refracts) m_dispersiveLobes = {true, ior, strength};
        return;
    }
    m_smoothLobes = events.smooth;
    if (events.refracts) m_smoothRefractionIor = ior;
}

void MDLMaterial::evaluateDiffuseEmission() {
    m_diffuseEmission = false;
    if (!m_valid || !m_target.program || !m_varyingEmission) return;
    auto const& program = *m_target.program;
    if (program.emission_zero || program.functions.surface_edf_function_index == ~mi::Size(0)) return;
    if (program.backface_emission && !program.backface_emission_matches_surface) return;
    bool positive = false;
    for (const auto& [u, v] : {std::pair{0.5f, 0.5f}, std::pair{0.173f, 0.61f}, std::pair{0.83f, 0.29f},
                               std::pair{0.37f, 0.9f}, std::pair{0.66f, 0.07f}}) {
        RTCRayHit miss{};
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit hit(miss);
        hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
        hit.tangent = Float3(1.0f, 0.0f, 0.0f);
        hit.u = u;
        hit.v = v;
        hit.front_face = true;
        ShadingStateData ss;
        build_shading_state(hit, ss);
        if (program.target_code->execute_init(program.functions.init_function_index, ss.base(),
                                              m_target.texture_handler(), m_target.argument_data()) != 0)
            return;
        const Color3 normal = get_emission(ss, mi::Float32_3(0.0f, 0.0f, 1.0f), false);
        if (!(isFinite(normal.x()) && isFinite(normal.y()) && isFinite(normal.z()))) return;
        if (!(normal.x() > 0.0f || normal.y() > 0.0f || normal.z() > 0.0f)) continue;
        positive = true;
        // Up to about 69 degrees from the normal, a diffuse EDF under a
        // dielectric layer loses at most a few tenths to the layer's
        // Fresnel, the same in every channel.
        for (const float angle : {0.5f, 0.9f, 1.2f}) {
            const Color3 other = get_emission(ss, mi::Float32_3(std::sin(angle), 0.0f, std::cos(angle)), false);
            const float ratio = other.x() / std::max(normal.x(), 1.0e-30f);
            for (int c = 0; c < 3; ++c) {
                const float scaled = ratio * normal[c];
                if (!(std::abs(other[c] - scaled) <= 1.0e-3f * std::max(normal[c], 1.0e-6f))) return;
            }
            if (!(ratio >= 0.75f && ratio <= 1.0f + 1.0e-4f)) return;
        }
    }
    if (const char* debug = std::getenv("PRISM_MNEE_DEBUG"); debug && *debug == '1')
        std::fprintf(stderr, "[MNEE] varying emission: diffuse %d\n", int(positive));
    m_diffuseEmission = positive;
}

void MDLMaterial::evaluateVolume() {
    m_hasMedium = m_positionDependentMedium = false;
    if (!m_valid || !m_target.program || !mayEnterInterior()) return;
    auto const& functions = m_target.program->functions;
    if (functions.volume_absorption_function_index == ~mi::Size(0) &&
        functions.volume_scattering_function_index == ~mi::Size(0)) return;
    // The medium a path entering the front face at `p` gets; texture
    // coordinates, normal and tangent stay those of the first point, as the
    // walk keeps them (MDL evaluates texture spaces at the entry point).
    auto mediumAt = [&](Float3 p) {
        RTCRayHit miss{};
        miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        RayHit hit(miss);
        hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
        hit.tangent = Float3(1.0f, 0.0f, 0.0f);
        hit.u = hit.v = 0.5f;
        hit.front_face = true;
        hit.d = Float3(0.0f, 0.0f, -1.0f);
        hit.p = p;
        hit.o = p - hit.d;
        PreparedShadingContext context;
        return medium(hit, context);
    };
    const std::optional<SurfaceMedium> first = mediumAt(Float3(0.0f));
    m_hasMedium = first.has_value();
    auto differs = [](Color3 a, Color3 b) {
        for (int i = 0; i < 3; ++i)
            if (std::abs(a[i] - b[i]) > 1e-5f * std::max({1.0f, std::abs(a[i]), std::abs(b[i])})) return true;
        return false;
    };
    for (Float3 p : {Float3(1.37f, -2.11f, 0.73f), Float3(-13.1f, 7.7f, 5.3f), Float3(0.031f, 0.047f, -0.023f)}) {
        const std::optional<SurfaceMedium> other = mediumAt(p);
        m_hasMedium = m_hasMedium || other.has_value();
        const SurfaceMedium a = first.value_or(SurfaceMedium{}), b = other.value_or(SurfaceMedium{});
        if (first.has_value() != other.has_value() || differs(a.absorption, b.absorption) ||
            differs(a.scattering, b.scattering))
            m_positionDependentMedium = true;
    }
    const std::vector<std::string> notes = volumeNotes();
    if (notes.empty()) return;
    std::string label = prism::logging::ProblemScope::Label();
    if (label.empty()) label = "a material";
    for (std::string const& note : notes) {
        const std::string message = label + ": " + note;
        prism::logging::Current().warnOnce("material", "volume|" + message, message);
    }
}

void MDLMaterial::evaluateIndexMatch()
{
    // Wider than the integrator's matched test (kMatchedBoundaryIor), which
    // decides per crossing; this only decides whether the kernel needs it.
    constexpr float kIndexMatchTolerance = 0.02f;
    m_mayMatchIndex = false;
    if (!m_hasMedium) return;
    std::optional<float> first;
    for (Float3 p : {Float3(0.0f), Float3(1.37f, -2.11f, 0.73f), Float3(-13.1f, 7.7f, 5.3f)}) {
        for (const float u : {0.5f, 0.13f, 0.91f}) {
            RTCRayHit miss{};
            miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
            RayHit hit(miss);
            hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
            hit.tangent = Float3(1.0f, 0.0f, 0.0f);
            hit.u = u;
            hit.v = 1.0f - u;
            hit.front_face = true;
            hit.d = Float3(0.0f, 0.0f, -1.0f);
            hit.p = p;
            hit.o = p - hit.d;
            PreparedShadingContext context;
            const std::optional<float> ior = interiorIor(hit, context);
            if (!ior || !isFinite(*ior) || std::abs(*ior - 1.0f) <= kIndexMatchTolerance ||
                (first && std::abs(*ior - *first) > 1e-5f * std::max(1.0f, std::abs(*first)))) {
                m_mayMatchIndex = true;
                return;
            }
            if (!first) first = ior;
        }
    }
}

std::vector<std::string> MDLMaterial::volumeNotes() const
{
    std::vector<std::string> notes;
    if (!m_valid || !m_target.program || !m_hasMedium) return notes;
    notes = m_target.program->volume_notes;
    if (m_positionDependentMedium)
        notes.push_back("the volume's absorption or scattering coefficient changes with the position; the "
                        "random walk keeps the value at the point where the path enters (homogeneous media "
                        "only)");
    return notes;
}

void MDLMaterial::evaluateUniformEmission() {
    m_uniformEmission.reset();
    m_varyingEmission = false;
    if (!m_valid || !m_target.program) return;
    auto const& program = *m_target.program;
    const bool surfaceEmits = !program.emission_zero &&
        program.functions.surface_edf_function_index != ~mi::Size(0);
    const bool backEmits = program.backface_emission &&
        program.functions.backface_edf_function_index != ~mi::Size(0);
    if (!surfaceEmits && !backEmits) return;
    m_varyingEmission = true;
    if (!surfaceEmits || !program.uniform_emission) return;
    // A varying cutout scales the emission per point, but cannot make
    // zero emission positive: that is evaluated without it.
    const auto cutout = constant_cutout();
    if (constantEmissionValue(cutout.value_or(1.0f))) {
        if (cutout) m_varyingEmission = false;
        else m_uniformEmission.reset();
        return;
    }
    // Uniform front emission that is zero or directional; a back face
    // that may emit still varies, unless it is the front's own EDF.
    m_varyingEmission = (backEmits && !program.backface_emission_matches_surface) ||
                        m_directionalEmission;
}

bool MDLMaterial::constantEmissionValue(float cutout) {
    m_directionalEmission = false;
    RTCRayHit miss{};
    miss.hit.geomID = RTC_INVALID_GEOMETRY_ID;
    RayHit hit(miss);
    hit.n = hit.n_g = Float3(0.0f, 0.0f, 1.0f);
    hit.tangent = Float3(1.0f, 0.0f, 0.0f);
    hit.u = hit.v = 0.0f;
    hit.front_face = true;
    ShadingStateData ss;
    build_shading_state(hit, ss);
    if (m_target.program->target_code->execute_init(m_target.program->functions.init_function_index,
            ss.base(), m_target.texture_handler(), m_target.argument_data()) != 0) return false;
    auto finite = [](Color3 const& c) {
        return isFinite(c.x()) && isFinite(c.y()) && isFinite(c.z());
    };
    auto positive = [](Color3 const& c) { return c.x() > 0.0f || c.y() > 0.0f || c.z() > 0.0f; };
    const Color3 radiance = get_emission(ss, mi::Float32_3(0.0f, 0.0f, 1.0f), false) * cutout;
    if (!finite(radiance)) return false;
    // A df::directional_factor (OpenPBR and standard_surface layer their
    // emission under the coat this way) is isotropic when its tints agree,
    // as when these arguments disable the coat: class compilation keeps
    // the factor that folding the arguments would remove.
    if (m_target.program->directional_emission) {
        for (const float angle : {0.5f, 1.0f, 1.3f, 1.5f}) {
            const mi::Float32_3 wo(std::sin(angle), 0.0f, std::cos(angle));
            const Color3 other = get_emission(ss, wo, false) * cutout;
            for (int c = 0; c < 3; ++c)
                if (!(std::abs(other[c] - radiance[c]) <= 1.0e-4f * std::max(radiance[c], 1.0e-6f))) {
                    m_directionalEmission = true;
                    return false;
                }
        }
    }
    if (!positive(radiance)) return false;
    m_uniformEmission = ConstantEmission{radiance, false};
    return true;
}
