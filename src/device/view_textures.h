#pragma once

namespace prism::device {

// What the pictures of a view are for, which decides the texture levels a device
// loads for it (RenderDevice::PrepareView).
enum class ViewTextures {
    Interactive, // textures that fit stay whole; finer levels of earlier views stay
    Repeatable,  // textures that fit stay whole; the levels do not depend on earlier views
    Final,       // only the levels the view needs, also of large textures that fit
};

} // namespace prism::device
