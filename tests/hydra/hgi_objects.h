#pragma once

#include <pxr/imaging/hgi/buffer.h>
#include <pxr/imaging/hgi/hgi.h>

#include <cstdint>

// The number of Hgi objects that `work` makes: each takes the next id of its Hgi.
template <class Work>
uint64_t HgiObjectsMade(PXR_NS::Hgi* hgi, Work const& work)
{
    auto nextId = [&] {
        PXR_NS::HgiBufferDesc description;
        description.usage = PXR_NS::HgiBufferUsageUniform;
        description.byteSize = 16;
        PXR_NS::HgiBufferHandle buffer = hgi->CreateBuffer(description);
        const uint64_t id = buffer.GetId();
        hgi->DestroyBuffer(&buffer);
        return id;
    };
    const uint64_t before = nextId();
    work();
    return nextId() - before - 1;
}
