#pragma once

// RGB dispersion: the wavelengths a path refracts dispersive materials with.
//
// A dispersive material (the MaterialX "dispersion" repair: gltf_pbr with
// KHR_materials_dispersion, open_pbr_surface with a transmission dispersion
// scale) reads its wavelength as the scene data "prism:dispersion_wavelength"
// (micrometres) and refracts with the IOR of that wavelength. The renderer
// stays RGB: at its first dispersive vertex a path draws a wavelength l from
// the mixture q of the working space's three channel bands p_k (their colour
// matching functions, normalised): a channel c uniformly, then l from p_c.
// From then on it carries every channel k with the weight
//     w_k(l) = p_k(l) / q(l) = 3 p_k(l) / (p_R(l) + p_G(l) + p_B(l))
// (one-sample MIS over the bands, balance heuristic; PathTracer::
// beginDispersion). Per channel k the expected film value is
//     E_{l ~ q}[w_k(l) f_k(l)] = integral p_k(l) f_k(l) dl,
// the channel's response to the path's contribution f(l) over its band: for
// a material that does not depend on l the value is unchanged, and the light
// gathered before the dispersive vertex keeps its three channels. A
// wavelength inside one band only weighs (3, 0, 0) as a single channel would;
// where the bands overlap the path feeds each of them, which lowers the
// colour noise of everything seen through dispersive glass (E[w_k^2] is
// about 2.1 to 2.6 instead of 3). A smooth dispersive refraction sends each
// wavelength its own way, so no RGB path can follow it: the path keeps the
// one wavelength from its first dispersive vertex on.
//
// The bands are ACEScg's colour matching functions (CIE 1931 2-degree, the
// multi-lobe fit of Wyman et al. 2013, through the XYZ to AP1 matrix), their
// negative lobes clamped to zero. kDispersionInverseCdf holds each band's
// inverse cumulative distribution at 64 equal steps (outer tails clamped to
// 400-700 nm, blue's upper tail to 560 nm), in micrometres. Red's band keeps
// the small short-wavelength lobe of x-bar.
// tools/dispersion_bands.py prints the table (1 nm bins from 380 to 780 nm).

#ifndef PRISM_DISPERSION_STEPS
#define PRISM_DISPERSION_STEPS 64
#endif

// The salt of the dispersion wavelength's sample point (Sampler::pointAt): drawn
// once per path, consuming no dimension of the sequence.
static const uint kDispersionSalt = 0x27d4eb2fu;

static const float kDispersionInverseCdf[3 * (PRISM_DISPERSION_STEPS + 1)] = {
    // R
    0.4000f, 0.4327f, 0.4447f, 0.4650f, 0.5466f, 0.5520f, 0.5560f, 0.5592f, 0.5621f, 0.5646f, 0.5670f, 0.5691f,
    0.5711f, 0.5730f, 0.5748f, 0.5766f, 0.5782f, 0.5798f, 0.5814f, 0.5829f, 0.5844f, 0.5858f, 0.5872f, 0.5886f,
    0.5900f, 0.5913f, 0.5926f, 0.5939f, 0.5952f, 0.5965f, 0.5978f, 0.5990f, 0.6003f, 0.6015f, 0.6028f, 0.6040f,
    0.6053f, 0.6066f, 0.6078f, 0.6091f, 0.6104f, 0.6117f, 0.6130f, 0.6143f, 0.6157f, 0.6171f, 0.6185f, 0.6200f,
    0.6215f, 0.6230f, 0.6246f, 0.6263f, 0.6281f, 0.6299f, 0.6318f, 0.6339f, 0.6362f, 0.6386f, 0.6413f, 0.6444f,
    0.6480f, 0.6523f, 0.6580f, 0.6669f, 0.7000f,
    // G
    0.4000f, 0.4837f, 0.4901f, 0.4948f, 0.4986f, 0.5019f, 0.5048f, 0.5073f, 0.5097f, 0.5118f, 0.5138f, 0.5157f,
    0.5174f, 0.5191f, 0.5207f, 0.5222f, 0.5237f, 0.5252f, 0.5266f, 0.5279f, 0.5293f, 0.5306f, 0.5320f, 0.5333f,
    0.5346f, 0.5359f, 0.5371f, 0.5384f, 0.5397f, 0.5410f, 0.5422f, 0.5435f, 0.5448f, 0.5461f, 0.5474f, 0.5486f,
    0.5499f, 0.5513f, 0.5526f, 0.5539f, 0.5553f, 0.5566f, 0.5580f, 0.5594f, 0.5608f, 0.5623f, 0.5638f, 0.5653f,
    0.5669f, 0.5685f, 0.5701f, 0.5718f, 0.5736f, 0.5754f, 0.5773f, 0.5794f, 0.5815f, 0.5838f, 0.5864f, 0.5891f,
    0.5923f, 0.5959f, 0.6006f, 0.6073f, 0.7000f,
    // B
    0.4000f, 0.4105f, 0.4162f, 0.4195f, 0.4220f, 0.4240f, 0.4258f, 0.4273f, 0.4287f, 0.4300f, 0.4312f, 0.4323f,
    0.4334f, 0.4345f, 0.4355f, 0.4365f, 0.4375f, 0.4385f, 0.4394f, 0.4404f, 0.4414f, 0.4423f, 0.4433f, 0.4442f,
    0.4452f, 0.4461f, 0.4470f, 0.4480f, 0.4489f, 0.4499f, 0.4508f, 0.4517f, 0.4527f, 0.4536f, 0.4546f, 0.4555f,
    0.4565f, 0.4574f, 0.4584f, 0.4594f, 0.4604f, 0.4614f, 0.4624f, 0.4635f, 0.4645f, 0.4656f, 0.4667f, 0.4679f,
    0.4691f, 0.4704f, 0.4717f, 0.4731f, 0.4746f, 0.4761f, 0.4779f, 0.4798f, 0.4819f, 0.4842f, 0.4870f, 0.4902f,
    0.4941f, 0.4992f, 0.5061f, 0.5180f, 0.5600f,
};

// The channel (0-2: R, G, B) a path carries from u in [0, 1).
inline uint dispersionChannel(float u) { return min(uint(u * 3.0f), 2u); }

// A wavelength (micrometres) of `channel`'s band at u in [0, 1): the band's
// inverse distribution, linear between its steps.
inline float dispersionWavelength(uint channel, float u)
{
    const float x = clamp(u, 0.0f, 1.0f) * float(PRISM_DISPERSION_STEPS);
    const uint i = min(uint(x), uint(PRISM_DISPERSION_STEPS - 1));
    const uint base = channel * uint(PRISM_DISPERSION_STEPS + 1) + i;
    const float a = kDispersionInverseCdf[base];
    const float b = kDispersionInverseCdf[base + 1u];
    return a + (b - a) * (x - float(i));
}

// The density of `channel`'s band at l (micrometres) as dispersionWavelength
// samples it: 1 / (steps * width) of the table's step holding l, 0 outside
// the band.
inline float dispersionBandPdf(uint channel, float l)
{
    const uint base = channel * uint(PRISM_DISPERSION_STEPS + 1);
    if (!(l >= kDispersionInverseCdf[base]) || !(l <= kDispersionInverseCdf[base + uint(PRISM_DISPERSION_STEPS)]))
        return 0.0f;
    uint lo = 0u;
    uint hi = uint(PRISM_DISPERSION_STEPS);
    while (hi - lo > 1u) { // table[lo] <= l, l < table[hi] or hi the last step's end
        const uint mid = (lo + hi) / 2u;
        if (l < kDispersionInverseCdf[base + mid]) hi = mid;
        else lo = mid;
    }
    const float width = kDispersionInverseCdf[base + hi] - kDispersionInverseCdf[base + lo];
    return width > 0.0f ? 1.0f / (float(PRISM_DISPERSION_STEPS) * width) : 0.0f;
}

// The path's channel weights from its first dispersive vertex on, for the
// wavelength l it drew with `channel`: p_k(l) / q(l) per channel k, with q
// the mixture of the three bands (see above).
inline float3 dispersionWeights(uint channel, float l)
{
    const float3 p = float3(dispersionBandPdf(0u, l), dispersionBandPdf(1u, l), dispersionBandPdf(2u, l));
    const float sum = p.x + p.y + p.z;
    if (sum > 0.0f) return p * (3.0f / sum);
    // Unreachable for l from dispersionWavelength (its band holds it).
    return float3(channel == 0u ? 3.0f : 0.0f, channel == 1u ? 3.0f : 0.0f, channel == 2u ? 3.0f : 0.0f);
}

// The IOR at the wavelength l (micrometres) of a material whose IOR is `ior`
// at 587.6 nm and grows with 1 / l^2 by `strength` (square micrometres;
// (ior - 1) / (V (1 / l_F^2 - 1 / l_C^2)) for the Abbe number V): the
// "dispersion" repair's n(l). l <= 0: no wavelength, `ior`, as the material's
// lookup answers.
inline float dispersedIor(float ior, float strength, float l)
{
    if (!(l > 0.0f)) return ior;
    return ior + strength * (1.0f / (l * l) - 1.0f / (0.5876f * 0.5876f));
}
