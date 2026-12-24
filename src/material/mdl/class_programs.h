#pragma once

// The class analysis of compiled MDL materials that BackendCompiler records
// with each program (uniform, reflection-only and emission predicates), and
// the program key of a class.

#include "backend_compiler.h"

#include <memory>
#include <string>
#include <vector>

namespace mdl::detail {

// The class observer to call (null while the calling thread pauses it).
std::shared_ptr<const ClassObserver> CurrentClassObserver();

// The class hash and the ordered argument interface of the target block.
std::string ClassProgramHash(
    const mi::neuraylib::ICompiled_material* material,
    mi::neuraylib::IMdl_factory* factory,
    mi::neuraylib::ITransaction* transaction);

// An expression that depends only on the material's arguments.
bool IsUniformExpression(const mi::neuraylib::IExpression* expression,
                         const mi::neuraylib::ICompiled_material* material,
                         mi::neuraylib::ITransaction* transaction, int depth = 0);

// A BSDF whose scattering does not vary over the surface, up to its shading
// frame (the normal and tangent_u arguments of its BSDF calls).
bool IsUniformScattering(const mi::neuraylib::IExpression* expression,
                         const mi::neuraylib::ICompiled_material* material,
                         mi::neuraylib::ITransaction* transaction, int depth = 0);

// Two function groups read the same or identical argument blocks.
bool SameArgumentBlocks(const mi::neuraylib::ITarget_code* code,
                        std::vector<mi::neuraylib::Target_function_description> const& first,
                        std::vector<mi::neuraylib::Target_function_description> const& second);

// A diffuse EDF with uniform arguments; *directional: a directional_factor in it.
bool IsUniformDiffuseEdf(const mi::neuraylib::IExpression* expression,
                         const mi::neuraylib::ICompiled_material* material,
                         mi::neuraylib::ITransaction* transaction, bool* directional,
                         int depth = 0);

// A BSDF that cannot transmit; with `refraction`, one that transmits by refraction alone (no diffuse transmission).
bool IsReflectionOnlyBsdf(const mi::neuraylib::IExpression* expression,
                          const mi::neuraylib::ICompiled_material* material,
                          mi::neuraylib::ITransaction* transaction, int depth = 0, bool refraction = false);

// The emission of one side ("surface", "backface") is provably zero.
bool EmissionIsZero(const mi::neuraylib::ICompiled_material* material, const char* side);

} // namespace mdl::detail
