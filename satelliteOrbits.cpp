#include "satelliteOrbits.h"

#include <QtMath>
#include <algorithm>

namespace SatelliteOrbits {
namespace {

constexpr double earthRadiusKm = 6371.0;
constexpr double earthGravity = 398600.4418; // km^3/s^2
constexpr double secondsPerDay = 86400.0;

QVector3D position(const Orbit &orbit, double eccentricAnomaly, double siderealAngle)
{
    const auto point = orbit.semiMajorAxis *
        ((std::cos(eccentricAnomaly) - orbit.eccentricity) * orbit.periapsis +
         std::sin(eccentricAnomaly) * std::sqrt(1.0 - orbit.eccentricity * orbit.eccentricity) * orbit.quadrature);
    const double sinAngle = std::sin(siderealAngle), cosAngle = std::cos(siderealAngle);
    return QVector3D(cosAngle * point.x() + sinAngle * point.y(),
                    -sinAngle * point.x() + cosAngle * point.y(), point.z());
}

} // namespace

QVector<Orbit> readGpCsv(const QByteArray &csv, int limit)
{
    const auto lines = csv.split('\n');
    if (lines.isEmpty() ||
        !lines.first().startsWith("OBJECT_NAME,OBJECT_ID,EPOCH,MEAN_MOTION,ECCENTRICITY,INCLINATION,RA_OF_ASC_NODE,ARG_OF_PERICENTER,MEAN_ANOMALY"))
        return {};
    const auto noradColumn = lines.first().trimmed().split(',').indexOf("NORAD_CAT_ID");
    QVector<Orbit> result;
    for (int row = 1; row < lines.size(); ++row) {
        const auto parts = lines[row].split(',');
        if (parts.size() < 9)
            continue;
        QDateTime epoch = QDateTime::fromString(QString::fromLatin1(parts[2].trimmed()), Qt::ISODateWithMs);
        if (!epoch.isValid())
            continue;
        epoch.setTimeSpec(Qt::UTC); // CelesTrak GP epochs are UTC.
        double values[6];
        bool valid = true;
        for (int i = 0; i < 6; ++i) {
            bool number = false;
            values[i] = parts[3 + i].toDouble(&number);
            valid &= number && std::isfinite(values[i]);
        }
        if (!valid || values[0] <= 0.0 || values[1] < 0.0 || values[1] >= 1.0)
            continue;
        const double rate = values[0] * (2.0 * M_PI) / secondsPerDay;
        const double radius = std::cbrt(earthGravity / (rate * rate)) / earthRadiusKm;
        if (radius * (1.0 - values[1]) < 1.0 || radius * (1.0 + values[1]) > 20.0)
            continue;
        const double inclination = qDegreesToRadians(values[2]);
        const double node = qDegreesToRadians(values[3]);
        const double periapsis = qDegreesToRadians(values[4]);
        const QVector3D ascending(std::cos(node), std::sin(node), 0.0);
        const QVector3D lateral(-std::sin(node) * std::cos(inclination),
                                 std::cos(node) * std::cos(inclination), std::sin(inclination));
        result.append({epoch, rate, qDegreesToRadians(values[5]), values[1], radius, node,
                       std::cos(periapsis) * ascending + std::sin(periapsis) * lateral,
                       -std::sin(periapsis) * ascending + std::cos(periapsis) * lateral,
                       {QString::fromUtf8(parts[0].trimmed()), QString::fromLatin1(parts[1].trimmed()),
                        noradColumn >= 0 ? QString::fromLatin1(parts.value(noradColumn).trimmed()) : QString()}});
    }
    std::sort(result.begin(), result.end(), [](const Orbit &a, const Orbit &b) {
        return a.node == b.node ? a.meanAnomaly < b.meanAnomaly : a.node < b.node;
    });
    if (result.size() <= limit)
        return result;
    QVector<Orbit> sample;
    sample.reserve(limit);
    for (int i = 0; i < limit; ++i)
        sample.append(result[i * result.size() / limit]);
    return sample;
}

Layer project(const QVector<Orbit> &orbits, const QDateTime &utc)
{
    Layer layer;
    const double daysSinceJ2000 = utc.toMSecsSinceEpoch() / (secondsPerDay * 1000.0) - 10957.5;
    const double sidereal = qDegreesToRadians(std::remainder(280.46061837 + 360.98564736629 * daysSinceJ2000, 360.0));
    layer.satellites.reserve(orbits.size());
    int lastPlane = -1;
    for (const auto &orbit : orbits) {
        const double elapsed = orbit.epoch.msecsTo(utc) / 1000.0;
        const double mean = std::remainder(orbit.meanAnomaly + orbit.meanRate * elapsed, 2.0 * M_PI);
        double eccentric = mean;
        for (int step = 0; step < 10; ++step)
            eccentric -= (eccentric - orbit.eccentricity * std::sin(eccentric) - mean) /
                         (1.0 - orbit.eccentricity * std::cos(eccentric));
        layer.satellites.append({position(orbit, eccentric, sidereal), orbit.identifier});
        layer.radius = qMax(layer.radius, float(orbit.semiMajorAxis * (1.0 + orbit.eccentricity)));

        const int plane = int(orbit.node / (M_PI / 3.0));
        if (plane == lastPlane)
            continue;
        lastPlane = plane;
        QVector<QVector3D> path;
        constexpr int segments = 96;
        path.reserve(segments + 1);
        for (int segment = 0; segment <= segments; ++segment)
            path.append(position(orbit, segment * (2.0 * M_PI / segments), sidereal));
        layer.paths.append(std::move(path));
    }
    return layer;
}

} // namespace SatelliteOrbits
