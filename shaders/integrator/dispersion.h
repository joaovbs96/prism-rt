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
// negative lobes clamped to zero. Each is a density over 400 to 700 nm that is
// linear between the nodes of a 5 nm grid and zero at both ends: a prism lays
// the bands out side by side, where a step in a density shows as a line in the
// spectrum. kDispersionDensity holds the densities at the nodes (per
// micrometre) and kDispersionCdf their integrals up to each node. A wavelength
// is drawn by inverting that integral, a quadratic within a cell, so
// dispersionBandPdf is the density of dispersionWavelength. Red's band keeps the
// small short-wavelength lobe of x-bar.
// tools/dispersion_bands.py prints the tables.

static const uint kDispersionNodes = 61u;
static const float kDispersionFirst = 0.4f;  // the first node, micrometres
static const float kDispersionStep = 0.005f; // between two nodes

// The salt of the dispersion wavelength's sample point (Sampler::pointAt): drawn
// once per path, consuming no dimension of the sequence.
static const uint kDispersionSalt = 0x27d4eb2fu;

static const float kDispersionDensity[3 * kDispersionNodes] = {
    // R
    0.00000f, 0.11833f, 0.25559f, 0.43107f, 0.61186f, 0.77885f, 0.95745f, 1.19376f, 1.40819f, 1.30855f,
    1.07918f, 0.76365f, 0.39158f, 0.06994f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f,
    0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.42609f, 1.22354f, 2.14057f,
    3.16501f, 4.27767f, 5.45183f, 6.65361f, 7.84339f, 8.98300f, 10.02920f, 10.93755f, 11.66809f, 12.18851f,
    12.47664f, 12.45752f, 12.08652f, 11.40110f, 10.46027f, 9.33717f, 8.11064f, 6.85688f, 5.64249f, 4.51973f,
    3.52419f, 2.67488f, 1.97617f, 1.42096f, 0.99430f, 0.67694f, 0.44831f, 0.28869f, 0.18069f, 0.10986f,
    0.00000f,
    // G
    0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.00000f,
    0.00000f, 0.00000f, 0.00000f, 0.00000f, 0.35539f, 0.92715f, 1.55229f, 2.23546f, 2.99020f, 3.84139f,
    4.82106f, 5.95611f, 7.24319f, 8.61424f, 9.93659f, 11.03884f, 11.76374f, 12.11958f, 12.26893f, 12.21134f,
    11.95135f, 11.50257f, 10.88646f, 10.13057f, 9.26525f, 8.29285f, 7.23672f, 6.13556f, 5.02809f, 3.95103f,
    2.93736f, 2.04375f, 1.31234f, 0.74667f, 0.33798f, 0.06784f, 0.00000f, 0.00000f, 0.00000f, 0.00000f,
    0.00000f, 0.00000f, 0.00000f, 0.02052f, 0.04088f, 0.05124f, 0.05368f, 0.05064f, 0.04439f, 0.03676f,
    0.00000f,
    // B
    0.00000f, 1.03110f, 1.92108f, 3.54503f, 6.13686f, 9.55156f, 13.04098f, 15.47003f, 16.31583f, 16.71158f,
    16.75778f, 16.42934f, 15.71621f, 14.27782f, 12.17088f, 9.81499f, 7.60561f, 5.77300f, 4.36429f, 3.31315f,
    2.52230f, 1.91196f, 1.43125f, 1.05098f, 0.75336f, 0.52533f, 0.35556f, 0.23303f, 0.14709f, 0.08938f,
    0.05294f, 0.03213f, 0.02250f, 0.02057f, 0.02371f, 0.03005f, 0.03812f, 0.04674f, 0.05501f, 0.06226f,
    0.06803f, 0.07148f, 0.07208f, 0.07001f, 0.06567f, 0.05959f, 0.05238f, 0.04463f, 0.03689f, 0.02958f,
    0.02301f, 0.01737f, 0.01272f, 0.00902f, 0.00620f, 0.00412f, 0.00265f, 0.00164f, 0.00097f, 0.00055f,
    0.00000f,
};

static const float kDispersionCdf[3 * kDispersionNodes] = {
    // R
    0.00000000f, 0.00029582f, 0.00123062f, 0.00294727f, 0.00555460f, 0.00903137f, 0.01337212f, 0.01875015f, 0.02525502f, 0.03204687f,
    0.03801620f, 0.04262327f, 0.04551135f, 0.04666515f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f,
    0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04684000f, 0.04790522f, 0.05202930f, 0.06043957f,
    0.07370352f, 0.09231022f, 0.11663397f, 0.14689757f, 0.18314007f, 0.22520604f, 0.27273654f, 0.32515341f, 0.38166751f, 0.44130900f,
    0.50297187f, 0.56530727f, 0.62666737f, 0.68538642f, 0.74003984f, 0.78953344f, 0.83315296f, 0.87057176f, 0.90182018f, 0.92722573f,
    0.94733553f, 0.96283320f, 0.97446083f, 0.98295365f, 0.98899180f, 0.99316990f, 0.99598303f, 0.99782553f, 0.99899898f, 0.99972535f,
    1.00000000f,
    // G
    0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f,
    0.00000000f, 0.00000000f, 0.00000000f, 0.00000000f, 0.00088848f, 0.00409483f, 0.01029343f, 0.01976280f, 0.03282695f, 0.04990592f,
    0.07156205f, 0.09850498f, 0.13150323f, 0.17114680f, 0.21752388f, 0.26996245f, 0.32696890f, 0.38667720f, 0.44764847f, 0.50884915f,
    0.56925588f, 0.62789068f, 0.68386325f, 0.73640583f, 0.78489538f, 0.82879063f, 0.86761455f, 0.90104525f, 0.92895437f, 0.95140218f,
    0.96862315f, 0.98107592f, 0.98946615f, 0.99461367f, 0.99732530f, 0.99833985f, 0.99850945f, 0.99850945f, 0.99850945f, 0.99850945f,
    0.99850945f, 0.99850945f, 0.99850945f, 0.99856075f, 0.99871425f, 0.99894455f, 0.99920685f, 0.99946765f, 0.99970522f, 0.99990810f,
    1.00000000f,
    // B
    0.00000000f, 0.00257775f, 0.00995820f, 0.02362348f, 0.04782820f, 0.08704926f, 0.14353061f, 0.21480815f, 0.29427280f, 0.37684134f,
    0.46051475f, 0.54348255f, 0.62384644f, 0.69883152f, 0.76495328f, 0.81991796f, 0.86346946f, 0.89691599f, 0.92225922f, 0.94145282f,
    0.95604145f, 0.96712710f, 0.97548512f, 0.98169070f, 0.98620155f, 0.98939827f, 0.99160050f, 0.99307197f, 0.99402227f, 0.99461345f,
    0.99496925f, 0.99518192f, 0.99531850f, 0.99542617f, 0.99553687f, 0.99567127f, 0.99584170f, 0.99605385f, 0.99630822f, 0.99660140f,
    0.99692712f, 0.99727590f, 0.99763480f, 0.99799002f, 0.99832922f, 0.99864237f, 0.99892230f, 0.99916482f, 0.99936862f, 0.99953480f,
    0.99966627f, 0.99976722f, 0.99984245f, 0.99989680f, 0.99993485f, 0.99996065f, 0.99997757f, 0.99998830f, 0.99999482f, 0.99999862f,
    1.00000000f,
};

// The channel (0-2: R, G, B) a path carries from u in [0, 1).
inline uint dispersionChannel(float u) { return min(uint(u * 3.0f), 2u); }

// A wavelength (micrometres) of `channel`'s band at u in [0, 1): the band's
// inverse distribution.
inline float dispersionWavelength(uint channel, float u)
{
    const uint base = channel * kDispersionNodes;
    uint lo = 0u;
    uint hi = kDispersionNodes - 1u;
    while (hi - lo > 1u) { // cdf[lo] <= u, u < cdf[hi] or hi the last node
        const uint mid = (lo + hi) / 2u;
        if (u < kDispersionCdf[base + mid]) hi = mid;
        else lo = mid;
    }
    const float below = kDispersionCdf[base + lo];
    const float mass = kDispersionCdf[base + hi] - below;
    const float s = mass > 0.0f ? clamp((u - below) / mass, 0.0f, 1.0f) : 0.0f;
    // The t in [0, 1] below which a density going from a to b holds the share s
    // of the cell: a t + (b - a) t^2 / 2 = s (a + b) / 2. This form of the root
    // holds for a = b and for a = 0; at s = 1 with b = 0 rounding could take the
    // square below zero.
    const float a = kDispersionDensity[base + lo];
    const float b = kDispersionDensity[base + hi];
    const float root = a + sqrt(max(a * a + (b * b - a * a) * s, 0.0f));
    const float t = root > 0.0f ? min(s * (a + b) / root, 1.0f) : 0.0f;
    return kDispersionFirst + kDispersionStep * (float(lo) + t);
}

// The density (per micrometre) of `channel`'s band at l (micrometres), as
// dispersionWavelength samples it; 0 outside the band.
inline float dispersionBandPdf(uint channel, float l)
{
    const float x = (l - kDispersionFirst) / kDispersionStep;
    if (!(x >= 0.0f) || !(x <= float(kDispersionNodes - 1u))) return 0.0f;
    const uint i = min(uint(x), kDispersionNodes - 2u);
    const uint base = channel * kDispersionNodes + i;
    const float a = kDispersionDensity[base];
    return a + (kDispersionDensity[base + 1u] - a) * (x - float(i));
}

// The path's channel weights from its first dispersive vertex on, for the
// wavelength l it drew with `channel`: p_k(l) / q(l) per channel k, with q
// the mixture of the three bands (see above).
inline float3 dispersionWeights(uint channel, float l)
{
    const float3 p = float3(dispersionBandPdf(0u, l), dispersionBandPdf(1u, l), dispersionBandPdf(2u, l));
    const float sum = p.x + p.y + p.z;
    if (sum > 0.0f) return p * (3.0f / sum);
    // Only at the two ends, where every band is zero: the drawn channel alone.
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
