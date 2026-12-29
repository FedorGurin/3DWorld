#pragma once

#include <QDateTime>
#include <QVector>
#include <QVector3D>

namespace SatelliteOrbits {

struct Identifier {
    QString name;
    QString international;
    QString norad;
};

struct Orbit {
    QDateTime epoch;
    double meanRate;
    double meanAnomaly;
    double eccentricity;
    double semiMajorAxis;
    double node;
    QVector3D periapsis;
    QVector3D quadrature;
    Identifier identifier;
};

struct Satellite {
    QVector3D position;
    Identifier identifier;
};

struct Layer {
    QVector<Satellite> satellites;
    QVector<QVector<QVector3D>> paths;
    float radius = 1.0f;
};

QVector<Orbit> readGpCsv(const QByteArray &csv, int limit);
Layer project(const QVector<Orbit> &orbits, const QDateTime &utc);

} // namespace SatelliteOrbits
