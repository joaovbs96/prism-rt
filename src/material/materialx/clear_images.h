#pragma once

// Images with the address mode "constant", which are clear outside [0, 1].
//
// MaterialX's MDL library looks such an image up with a repeating address mode
// inside [0, 1], so filtering blends the outermost texels with those of the
// opposite edge: the more of the image, the coarser its mip level. The generator
// has the module call these functions instead, which give the default outside
// and clamp inside. Modules of documents without the mode do not change.
//
// Interpolation can round a coordinate that is 0 or 1 at the vertices a little
// past it, which would leave clear points along the edges of a surface that ends
// with its image. So [0, 1] reaches kEdgeTolerance further: a few rounding steps
// of a 32-bit float at 1, and a small part of a texel in the largest images.

#include <MaterialXCore/Document.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <string_view>

namespace prism::materialx {

inline constexpr std::string_view kEdgeTolerance = "0.000001";

// Whether an input of the document may set an image's address mode to
// "constant" (frameendaction takes the same word, for image sequences).
inline bool HasClearImages(const MaterialX::DocumentPtr& doc)
{
    if (!doc) return false;
    for (auto const& element : doc->traverseTree()) {
        auto const input = element->asA<MaterialX::Input>();
        if (input && input->getName() != "frameendaction" && input->getValueString() == "constant") return true;
    }
    return false;
}

// Replaces the calls of the MDL library's image functions
// ("materialx::stdlib_1_11::mx_image_color4(") by calls of functions with the
// same parameters, defined after the imports. Returns the functions added.
inline size_t ClampClearImages(std::string& source)
{
    static constexpr std::string_view kLibrary = "materialx::stdlib_", kName = "::mx_image_";
    auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    std::set<std::string> functions; // "<library>::mx_image_<type>"
    for (size_t at = 0; (at = source.find(kLibrary, at)) != std::string::npos;) {
        size_t end = at + kLibrary.size();
        while (end < source.size() && word(source[end])) ++end;
        if (source.compare(end, kName.size(), kName) != 0) { at = end; continue; }
        end += kName.size();
        const size_t type = end;
        while (end < source.size() && word(source[end])) ++end;
        if (end == source.size() || source[end] != '(') { at = end; continue; }
        functions.insert(source.substr(at, end - at));
        const std::string own = "prism_image_" + source.substr(type, end - type);
        source.replace(at, end - at, own);
        at += own.size();
    }
    if (functions.empty()) return 0;

    const std::string below = " < -" + std::string(kEdgeTolerance), above = " > 1.0 + " + std::string(kEdgeTolerance);
    std::string definitions;
    for (const std::string& function : functions) {
        const std::string type = function.substr(function.rfind(kName) + kName.size());
        const std::string value = type == "color3" ? "color" : type == "vector2" ? "float2" : type == "vector3" ? "float3"
            : type == "vector4" ? "float4" : type;
        definitions += "\n" + value + " prism_image_" + type +
            "\n(\n"
            "    uniform texture_2d mxp_file,\n"
            "    uniform string mxp_layer,\n"
            "    " + value + " mxp_default,\n"
            "    float2 mxp_texcoord,\n"
            "    uniform mx_addressmode_type mxp_uaddressmode,\n"
            "    uniform mx_addressmode_type mxp_vaddressmode,\n"
            "    uniform mx_filterlookup_type mxp_filtertype,\n"
            "    uniform string mxp_framerange,\n"
            "    uniform int mxp_frameoffset,\n"
            "    uniform mx_addressmode_type mxp_frameendaction,\n"
            "    uniform bool mxp_flip_v = false\n"
            ")\n"
            "{\n"
            "    if (mxp_uaddressmode == mx_addressmode_type_constant && (mxp_texcoord.x" + below + " || mxp_texcoord.x" + above + "))\n"
            "        return mxp_default;\n"
            "    if (mxp_vaddressmode == mx_addressmode_type_constant && (mxp_texcoord.y" + below + " || mxp_texcoord.y" + above + "))\n"
            "        return mxp_default;\n"
            "    return " + function + "(mxp_file, mxp_layer, mxp_default, mxp_texcoord,\n"
            "        mxp_uaddressmode == mx_addressmode_type_constant ? mx_addressmode_type_clamp : mxp_uaddressmode,\n"
            "        mxp_vaddressmode == mx_addressmode_type_constant ? mx_addressmode_type_clamp : mxp_vaddressmode,\n"
            "        mxp_filtertype, mxp_framerange, mxp_frameoffset, mxp_frameendaction, mxp_flip_v: mxp_flip_v);\n"
            "}\n";
    }
    // After the last import or using declaration of the header.
    size_t header = 0;
    for (size_t at = 0; at < source.size();) {
        const size_t next = std::min(source.find('\n', at), source.size() - 1);
        const std::string_view line(source.data() + at, next - at);
        if (line.starts_with("import ") || line.starts_with("using ")) header = next + 1;
        else if (header && !line.empty() && !line.starts_with("//")) break;
        at = next + 1;
    }
    source.insert(header, definitions);
    return functions.size();
}

} // namespace prism::materialx
