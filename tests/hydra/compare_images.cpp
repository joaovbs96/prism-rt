#include <OpenImageIO/imagebuf.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
// The three channels compared: R, G, B (or <layer>.R/G/B, X/Y/Z, U/V), else
// the first three.
bool Channels(OIIO::ImageSpec const& spec, std::string const& layer, int* indices) {
    const std::string prefix = layer.empty() ? std::string() : layer + ".";
    static const char* const color[] = {"R", "G", "B"};
    static const char* const vector[] = {"X", "Y", "Z"};
    for (const char* const* names : {color, vector}) {
        bool found = true;
        for (int c = 0; c < 3 && found; ++c) {
            indices[c] = spec.channelindex(prefix + names[c]);
            found = indices[c] >= 0;
        }
        if (found) return true;
    }
    // A single-channel layer (an id or a depth): that channel three times.
    if (!layer.empty()) {
        int single = -1, count = 0;
        for (int c = 0; c < spec.nchannels; ++c) {
            const std::string& name = spec.channelnames[c];
            if (name == layer || name.rfind(prefix, 0) == 0) { single = c; ++count; }
        }
        if (count != 1) return false;
        for (int c = 0; c < 3; ++c) indices[c] = single;
        return true;
    }
    if (spec.nchannels < 3) return false;
    for (int c = 0; c < 3; ++c) indices[c] = c;
    return true;
}

// Which empty pictures a comparison accepts.
struct Allowed {
    bool black = false;  // --allow-black: no light at all
    bool flat = false;   // --allow-flat: one value everywhere, other than black
};

// The exit code for a picture that shows nothing: neither a match (0) nor a
// difference (1), so a test that expects a difference fails too.
constexpr int kEmptyPicture = 2;

// True, with a message, when the compared pixels show nothing: a value that is not finite,
// black, one value everywhere, or alpha 0 everywhere. Two such pictures are equal.
bool Empty(char const* name, OIIO::ImageBuf const& image, int const* channels, bool layer, int const* crop,
           Allowed allowed) {
    const auto& spec = image.spec();
    const int alpha = layer ? -1 : spec.alpha_channel;
    std::vector<float> p(spec.nchannels);
    double low[3], high[3], peak = 0, opacity = 0;
    bool first = true;
    for (int y = crop[1]; y < crop[3]; ++y)
        for (int x = crop[0]; x < crop[2]; ++x) {
            image.getpixel(spec.x + x, spec.y + y, p.data());
            for (int c = 0; c < 3; ++c) {
                const double v = p[channels[c]];
                if (!std::isfinite(v)) {
                    std::cerr << name << ": non-finite pixel at " << x << ',' << y << '\n';
                    return true;
                }
                low[c] = first ? v : std::min(low[c], v);
                high[c] = first ? v : std::max(high[c], v);
                peak = std::max(peak, std::abs(v));
            }
            if (alpha >= 0) opacity = std::max(opacity, std::abs(double(p[alpha])));
            first = false;
        }
    const char* found = nullptr;
    const char* option = nullptr;
    // Rounding is not a picture.
    const double rounding = 1e-6 * std::max(1.0, peak);
    if (peak <= 1e-6) {
        if (!allowed.black) found = "black", option = "--allow-black";
    } else if (high[0] - low[0] <= rounding && high[1] - low[1] <= rounding && high[2] - low[2] <= rounding) {
        if (!allowed.flat) found = "of one value", option = "--allow-flat";
    } else if (alpha >= 0 && opacity == 0) {
        found = "fully transparent";
    }
    if (!found) return false;
    std::cerr << name << ": the picture is " << found << ", so the comparison shows nothing";
    if (option) std::cerr << " (" << option << " if the test expects this)";
    std::cerr << '\n';
    return true;
}

// prism_compare_images image.exr --expect-mean <value> [--mean-tolerance 0.01]
// [--max-deviation <d>] [--crop x0 y0 x1 y1] [--max-value <v>] [--min-peak <v>]:
// the mean luminance of the pixels in [x0, x1) x [y0, y1) (default: all) is
// within the tolerance of the value, and their standard deviation at most d
// (aliasing, point sampling); the brightest channel of those pixels is at
// most --max-value (radiance clamps) and at least --min-peak.
// --max-dark-fraction <luminance> <fraction>: at most that fraction of those
// pixels is darker than the luminance (black spots on a bright image).
// --layer NAME reads that layer's channels (an AOV) instead of the colour.
int ExpectMean(int argc, char** argv) {
    double expected = 0, tolerance = .01, maxDeviation = -1, maxValue = -1, minPeak = -1;
    double darkLuminance = 0, maxDarkFraction = -1;
    int crop[4] = {0, 0, -1, -1};
    std::string layer;
    bool usage = false;
    for (int i = 2; i < argc && !usage; ++i) {
        const std::string option = argv[i];
        if (option == "--expect-mean" && i + 1 < argc) expected = std::stod(argv[++i]);
        else if (option == "--mean-tolerance" && i + 1 < argc) tolerance = std::stod(argv[++i]);
        else if (option == "--max-deviation" && i + 1 < argc) maxDeviation = std::stod(argv[++i]);
        else if (option == "--max-value" && i + 1 < argc) maxValue = std::stod(argv[++i]);
        else if (option == "--min-peak" && i + 1 < argc) minPeak = std::stod(argv[++i]);
        else if (option == "--layer" && i + 1 < argc) layer = argv[++i];
        else if (option == "--crop" && i + 4 < argc)
            for (int k = 0; k < 4; ++k) crop[k] = std::stoi(argv[++i]);
        else if (option == "--max-dark-fraction" && i + 2 < argc) {
            darkLuminance = std::stod(argv[++i]);
            maxDarkFraction = std::stod(argv[++i]);
        } else usage = true;
    }
    OIIO::ImageBuf image(argv[1]);
    int c[3];
    if (usage || !image.read(0, 0, true, OIIO::TypeDesc::FLOAT) || !Channels(image.spec(), layer, c)) {
        std::cerr << "usage: prism_compare_images image.exr --expect-mean <value> [--mean-tolerance 0.01]"
                     " [--max-deviation <d>] [--crop x0 y0 x1 y1] [--max-value <v>] [--min-peak <v>]"
                     " [--max-dark-fraction <luminance> <fraction>] [--layer NAME] "
                  << image.geterror() << '\n';
        return 2;
    }
    const auto& spec = image.spec();
    if (crop[2] < 0) crop[2] = spec.width;
    if (crop[3] < 0) crop[3] = spec.height;
    if (crop[0] < 0 || crop[1] < 0 || crop[2] > spec.width || crop[3] > spec.height || crop[0] >= crop[2] ||
        crop[1] >= crop[3]) {
        std::cerr << "Crop outside the image\n";
        return 2;
    }
    const double weights[3] = {.2126, .7152, .0722};
    std::vector<float> p(spec.nchannels);
    double sum = 0, squares = 0, peak = 0, dark = 0;
    for (int y = crop[1]; y < crop[3]; ++y)
        for (int x = crop[0]; x < crop[2]; ++x) {
            image.getpixel(spec.x + x, spec.y + y, p.data());
            double luminance = 0;
            for (int k = 0; k < 3; ++k) {
                luminance += weights[k] * p[c[k]];
                peak = std::max(peak, double(p[c[k]]));
            }
            if (!std::isfinite(luminance)) {
                std::cerr << "Non-finite pixel at " << x << ',' << y << '\n';
                return 1;
            }
            sum += luminance;
            squares += luminance * luminance;
            if (luminance < darkLuminance) ++dark;
        }
    const double count = double(crop[2] - crop[0]) * double(crop[3] - crop[1]);
    const double mean = sum / count;
    const double deviation = std::sqrt(std::max(0.0, squares / count - mean * mean));
    std::cout << "Mean luminance: " << mean << " (expected " << expected << " +- " << tolerance
              << "); standard deviation: " << deviation;
    if (maxDeviation >= 0) std::cout << " (at most " << maxDeviation << ')';
    std::cout << "; brightest channel: " << peak;
    if (maxValue >= 0) std::cout << " (at most " << maxValue << ')';
    if (minPeak >= 0) std::cout << " (at least " << minPeak << ')';
    if (maxDarkFraction >= 0)
        std::cout << "; below " << darkLuminance << ": " << dark / count << " (at most " << maxDarkFraction << ')';
    std::cout << '\n';
    return std::abs(mean - expected) <= tolerance && (maxDeviation < 0 || deviation <= maxDeviation) &&
                   (maxValue < 0 || peak <= maxValue) && (minPeak < 0 || peak >= minPeak) &&
                   (maxDarkFraction < 0 || dark / count <= maxDarkFraction)
               ? 0
               : 1;
}

// prism_compare_images a.exr b.exr --identical: the same parts (subimages),
// each with the same name, data and display windows, channel names and
// channel types, and every value of every channel bit for bit the same. At
// least one channel must vary, or the images show nothing (Empty).
int Identical(char const* first, char const* second) {
    auto inputA = OIIO::ImageInput::open(first);
    auto inputB = OIIO::ImageInput::open(second);
    if (!inputA || !inputB) {
        std::cerr << "Cannot open images: " << OIIO::geterror() << '\n';
        return 2;
    }
    int part = 0;
    bool varies = false;
    for (;; ++part) {
        const bool moreA = inputA->seek_subimage(part, 0), moreB = inputB->seek_subimage(part, 0);
        if (moreA != moreB) {
            std::cerr << "Part " << part << " is in only one image\n";
            return 1;
        }
        if (!moreA) break;
        const OIIO::ImageSpec a = inputA->spec(), b = inputB->spec();
        const std::string nameA = a.get_string_attribute("name"), nameB = b.get_string_attribute("name");
        auto window = [](OIIO::ImageSpec const& s) {
            return std::vector<int>{s.x, s.y, s.width, s.height, s.full_x, s.full_y, s.full_width, s.full_height};
        };
        if (nameA != nameB || window(a) != window(b) || a.channelnames != b.channelnames ||
            a.nchannels != b.nchannels) {
            std::cerr << "Part " << part << " ('" << nameA << "', '" << nameB
                      << "'): names, windows or channels differ\n";
            return 1;
        }
        for (int c = 0; c < a.nchannels; ++c)
            if (a.channelformat(c) != b.channelformat(c)) {
                std::cerr << "Part " << part << ": channel " << a.channelnames[c] << " has another type\n";
                return 1;
            }
        // Raw bytes in each channel's own type: bit for bit.
        std::vector<unsigned char> pixelsA(a.image_bytes(true)), pixelsB(b.image_bytes(true));
        if (!inputA->read_image(part, 0, 0, a.nchannels, OIIO::TypeUnknown, pixelsA.data()) ||
            !inputB->read_image(part, 0, 0, b.nchannels, OIIO::TypeUnknown, pixelsB.data())) {
            std::cerr << "Cannot read part " << part << ": " << inputA->geterror() << ' ' << inputB->geterror()
                      << '\n';
            return 2;
        }
        if (pixelsA != pixelsB) {
            std::cerr << "Part " << part << " ('" << nameA << "'): pixels differ\n";
            return 1;
        }
        // Every channel of the first pixel, in raw bytes, against the others.
        const size_t pixel = a.pixel_bytes(true);
        for (size_t at = pixel; at < pixelsA.size() && !varies; at += pixel)
            varies = !std::equal(pixelsA.begin(), pixelsA.begin() + std::ptrdiff_t(pixel),
                                 pixelsA.begin() + std::ptrdiff_t(at));
        std::cout << "Part " << part << " ('" << nameA << "', " << a.nchannels << " channels): identical\n";
    }
    if (!varies) {
        std::cerr << "Every pixel has the same values, so the comparison shows nothing\n";
        return kEmptyPicture;
    }
    std::cout << part << " part" << (part == 1 ? "" : "s") << " identical\n";
    return 0;
}
}

int main(int argc, char** argv) {
    if (argc >= 3 && std::string(argv[2]) == "--expect-mean") return ExpectMean(argc, argv);
    if (argc == 4 && std::string(argv[3]) == "--identical") return Identical(argv[1], argv[2]);
    // Both metrics must be within the tolerance: 1% by default, 0 with --exact.
    // --mean-tolerance sets the mean luminance one separately (noisy images
    // whose renderers sample differently).
    // --relabel compares an id layer up to a renumbering: the two images must
    // match pixel for pixel under one bijection of their values (frontends
    // number their prims differently); negative values (misses) must agree.
    double tolerance = .01, meanTolerance = -1;
    std::string layer;
    bool relabel = false;
    // --same-tags: both images name the same colour space (oiio:ColorSpace and
    // the EXR chromaticities); the pixel comparison reads raw values and
    // cannot tell a mislabelled image from a correct one.
    bool sameTags = false;
    Allowed allowed;
    // --floor other.exr <fraction>: the normalized RMSE tolerance is that
    // fraction of the reference's own noise floor, its normalized RMSE
    // against `other` (the same render with another seed).
    std::string floorImage;
    double floorFraction = -1;
    // --outliers N: both metrics leave out the N pixels that differ most.
    // Noisy renders whose devices round differently can trace a few paths
    // differently (manifold walks): one such path's sample can dominate the
    // error of an image that otherwise matches.
    int outliers = 0;
    // --crop x0 y0 x1 y1: compare only the pixels in [x0, x1) x [y0, y1)
    // (default: all), such as the region a caustic lights.
    int crop[4] = {0, 0, -1, -1};
    // --expect-difference: succeed only when both images were compared and are
    // not within the tolerances. Unlike WILL_FAIL, an image that is missing,
    // empty or of another size still fails.
    bool expectDifference = false;
    bool usage = argc < 3;
    for (int i = 3; i < argc && !usage; ++i) {
        const std::string option = argv[i];
        if (option == "--exact") tolerance = 0.0;
        else if (option == "--tolerance" && i + 1 < argc) tolerance = std::stod(argv[++i]);
        else if (option == "--mean-tolerance" && i + 1 < argc) meanTolerance = std::stod(argv[++i]);
        else if (option == "--layer" && i + 1 < argc) layer = argv[++i];
        else if (option == "--relabel") relabel = true;
        else if (option == "--same-tags") sameTags = true;
        else if (option == "--allow-black") allowed.black = true;
        else if (option == "--allow-flat") allowed.flat = true;
        else if (option == "--expect-difference") expectDifference = true;
        else if (option == "--outliers" && i + 1 < argc) outliers = std::max(0, std::stoi(argv[++i]));
        else if (option == "--floor" && i + 2 < argc) {
            floorImage = argv[++i];
            floorFraction = std::stod(argv[++i]);
        } else if (option == "--crop" && i + 4 < argc) {
            for (int k = 0; k < 4; ++k) crop[k] = std::stoi(argv[++i]);
        } else usage = true;
    }
    if (meanTolerance < 0) meanTolerance = tolerance;
    if (usage || (expectDifference && relabel) || !(tolerance >= 0) || (!floorImage.empty() && !(floorFraction >= 0))) {
        std::cerr << "usage: prism_compare_images reference.exr actual.exr --identical\n"
                     "       prism_compare_images reference.exr actual.exr [--exact | --tolerance 0.01]"
                     " [--mean-tolerance 0.01] [--floor other.exr <fraction>] [--outliers N] [--layer NAME [--relabel]]"
                     " [--same-tags] [--crop x0 y0 x1 y1] [--allow-black] [--allow-flat] [--expect-difference]\n";
        return 2;
    }
    OIIO::ImageBuf reference(argv[1]), actual(argv[2]);
    if (!reference.read(0, 0, true, OIIO::TypeDesc::FLOAT) ||
        !actual.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
        std::cerr << "Cannot read images: " << reference.geterror() << ' ' << actual.geterror() << '\n';
        return 2;
    }
    const auto& a = reference.spec();
    const auto& b = actual.spec();
    int ca[3], cb[3];
    if (a.width != b.width || a.height != b.height || !Channels(a, layer, ca) || !Channels(b, layer, cb)) {
        std::cerr << "Image dimensions/channels differ\n";
        return 1;
    }
    if (crop[2] < 0) crop[2] = a.width;
    if (crop[3] < 0) crop[3] = a.height;
    if (!(crop[0] >= 0 && crop[1] >= 0 && crop[0] < crop[2] && crop[1] < crop[3] && crop[2] <= a.width &&
          crop[3] <= a.height)) {
        std::cerr << "Crop outside the image\n";
        return 2;
    }
    if (Empty(argv[1], reference, ca, !layer.empty(), crop, allowed) ||
        Empty(argv[2], actual, cb, !layer.empty(), crop, allowed))
        return kEmptyPicture;
    if (sameTags) {
        const std::string spaceA = a.get_string_attribute("oiio:ColorSpace"), spaceB = b.get_string_attribute("oiio:ColorSpace");
        const OIIO::TypeDesc xyType(OIIO::TypeDesc::FLOAT, 8);
        std::vector<float> xyA(8, 0.0f), xyB(8, 0.0f);
        const bool hasA = a.getattribute("chromaticities", xyType, xyA.data());
        const bool hasB = b.getattribute("chromaticities", xyType, xyB.data());
        bool same = spaceA == spaceB && hasA == hasB;
        for (int i = 0; i < 8 && same; ++i) same = std::abs(xyA[i] - xyB[i]) < 1e-6f;
        if (!same) {
            std::cerr << "Colour space tags differ: '" << spaceA << "' (" << hasA << ") against '" << spaceB
                      << "' (" << hasB << ")\n";
            return 1;
        }
    }
    std::vector<float> p(a.nchannels), q(b.nchannels);
    if (relabel) {
        std::map<float, float> forward, backward;
        size_t conflicts = 0;
        for (int y = 0; y < a.height; ++y)
            for (int x = 0; x < a.width; ++x) {
                reference.getpixel(a.x + x, a.y + y, p.data()); actual.getpixel(b.x + x, b.y + y, q.data());
                const float u = p[ca[0]], v = q[cb[0]];
                auto [f, fAdded] = forward.emplace(u, v);
                auto [r, rAdded] = backward.emplace(v, u);
                // Misses (-1) are -1 in both.
                conflicts += f->second != v || r->second != u || ((u < 0 || v < 0) && u != v);
            }
        std::cout << "Relabelled values: " << forward.size() << "; conflicting pixels: " << conflicts << '\n';
        return conflicts == 0 ? 0 : 1;
    }
    // The normalized RMSE of `other` against the reference and its relative
    // mean luminance error; false on a non-finite pixel.
    auto measure = [&](OIIO::ImageBuf const& other, int const* co, double* nrmse, double* luminanceDelta) {
        const auto& s = other.spec();
        double error = 0, energy = 0, referenceLuminance = 0, otherLuminance = 0;
        const double weights[3] = {.2126, .7152, .0722};
        std::vector<float> o(s.nchannels);
        // The pixels left out (--outliers): those of the crop with the largest
        // squared error.
        std::vector<bool> skip(size_t(a.width) * a.height, false);
        if (outliers > 0) {
            std::vector<std::pair<double, size_t>> errors;
            errors.reserve(skip.size());
            for (int y = crop[1]; y < crop[3]; ++y)
                for (int x = crop[0]; x < crop[2]; ++x) {
                    reference.getpixel(a.x + x, a.y + y, p.data()); other.getpixel(s.x + x, s.y + y, o.data());
                    double e = 0;
                    for (int c = 0; c < 3; ++c) e += (double(p[ca[c]]) - o[co[c]]) * (double(p[ca[c]]) - o[co[c]]);
                    errors.emplace_back(std::isfinite(e) ? e : 0.0, size_t(y) * a.width + x);
                }
            const size_t count = std::min(errors.size(), size_t(outliers));
            std::partial_sort(errors.begin(), errors.begin() + count, errors.end(), std::greater<>());
            std::cout << "Left out " << count << " pixels:";
            for (size_t i = 0; i < count; ++i) {
                skip[errors[i].second] = true;
                std::cout << ' ' << errors[i].second % a.width << ',' << errors[i].second / a.width;
            }
            std::cout << '\n';
        }
        for (int y = crop[1]; y < crop[3]; ++y) {
            for (int x = crop[0]; x < crop[2]; ++x) {
                if (skip[size_t(y) * a.width + x]) continue;
                reference.getpixel(a.x + x, a.y + y, p.data()); other.getpixel(s.x + x, s.y + y, o.data());
                for (int c = 0; c < 3; ++c) {
                    const double u = p[ca[c]], v = o[co[c]];
                    if (!std::isfinite(u) || !std::isfinite(v)) {
                        std::cerr << "Non-finite pixel at " << x << ',' << y << '\n';
                        return false;
                    }
                    error += (u - v) * (u - v);
                    energy += u * u;
                    referenceLuminance += weights[c] * u;
                    otherLuminance += weights[c] * v;
                }
            }
        }
        *nrmse = std::sqrt(error / std::max(energy, 1e-20));
        *luminanceDelta = std::abs(otherLuminance - referenceLuminance) / std::max(std::abs(referenceLuminance), 1e-20);
        return true;
    };
    if (!floorImage.empty()) {
        OIIO::ImageBuf floor(floorImage);
        int cf[3];
        if (!floor.read(0, 0, true, OIIO::TypeDesc::FLOAT)) {
            std::cerr << "Cannot read image: " << floor.geterror() << '\n';
            return 2;
        }
        if (floor.spec().width != a.width || floor.spec().height != a.height || !Channels(floor.spec(), layer, cf)) {
            std::cerr << "Floor image dimensions/channels differ\n";
            return 1;
        }
        double floorNrmse = 0, floorMean = 0;
        if (!measure(floor, cf, &floorNrmse, &floorMean)) return 1;
        tolerance = floorFraction * floorNrmse;
        std::cout << "Noise floor: normalized RMSE " << floorNrmse << ", relative mean luminance " << floorMean << '\n';
    }
    double nrmse = 0, luminanceDelta = 0;
    if (!measure(actual, cb, &nrmse, &luminanceDelta)) return 1;
    std::cout << "Normalized RMSE: " << nrmse << "; relative mean luminance error: " << luminanceDelta
              << " (tolerances " << tolerance << ", " << meanTolerance << ")\n";
    const bool match = nrmse <= tolerance && luminanceDelta <= meanTolerance;
    if (expectDifference && match) std::cerr << "The images are the same within the tolerances\n";
    return match != expectDifference ? 0 : 1;
}
