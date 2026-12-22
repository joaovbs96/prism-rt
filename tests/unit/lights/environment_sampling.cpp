#include "scene/environment.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace { const auto kColor = prism::color::ColorManagement::Create({}); }

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

ImageTexture<Color3> image(std::vector<unsigned char>& pixels, int w, int h) {
    return ImageTexture<Color3>(&pixels, w, h, 3);
}
}

int main() {
    try {
        // A constant lat-long map must produce a uniform solid-angle density,
        // despite polar rows covering less of the sphere.
        std::vector<unsigned char> white(8 * 4 * 3, 255);
        auto constantTexture = image(white, 8, 4);
        EnvironmentMap constant(&constantTexture, Color3(1.0f), *kColor);
        unsigned seed = 17;
        double inversePdfMean = 0.0;
        for (int i=0; i<200000; ++i) {
            EnvironmentSample s = constant.sampleDirection(seed);
            require(s.pdf > 0.0f && std::isfinite(s.pdf), "sample PDF must be finite");
            require(std::fabs(s.pdf - 1.0f/(4.0f*PI)) < 2e-5f,
                    "constant environment must be uniform on the sphere");
            inversePdfMean += 1.0 / s.pdf;
        }
        inversePdfMean /= 200000.0;
        require(std::fabs(inversePdfMean - 4.0*PI) < 0.01,
                "environment PDF must integrate to one");

        // The map is sampled as bilinear lookups show it: the bright texel's
        // region receives the integral of the density over it, and
        // sampleDirection/directionPdf must agree.
        std::vector<unsigned char> pixels(8 * 4 * 3, 1);
        const int bright = 2 * 8 + 3;
        pixels[bright*3]=pixels[bright*3+1]=pixels[bright*3+2]=255;
        auto brightTexture = image(pixels, 8, 4);
        EnvironmentMap brightMap(&brightTexture, Color3(1.0f), *kColor);
        for (float p : brightMap.texelDensity)
            require(p > 0, "Filtered HDR sampling must retain full support");
        int observed=0; const int samples=250000;
        float worstPdf = 0.0f;
        Float3 brightDirection(0.0f);
        for (int i=0;i<samples;++i) {
            EnvironmentSample s=brightMap.sampleDirection(seed);
            worstPdf = std::max(worstPdf, std::fabs(s.pdf-brightMap.directionPdf(s.wi)) / s.pdf);
            int x=std::min(int(LatLongS(s.wi)*8),7);
            int y=std::min(int(std::acosf(std::clamp(s.wi.y(),-1.f,1.f))*4/PI),3);
            if(y*8+x==bright) { ++observed; brightDirection += s.wi; }
        }
        std::cout << "dome sample against queried density: " << worstPdf << " at most\n";
        require(worstPdf < 1e-3f, "sample and queried PDFs differ");
        // The density integrated over the sphere and over that texel.
        double expected = 0.0, whole = 0.0;
        {
            const int n = 512;
            for (int j = 0; j < 4 * n; ++j)
                for (int i = 0; i < 8 * n; ++i) {
                    const double theta = PI * (j + 0.5) / (4 * n), sCoord = (i + 0.5) / (8 * n);
                    const Float3 d = LatLongDirection(float(sCoord), float(std::sin(theta)), float(std::cos(theta)));
                    const double mass = brightMap.directionPdf(d) * std::sin(theta) * (PI / (4 * n)) * (2 * PI / (8 * n));
                    whole += mass;
                    if (j / n == 2 && i / n == 3) expected += mass;
                }
        }
        require(std::fabs(whole - 1.0) < 2e-3, "the dome's density does not integrate to one");
        const double sigma=std::sqrt(expected*(1-expected)/samples);
        require(std::fabs(double(observed)/samples-expected) < 5*sigma+2e-3,
                "sample frequencies do not match the density");
        // The density follows the luminance lookups return, so the luminance
        // over the density is nearly the same everywhere: at most the map's
        // integral over 1 - the uniform mixture, times what the polar
        // position's interpolation differs by across a row (the cosine in the
        // density, the angle in the lookup). With each texel's own luminance
        // it reached ~100 times that beside a bright texel (BSDF samples
        // there were speckles), and 9 times with the largest luminance of
        // each texel's 3x3 neighbourhood.
        {
            std::vector<unsigned char> sunPixels(64 * 32 * 3, 1);
            const int sun = 11 * 64 + 20;
            sunPixels[sun*3]=sunPixels[sun*3+1]=sunPixels[sun*3+2]=255;
            auto sunTexture = image(sunPixels, 64, 32);
            EnvironmentMap sunMap(&sunTexture, Color3(1.0f), *kColor);
            const double integral = sunMap.integratedLuminance(*kColor) / (1.0 - 0.001);
            double worst = 0.0, least = 1e30;
            for (int i = 0; i < 400000; ++i) {
                const float y = 1.0f - 2.0f * rnd(seed);
                const float phi = 2.0f * PI * rnd(seed);
                const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
                const Float3 d(r * std::cos(phi), y, r * std::sin(phi));
                const double lum = kColor->Luminance(sunMap.radiance(d));
                const double ratio = lum / sunMap.directionPdf(d);
                worst = std::max(worst, ratio);
                least = std::min(least, ratio);
            }
            std::cout << "dome luminance over density: " << least / integral << " to " << worst / integral
                      << " of the map's integral\n";
            require(worst <= 1.2 * integral, "radiance over density is unbounded next to a bright texel");
            require(least >= 0.5 * integral, "dim texels are sampled far more than they show");
        }

        // The texel is found by inverting cumulative sums, so the sample
        // point's order is kept: the row grows with u[0], and within a row
        // the column grows with u[1] (stratified points stay stratified;
        // an alias table scattered neighbouring sample numbers over the map).
        {
            int lastRow = -1;
            for (int i = 0; i < 4096; ++i) {
                const float u[4] = {(i + 0.5f) / 4096.0f, 0.5f, 0.5f, 0.5f};
                const EnvironmentSample s = brightMap.sampleLocalDirection(u);
                const int row = std::min(int(std::acos(std::clamp(s.wi.y(), -1.f, 1.f)) * 4 / PI), 3);
                require(row >= lastRow, "the row does not grow with the first sample number");
                lastRow = row;
            }
            require(lastRow == 3, "the first sample number does not reach the last row");
            // The cell across the seam wraps once.
            float lastS = -1.0f;
            int wraps = 0;
            for (int i = 0; i < 4096; ++i) {
                const float u[4] = {0.6f, (i + 0.5f) / 4096.0f, 0.5f, 0.5f};
                const float s = LatLongS(brightMap.sampleLocalDirection(u).wi);
                if (s < lastS) ++wraps;
                lastS = s;
            }
            require(wraps <= 1, "the column does not grow with the second sample number");
        }
        // UsdLux's lat-long convention: column 3 of 8 (s 0.375 to 0.5) lies
        // between longitudes pi/4 and 0, i.e. between +Z and +X, nearer +Z;
        // row 2 of 4 is just below the horizon.
        brightDirection = brightDirection.normalize();
        require(brightDirection.z() > brightDirection.x() && brightDirection.x() > 0.1f &&
                brightDirection.y() < 0.0f && brightDirection.y() > -0.6f,
                "the bright texel is not sampled toward UsdLux's longitude for it");

        // Lookups follow UsdLux (the OpenEXR lat-long convention): the image's
        // centre column is +Z, its quarter +X, its three quarters -X and its
        // edges -Z; the top row is +Y. Two columns of eight per direction, the
        // top and bottom rows of four their own colours.
        {
            std::vector<unsigned char> bands(8*4*3, 0);
            auto set = [&](int x, int y, unsigned char r, unsigned char g, unsigned char b) {
                unsigned char* p = &bands[(size_t(y)*8+x)*3]; p[0]=r; p[1]=g; p[2]=b;
            };
            for (int y=0;y<4;++y)
                for (int x=0;x<8;++x) {
                    if (y==0) set(x,y,0,255,255);          // +Y: cyan
                    else if (y==3) set(x,y,255,0,255);     // -Y: magenta
                    else if (x==7 || x==0) set(x,y,255,0,0); // -Z: red
                    else if (x<=2) set(x,y,0,255,0);       // +X: green
                    else if (x<=4) set(x,y,0,0,255);       // +Z: blue
                    else set(x,y,255,255,0);               // -X: yellow
                }
            auto bandTexture = image(bands, 8, 4);
            EnvironmentMap bandMap(&bandTexture, Color3(1.0f), *kColor);
            struct Probe { Float3 direction; Color3 colour; const char* what; };
            const Probe probes[] = {
                {Float3(0,0,-1), Color3(1,0,0), "-Z must read the image's left and right edges"},
                {Float3(1,0,0), Color3(0,1,0), "+X must read the image's first quarter"},
                {Float3(0,0,1), Color3(0,0,1), "+Z must read the image's centre"},
                {Float3(-1,0,0), Color3(1,1,0), "-X must read the image's third quarter"},
                {Float3(0,1,0), Color3(0,1,1), "+Y must read the image's top row"},
                {Float3(0,-1,0), Color3(1,0,1), "-Y must read the image's bottom row"},
            };
            for (auto const& probe : probes) {
                const Color3 value = bandMap.radiance(probe.direction);
                require((value - probe.colour).length() < 1e-3f, probe.what);
            }
        }

        // Non-uniform transforms exercise the solid-angle Jacobian. E[1/pdf]
        // remains the sphere area when sample and PDF transforms agree.
        TransformedEnvironmentMap transformed(&constantTexture, Color3(1),
            {2,0,0, 0,.5f,0, 0,0,1.5f}, *kColor);
        inversePdfMean=0;
        for(int i=0;i<250000;++i) {
            EnvironmentSample s=transformed.sampleDirection(seed);
            require(std::fabs(s.pdf-transformed.directionPdf(s.wi)) < 2e-5f,
                    "transformed sample and queried PDFs differ");
            inversePdfMean += 1.0/s.pdf;
        }
        inversePdfMean/=250000.0;
        require(std::fabs(inversePdfMean-4.0*PI) < 0.08,
                "transformed PDF is not normalized");
        TransformedEnvironmentMap rotated(&brightTexture, Color3(1),
            {0,0,1, 0,1,0, -1,0,0}, *kColor);
        // Filtering changes radiance, not sampled directions, PDFs or RNG.
        // Both MIS techniques must evaluate an identical outgoing footprint.
        for (Environment* environment : std::vector<Environment*>{&brightMap, &transformed, &rotated}) {
            for (float radius : {0.0f, 0.001f, 0.15f}) {
                const prism::DirectionFootprint footprint{radius, prism::TextureFiltering::Filtered};
                unsigned referenceSeed=1928, filteredSeed=referenceSeed;
                for (int i=0;i<1024;++i) {
                    const auto reference=environment->sampleDirection(referenceSeed);
                    const auto filtered=environment->sampleDirection(filteredSeed,footprint);
                    require(referenceSeed==filteredSeed && (reference.wi-filtered.wi).is_zero() && reference.pdf==filtered.pdf,
                            "Filtering changed environment sampling distribution or RNG");
                    const auto queried=environment->radiance(filtered.wi,footprint);
                    require((queried-filtered.radiance).is_zero(),
                            "NEE and BSDF techniques filter the same environment direction differently");
                }
                for (auto direction : {Float3(0,1,0),Float3(0,-1,0),Float3(1,0,0)}) {
                    const auto value=environment->radiance(direction,footprint);
                    require(std::isfinite(value.x()) && std::isfinite(value.y()) && std::isfinite(value.z()),
                            "Environment footprint produced non-finite pole or seam radiance");
                }
            }
        }
        // Light samples (no footprint) look the radiance up at the sampled
        // map coordinates instead of the direction's: the same value up to
        // rounding, with the same direction and density; with a footprint
        // the lookup stays by direction.
        for (Environment* environment : std::vector<Environment*>{&brightMap, &transformed, &rotated}) {
            const prism::DirectionFootprint point{0.0f, prism::TextureFiltering::Filtered};
            const prism::DirectionFootprint wide{0.15f, prism::TextureFiltering::Filtered};
            float worst = 0.0f;
            for (int i = 0; i < 20000; ++i) {
                const float u[4] = {rnd(seed), rnd(seed), rnd(seed), rnd(seed)};
                const auto sampled = environment->sampleDirectionUniform(u, point);
                const auto filtered = environment->sampleDirectionUniform(u, wide);
                require((sampled.wi - filtered.wi).is_zero() && sampled.pdf == filtered.pdf,
                        "the sampled lookup changed the light sample's direction or density");
                require((filtered.radiance - environment->radiance(filtered.wi, wide)).is_zero(),
                        "a light sample with a footprint must look its radiance up by direction");
                const Color3 queried = environment->radiance(sampled.wi, point);
                for (int c = 0; c < 3; ++c)
                    worst = std::max(worst, std::fabs(sampled.radiance[c] - queried[c]) / std::max(queried[c], 1e-3f));
            }
            std::cout << "light sample radiance against the lookup by direction: " << worst << " at most\n";
            require(worst < 1e-4f, "the sampled lookup differs from the lookup by direction");
        }
        for (int i=0;i<10000;++i) {
            const auto s=rotated.sampleDirection(seed);
            require(std::fabs(s.pdf-rotated.directionPdf(s.wi))<2e-5f,
                    "Rotation changed the sampling density");
            require((s.radiance-brightMap.radiance(Float3(s.wi.z(),s.wi.y(),-s.wi.x()))).length()<1e-5f,
                    "Dome rotation changed radiance orientation");
        }
        std::vector<unsigned char> black(8*4*3,0);
        auto blackTexture=image(black,8,4);
        EnvironmentMap blackMap(&blackTexture, Color3(1.0f), *kColor);
        auto blackSample=blackMap.sampleDirection(seed);
        require(blackSample.radiance.is_zero() && std::isfinite(blackSample.pdf) && blackSample.pdf>0,
                "Black HDR must fall back to a valid uniform distribution");
        std::vector<unsigned char> tall(2*8192*3,255);
        auto tallTexture=image(tall,2,8192);
        EnvironmentMap poles(&tallTexture,Color3(1), *kColor);
        require(std::isfinite(poles.directionPdf(Float3(0,1,0))) &&
                poles.directionPdf(Float3(0,1,0))>0,
                "High resolution pole density must remain finite");
        std::vector<unsigned char> polarPixels(2*16384*3,0);
        for (int row=0;row<3;++row)
            for(int i=0;i<6;++i) polarPixels[row*6+i]=static_cast<unsigned char>(64*(row+1));
        auto polarTexture=image(polarPixels,2,16384);
        EnvironmentMap polarMap(&polarTexture,Color3(1), *kColor);
        for(int i=0;i<20000;++i) {
            const auto s=polarMap.sampleDirection(seed);
            require(std::abs(s.pdf-polarMap.directionPdf(s.wi)) < 1e-3f*s.pdf,
                    "Polar HDR sample lost its angular row to float rounding");
        }
        // Half floats: representable values survive, others round to within
        // half a unit of the 11-bit mantissa (of 2^-24 below 2^-14).
        for (float v : {0.0f, 1.0f, 0.5f, -2.0f, 65504.0f, 1.0f / 1048576.0f, 0.1f, 3.14159f, 1234.567f, 6.0e-6f}) {
            const float back = EnvironmentMap::HalfToFloat(EnvironmentMap::FloatToHalf(v));
            const bool exact = v == 0.0f || v == 1.0f || v == 0.5f || v == -2.0f || v == 65504.0f || v == 1.0f / 1048576.0f;
            require(exact ? back == v : std::fabs(back - v) <= std::max(std::fabs(v) / 2048.0f, 3.0e-8f), "half float round trip");
        }
        // The texels kept in memory give what the texture system's lookup
        // gives: unfiltered to rounding, filtered within the difference of
        // the two filters on a smooth sky.
        {
            const int w = 64, h = 32;
            std::vector<unsigned char> sky(size_t(w) * h * 3);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    sky[(size_t(y) * w + x) * 3 + 0] = static_cast<unsigned char>(128 + 100 * std::sin(6.2831853f * x / w));
                    sky[(size_t(y) * w + x) * 3 + 1] = static_cast<unsigned char>(40 + 6 * y);
                    sky[(size_t(y) * w + x) * 3 + 2] = static_cast<unsigned char>(128 + 100 * std::cos(6.2831853f * 2 * x / w));
                }
            auto skyTexture = image(sky, w, h);
            EnvironmentMap memory(&skyTexture, Color3(1.5f), *kColor);
            EnvironmentMap system(&skyTexture, Color3(1.5f), *kColor);
            memory.lookupInMemory = true;
            system.lookupInMemory = false;
            double sharp = 0.0, filtered = 0.0, filteredMean = 0.0;
            unsigned state = 5;
            for (int i = 0; i < 20000; ++i) {
                const Float3 d = system.sampleDirection(state).wi;
                prism::DirectionFootprint footprint;
                const Color3 a = memory.radiance(d, footprint), b = system.radiance(d, footprint);
                footprint.angularRadius = 0.02f + 0.3f * float(i % 16) / 16.0f;
                footprint.filtering = prism::TextureFiltering::Filtered;
                const Color3 c = memory.radiance(d, footprint), e = system.radiance(d, footprint);
                for (int k = 0; k < 3; ++k) {
                    sharp = std::max(sharp, double(std::fabs(a[k] - b[k])));
                    filtered = std::max(filtered, double(std::fabs(c[k] - e[k])));
                }
                for (int k = 0; k < 3; ++k) filteredMean += std::fabs(c[k] - e[k]) / 60000.0;
            }
            // Measured: 0.00036 (half floats), 0.28 at a pole under the
            // widest footprint, 0.003 on average (the sky spans 0 to 1.34).
            std::cout << "dome lookup in memory vs texture system: unfiltered " << sharp << ", filtered " << filtered
                      << " at most, " << filteredMean << " on average\n";
            require(memory.importanceBytes() > system.importanceBytes(), "the dome's texels are counted once built");
            require(sharp < 0.002 && filtered < 0.4 && filteredMean < 0.008,
                    "in-memory dome lookups must match the texture system's");
        }
        // Nearly round footprints, exactly round ones included, are looked up
        // at the level of half their extent: no jump at the horizon.
        {
            const int w = 512, h = 256;
            std::vector<unsigned char> grey(size_t(w) * h * 3, 128);
            auto greyTexture = image(grey, w, h);
            EnvironmentMap map(&greyTexture, Color3(1.0f), *kColor);
            map.lookupInMemory = true;
            const float texels = 6.0f;
            const prism::DirectionFootprint footprint{texels * PI / float(h), prism::TextureFiltering::Filtered};
            map.radiance(Float3(0, 0, 1), footprint);
            // Each level's texels hold its index, so a lookup returns its level.
            auto& levels = map.levelsState->levels;
            require(levels.size() > 3, "the dome needs its levels");
            for (size_t i = 0; i < levels.size(); ++i) {
                levels[i].half.clear();
                levels[i].wide.assign(size_t(levels[i].width) * levels[i].height * 3, float(i));
            }
            float worst = 0.0f;
            for (int i = 0; i < 40000; ++i) {
                const float range = (i % 2 == 0 ? 0.2f : 47.0f) * PI / 180.0f;
                const float elevation = (2.0f * rnd(seed) - 1.0f) * range, longitude = 2.0f * PI * rnd(seed);
                const Float3 d(std::cos(elevation) * std::sin(longitude), std::sin(elevation),
                               std::cos(elevation) * std::cos(longitude));
                const float expected = std::log2(0.5f * texels / std::cos(elevation));
                worst = std::max(worst, std::fabs(map.radiance(d, footprint)[0] - expected));
            }
            std::cout << "dome level of nearly round footprints: off by " << worst << " at most\n";
            require(worst < 0.02f, "a nearly round dome footprint must be looked up at the level of half its extent");
        }
        {
            // The guided search finds the entry and fraction the plain one
            // does, bit for bit: skewed masses (a sun among dark texels),
            // tiny tables, and the ends of the sampler's grid.
            unsigned state = 12345u;
            const auto next = [&] { state = state * 1664525u + 1013904223u; return state; };
            for (uint32_t n : {1u, 2u, 3u, 15u, 16u, 17u, 100u, 2049u, 4096u}) {
                // Starts as QuantizeStarts makes them: 0, then strictly increasing.
                std::vector<double> masses(n);
                double total = 0.0;
                for (uint32_t i = 0; i < n; ++i) {
                    const uint32_t r = next();
                    total += masses[i] = (r & 7u) == 0u ? 1e6 * (r >> 8) : (r & 1u) ? 1e-9 : double(r >> 16);
                }
                std::vector<uint32_t> starts(n, 0u);
                double cumulative = 0.0;
                uint64_t previous = 0;
                for (uint32_t i = 1; i < n; ++i) {
                    cumulative += masses[i - 1];
                    uint64_t start = uint64_t(std::llround(cumulative / total * 4294967296.0));
                    start = std::min<uint64_t>(std::max<uint64_t>(start, previous + 1), (uint64_t(1) << 32) - (n - i));
                    starts[i] = uint32_t(previous = start);
                }
                const uint32_t bits = EnvironmentMap::GuideBits(n);
                std::vector<uint32_t> guide(size_t(1) << bits);
                EnvironmentMap::BuildGuide(starts.data(), n, bits, guide.data());
                for (int i = 0; i < 20000; ++i) {
                    float u = float(next() >> 8) / 16777216.0f, low = float(next() >> 8) / 16777216.0f;
                    if (i == 0) u = low = 0.0f;
                    if (i == 1) u = low = 16777215.0f / 16777216.0f;
                    float plainFraction = 0.0f, guidedFraction = 0.0f;
                    const uint32_t plain = EnvironmentMap::InvertStarts(starts.data(), n, u, low, plainFraction);
                    const uint32_t guided = EnvironmentMap::InvertStartsGuided(starts.data(), n, guide.data(), bits, u,
                                                                               low, guidedFraction);
                    require(plain == guided && std::bit_cast<uint32_t>(plainFraction) ==
                                                   std::bit_cast<uint32_t>(guidedFraction),
                            "the guided distribution search must match the plain one");
                }
            }
        }
        {
            // directionPdf from the cached row cells (polar extents, cosines,
            // versines) and computed per call: the same bits.
            std::vector<unsigned char> sky(64 * 32 * 3);
            uint32_t state = 777u;
            for (unsigned char& v : sky) { state = state * 1664525u + 1013904223u; v = (state >> 24) & 0xffu; }
            auto skyTexture = image(sky, 64, 32);
            EnvironmentMap cached(&skyTexture, Color3(1.0f), *kColor);
            EnvironmentMap computed = cached;
            computed.rowCells.clear();
            require(!cached.rowCells.empty(), "the map must cache its row cells");
            unsigned directionSeed = 99u;
            for (int i = 0; i < 100000; ++i) {
                const EnvironmentSample s = cached.sampleDirection(directionSeed);
                const float y = 1.0f - 2.0f * rnd(directionSeed), phi = 2.0f * PI * rnd(directionSeed);
                const float r = std::sqrt(std::max(0.0f, 1.0f - y * y));
                for (const Float3& d : {s.wi, Float3(r * std::cos(phi), y, r * std::sin(phi))})
                    require(std::bit_cast<uint32_t>(cached.directionPdf(d)) ==
                                std::bit_cast<uint32_t>(computed.directionPdf(d)),
                            "directionPdf must not depend on the cached row cells");
            }
        }
        {
            // DomeLevel::bilinear against the plain formulation (a remainder
            // for every column, the storage checked per texel read): the same
            // bits, in both storages, for coordinates inside, outside and far
            // outside [0, 1).
            uint32_t state = 12345u;
            const auto next = [&] { state = state * 1664525u + 1013904223u; return state; };
            for (bool half : {false, true}) {
                for (int w : {1, 2, 7, 64}) {
                    for (int h : {1, 3, 32}) {
                        EnvironmentMap::DomeLevel level;
                        level.width = w; level.height = h;
                        std::vector<float> values(size_t(w) * h * 3);
                        for (float& v : values) v = float(next() >> 8) / 65536.0f - 16.0f;
                        if (half) {
                            for (float v : values) level.half.push_back(EnvironmentMap::FloatToHalf(v));
                        } else {
                            level.wide = values;
                        }
                        const auto reference = [&](float s, float t) {
                            const auto at = [&](size_t i) {
                                return half ? EnvironmentMap::HalfToFloat(level.half[i]) : level.wide[i];
                            };
                            const float x = s * float(w) - 0.5f, y = t * float(h) - 0.5f;
                            const float fx0 = std::floor(x), fy0 = std::floor(y);
                            const float fx = x - fx0, fy = y - fy0;
                            int x0 = int(fx0) % w;
                            if (x0 < 0) x0 += w;
                            const int x1 = x0 + 1 == w ? 0 : x0 + 1;
                            const int y0 = std::clamp(int(fy0), 0, h - 1), y1 = std::clamp(int(fy0) + 1, 0, h - 1);
                            const size_t r0 = size_t(y0) * w * 3, r1 = size_t(y1) * w * 3;
                            Color3 result;
                            for (int c = 0; c < 3; ++c) {
                                const float a = at(r0 + size_t(x0) * 3 + c), b = at(r0 + size_t(x1) * 3 + c);
                                const float d = at(r1 + size_t(x0) * 3 + c), e = at(r1 + size_t(x1) * 3 + c);
                                const float top = a + fx * (b - a), bottom = d + fx * (e - d);
                                result[c] = top + fy * (bottom - top);
                            }
                            return result;
                        };
                        for (int i = 0; i < 4000; ++i) {
                            const float range = i % 4 == 0 ? 1.0f : i % 4 == 1 ? 3.0f : i % 4 == 2 ? 1e3f : 1e6f;
                            const float s = (float(next() >> 8) / 16777216.0f - 0.5f) * 2.0f * range + 0.5f;
                            const float t = (float(next() >> 8) / 16777216.0f - 0.5f) * 2.0f * range + 0.5f;
                            const Color3 expected = reference(s, t), actual = level.bilinear(s, t);
                            for (int c = 0; c < 3; ++c)
                                require(std::bit_cast<uint32_t>(expected[c]) == std::bit_cast<uint32_t>(actual[c]),
                                        "the dome level's bilinear lookup must match the plain formulation");
                        }
                    }
                }
            }
        }
        std::cout << "environment sampling tests passed\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n'; return 1;
    }
}
