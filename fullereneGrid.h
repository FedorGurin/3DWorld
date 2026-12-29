#pragma once

#include "QGLViewer/vec.h"
#include <QVector>
#include <QVector3D>

namespace FullereneGrid {

constexpr double earthRadius = 6371000.0;

struct Geographic {
    double latitude;
    double longitude;
};

// A local north/up/east view of the same radial coordinates as the fullerene.
// Chart coordinates remain in metres for tile lookup and legacy telemetry.
class Projection {
public:
    bool setOrigin(double latitude, double longitude);
    Geographic geographic(double north, double east) const;
    qglviewer::Vec chartCoordinates(double latitude, double longitude) const;
    qglviewer::Vec project(const qglviewer::Vec &chartPoint) const;
    qglviewer::Vec unproject(const qglviewer::Vec &scenePoint) const;
    qglviewer::Vec rotate(double north, double east, const qglviewer::Vec &direction) const;

private:
    double latitude_ = 0.0;
    double longitude_ = 0.0;
    double sinLatitude_ = 0.0;
    double cosLatitude_ = 1.0;
};

struct Mesh {
    QVector<QVector3D> directions;
    QVector<QVector<int>> faces;
};

Mesh build(int level);
QVector3D direction(double latitude, double longitude);

} // namespace FullereneGrid
