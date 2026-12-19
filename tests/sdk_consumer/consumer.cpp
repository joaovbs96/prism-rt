// Every public header but prism/usd.h (which needs USD), from an install's
// include/ only; prism::Error's out-of-line destructor links the core.
#include <prism/export.h>
#include <prism/gltf.h>
#include <prism/io.h>
#include <prism/material.h>
#include <prism/math/float2.h>
#include <prism/math/float3.h>
#include <prism/math/float4.h>
#include <prism/math/matrix4d.h>
#include <prism/obj.h>
#include <prism/options.h>
#include <prism/renderer.h>
#include <prism/scene.h>
#include <prism/session.h>
#include <prism/settings.h>
#include <prism/shared_tangents.h>
#include <prism/slx.h>
#include <prism/types.h>

int main()
{
    const prism::Float3 color(0.25f, 0.5f, 1.0f);
    const prism::Matrix4d identity(1.0);
    // ShadingLanguageX (prism/slx.h): the entry points link, whether or not the build has mxslc.
    const bool slx = prism::slx::IsSlxFile("look.MXSL") && !prism::slx::IsSlxFile("look.mtlx") &&
                     prism::slx::Available() == !prism::slx::CompilerVersion().empty();
    try {
        throw prism::Error(prism::ErrorCode::Unsupported, "consumer");
    } catch (prism::Error const& error) {
        return slx && error.code() == prism::ErrorCode::Unsupported && color.buffer[1] == 0.5f ? 0 : 1;
    }
}
