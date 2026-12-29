#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>

// The four-point subdivision is adapted from fractal/fractal-interp at c7fceaf.
// A cross-section of the raster must remain a single-valued height profile.
inline double interpolateFractalHeight(const std::array<double, 4> &h, double t, double spacing)
{
    if (!std::isfinite(h[1]))
        return h[2];
    if (!std::isfinite(h[2]))
        return h[1];
    const double linear = h[1] + t * (h[2] - h[1]);
    if (!std::isfinite(h[0]) || !std::isfinite(h[3]))
        return linear;

    using Point = std::complex<double>;
    const Point q0(-1, (h[0] - h[1]) / spacing), q1(0, 0);
    const Point q2(1, (h[2] - h[1]) / spacing), q3(2, (h[3] - h[1]) / spacing);
    const Point first = (q1 - q0) / (q3 - q0) * q2;
    const Point second = (1.0 - (q2 - q3) / (q0 - q3)) * q2;
    if (first.real() <= 0.0 || second.real() <= first.real() || second.real() >= 1.0)
        return linear;

    const std::array<Point, 4> profile{q1, first, second, q2};
    for (int i = 1; i < 4; ++i) {
        if (t <= profile[i].real()) {
            const Point a = profile[i - 1], b = profile[i];
            const double weight = (t - a.real()) / (b.real() - a.real());
            const double height = h[1] + spacing * (a.imag() + weight * (b.imag() - a.imag()));
            return std::clamp(height, std::min(h[1], h[2]), std::max(h[1], h[2]));
        }
    }
    return h[2];
}
