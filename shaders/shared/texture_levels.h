#pragma once

// Texel coordinates in an image that is loaded from a coarser mip level.
// Compiled as C++ and as HLSL, so that every device reads the same texel.

// The texel, of the `loaded` ones of the finest level that is loaded, that
// covers texel x of the image's own `original` ones, both counted from the top
// left. Also for sizes that do not halve evenly, which a shift by the level
// would misplace.
inline unsigned int loadedTexel(unsigned int x, unsigned int loaded, unsigned int original)
{
    return x * loaded / original;
}
