#include "selftest/system_info.h"

#import <Metal/Metal.h>

namespace prism::selftest {

GpuList MetalDevices(bool disabled)
{
    GpuList list;
    auto none = [&](std::string text) {
        list.why = text;
        list.sections = {{"Metal", {{"note", std::move(text)}}}};
        return list;
    };
    if (disabled) return none("disabled by the environment");
    @autoreleasepool {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        if (!device) return none("no Metal GPU");
        const bool raytracing = device.supportsRaytracing;
        list.sections = {{"Metal device",
                          {{"name", device.name.UTF8String},
                           {"ray tracing", raytracing ? "yes" : "no"},
                           {"unified memory", device.hasUnifiedMemory ? "yes" : "no"},
                           {"recommendedMaxWorkingSetSize",
                            std::to_string(device.recommendedMaxWorkingSetSize >> 20) + " MiB"},
                           {"maxBufferLength", std::to_string(device.maxBufferLength >> 20) + " MiB"}}}};
        list.cards = 1;
        list.usable = raytracing ? 1 : 0;
        if (!raytracing) list.why = "the Metal GPU has no ray tracing support";
    }
    return list;
}

} // namespace prism::selftest
