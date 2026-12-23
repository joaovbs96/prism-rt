#pragma once

// The errors of a Metal command buffer that did not complete, worded so the
// device-independent code classifies them: "device lost" when the GPU
// stopped running the process's work (a watchdog timeout, revoked access, a
// removed GPU; the device is then not used again), "out of device memory"
// when Metal could not keep its resources resident.
//
// Objective-C++ (the Metal device and its denoiser).

#import <Metal/Metal.h>

#include <string>

namespace prism::device::metal {

// The name of a command buffer error code, for messages.
inline const char* CommandBufferErrorName(NSInteger code)
{
    switch (code) {
    case MTLCommandBufferErrorTimeout: return "MTLCommandBufferErrorTimeout";
    case MTLCommandBufferErrorPageFault: return "MTLCommandBufferErrorPageFault";
    case MTLCommandBufferErrorAccessRevoked: return "MTLCommandBufferErrorAccessRevoked";
    case MTLCommandBufferErrorNotPermitted: return "MTLCommandBufferErrorNotPermitted";
    case MTLCommandBufferErrorOutOfMemory: return "MTLCommandBufferErrorOutOfMemory";
    case MTLCommandBufferErrorInvalidResource: return "MTLCommandBufferErrorInvalidResource";
    case MTLCommandBufferErrorMemoryless: return "MTLCommandBufferErrorMemoryless";
    case MTLCommandBufferErrorDeviceRemoved: return "MTLCommandBufferErrorDeviceRemoved";
    case MTLCommandBufferErrorStackOverflow: return "MTLCommandBufferErrorStackOverflow";
    default: return "MTLCommandBufferError";
    }
}

// Errors after which the GPU runs nothing more of this process: the
// watchdog stopped a command buffer (later ones are usually refused with
// AccessRevoked), access was revoked, or the GPU is gone.
inline bool LosesDevice(NSError* error)
{
    if (!error || ![error.domain isEqualToString:MTLCommandBufferErrorDomain]) return false;
    return error.code == MTLCommandBufferErrorTimeout || error.code == MTLCommandBufferErrorAccessRevoked ||
           error.code == MTLCommandBufferErrorDeviceRemoved;
}

// The error of `commands`, which did not complete.
inline std::string CommandBufferError(id<MTLCommandBuffer> commands)
{
    NSError* error = commands.error;
    const std::string text =
        error && error.localizedDescription ? std::string(error.localizedDescription.UTF8String) : "unknown error";
    if (!error || ![error.domain isEqualToString:MTLCommandBufferErrorDomain]) return text;
    const std::string name = CommandBufferErrorName(error.code);
    if (LosesDevice(error)) return "device lost (" + name + ": " + text + ")";
    if (error.code == MTLCommandBufferErrorOutOfMemory) return "out of device memory (" + name + ": " + text + ")";
    return name + ": " + text;
}

} // namespace prism::device::metal
