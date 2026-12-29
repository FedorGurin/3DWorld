#include "solarSystem.h"
#include "fullereneGrid.h"
#include <QtMath>

namespace SolarSystem {
namespace {
constexpr double au = 149597870700.0 / FullereneGrid::earthRadius;
constexpr double obliquity = 23.43928 * M_PI / 180.0;

struct Elements {
    double a, e, inclination, longitude, perihelion, node;
};

// JPL approximate positions of the major planets, table 1 (1800–2050).
constexpr Elements venus{0.72333566, 0.00677672, 3.39467605, 181.97909950, 131.60246718, 76.67984255};
constexpr Elements venusRate{0.00000390, -0.00004107, -0.00078890, 58517.81538729, 0.00268329, -0.27769418};
constexpr Elements earth{1.00000261, 0.01671123, -0.00001531, 100.46457166, 102.93768193, 0.0};
constexpr Elements earthRate{0.00000562, -0.00004392, -0.01294668, 35999.37244981, 0.32327364, 0.0};
constexpr Elements mars{1.52371034, 0.09339410, 1.84969142, -4.55343205, -23.94362959, 49.55953891};
constexpr Elements marsRate{0.00001847, 0.00007882, -0.00813131, 19140.30268499, 0.44441088, -0.29257343};

glm::dvec3 rotateZ(const glm::dvec3 &p, double angle)
{
    const double c = std::cos(angle), s = std::sin(angle);
    return glm::dvec3(c * p.x - s * p.y, s * p.x + c * p.y, p.z);
}

glm::dvec3 rotateX(const glm::dvec3 &p, double angle)
{
    const double c = std::cos(angle), s = std::sin(angle);
    return glm::dvec3(p.x, c * p.y - s * p.z, s * p.y + c * p.z);
}

glm::dvec3 kepler(double a, double e, double inclination, double mean, double argument, double node)
{
    const double m = qDegreesToRadians(std::remainder(mean, 360.0));
    double eccentric = m;
    for (int i = 0; i < 6; ++i)
        eccentric -= (eccentric - e * std::sin(eccentric) - m) / (1.0 - e * std::cos(eccentric));
    const glm::dvec3 orbital(a * (std::cos(eccentric) - e), a * std::sqrt(1.0 - e * e) * std::sin(eccentric), 0.0);
    return rotateZ(rotateX(rotateZ(orbital, qDegreesToRadians(argument)), qDegreesToRadians(inclination)),
                   qDegreesToRadians(node));
}

glm::dvec3 heliocentric(const Elements &initial, const Elements &rate, double centuries)
{
    const double perihelion = initial.perihelion + rate.perihelion * centuries;
    const double node = initial.node + rate.node * centuries;
    return kepler((initial.a + rate.a * centuries) * au, initial.e + rate.e * centuries,
                  initial.inclination + rate.inclination * centuries,
                  initial.longitude + rate.longitude * centuries - perihelion, perihelion - node, node);
}
}

Frame at(qint64 utcMillis)
{
    constexpr qint64 j2000 = 946728000000LL;
    const double days = (double(utcMillis) - j2000) / 86400000.0;
    const double centuries = days / 36525.0;
    const double sidereal = qDegreesToRadians(std::remainder(280.46061837 + 360.98564736629 * days +
                                                    0.000387933 * centuries * centuries, 360.0));
    const auto fixed = [sidereal](const glm::dvec3 &p) { return rotateZ(rotateX(p, obliquity), -sidereal); };
    const auto origin = heliocentric(earth, earthRate, centuries);

    // Mean lunar orbit with the longitude of the ascending node and perigee advancing over time.
    const double node = 125.04452 - 0.05295376 * days;
    const double perigee = 83.35325 + 0.11140353 * days;
    const auto moon = kepler(384400000.0 / FullereneGrid::earthRadius, 0.0549, 5.145,
                             134.96292 + 13.06499295 * days, perigee - node, node);
    return {{glm::dvec3(0.0), fixed(heliocentric(venus, venusRate, centuries) - origin),
             fixed(heliocentric(mars, marsRate, centuries) - origin), fixed(moon)},
            fixed(-origin), fixed(glm::dvec3(0.0, 0.0, 1.0)), sidereal};
}

} // namespace SolarSystem
