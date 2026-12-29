#pragma once

#include <array>
#include <glm/glm.hpp>
#include <QtGlobal>

namespace SolarSystem {

// Earth-fixed equatorial axes, in mean Earth radii. Body order matches the globe selector.
struct Frame {
    std::array<glm::dvec3, 4> positions;
    glm::dvec3 sun;
    glm::dvec3 eclipticNorth;
    double sidereal;
};

Frame at(qint64 utcMillis);

} // namespace SolarSystem
