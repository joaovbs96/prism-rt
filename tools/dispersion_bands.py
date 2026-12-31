#!/usr/bin/env python3
"""Prints kDispersionDensity and kDispersionCdf of shaders/integrator/dispersion.h.

    python tools/dispersion_bands.py

Each ACEScg channel's band is its colour matching function: CIE 1931 2-degree
x-bar, y-bar, z-bar (the multi-lobe fit of Wyman, Sloan and Shirley 2013,
"Simple Analytic Approximations to the CIE XYZ Color Matching Functions")
through the XYZ to AP1 matrix, negative lobes clamped to zero. The tables hold
the band at the nodes of a uniform grid from 400 to 700 nm, with the two end
nodes set to zero: its density (per micrometre), which is linear between the
nodes and integrates to 1, and the integral of that density up to each node.
Standard library only.
"""
import math

FIRST, LAST, STEP = 400, 700, 5  # nm

# XYZ to ACEScg (AP1, D60).
XYZ_TO_AP1 = ((1.6410233797, -0.3248032942, -0.2364246952),
              (-0.6636628587, 1.6153315917, 0.0167563477),
              (0.0117218943, -0.0082844420, 0.9883948585))


def lobe(l, mu, below, above):
    t = (l - mu) / (below if l < mu else above)
    return math.exp(-0.5 * t * t)


def cie1931(l):
    x = 1.056 * lobe(l, 599.8, 37.9, 31.0) + 0.362 * lobe(l, 442.0, 16.0, 26.7) - 0.065 * lobe(l, 501.1, 20.4, 26.2)
    y = 0.821 * lobe(l, 568.8, 46.9, 40.5) + 0.286 * lobe(l, 530.9, 16.3, 31.1)
    z = 1.217 * lobe(l, 437.0, 11.8, 36.0) + 0.681 * lobe(l, 459.0, 26.0, 13.8)
    return x, y, z


def band(channel, l):
    """The channel's clamped colour matching function at l (nm), not normalised."""
    return max(0.0, sum(m * v for m, v in zip(XYZ_TO_AP1[channel], cie1931(l))))


def tables(channel):
    """The channel's density and cumulative distribution at the grid's nodes."""
    values = [band(channel, l) for l in range(FIRST, LAST + STEP, STEP)]
    values[0] = values[-1] = 0.0
    width = STEP / 1000.0
    # The end nodes are zero, so the trapezoids add up to the sum of the nodes.
    scale = 1.0 / (width * sum(values))
    density = [round(v * scale, 5) for v in values]
    cdf = [0.0]
    for a, b in zip(density, density[1:]):
        cdf.append(cdf[-1] + 0.5 * width * (a + b))
    return density, [c / cdf[-1] for c in cdf]


def print_table(name, digits, rows):
    print("static const float %s[3 * %d] = {" % (name, len(rows[0])))
    for channel, row in zip("RGB", rows):
        values = ["%.*ff" % (digits, v) for v in row]
        print("    // " + channel)
        for start in range(0, len(values), 10):
            print("    " + ", ".join(values[start:start + 10]) + ",")
    print("};")


def main():
    densities, cdfs = zip(*(tables(channel) for channel in range(3)))
    print_table("kDispersionDensity", 5, densities)
    print_table("kDispersionCdf", 8, cdfs)


if __name__ == "__main__":
    main()
