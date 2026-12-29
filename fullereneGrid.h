#pragma once

#include <QVector>
#include <QVector3D>

namespace FullereneGrid {

struct Mesh {
    QVector<QVector3D> directions;
    QVector<QVector<int>> faces;
};

Mesh build(int level);
QVector3D direction(double latitude, double longitude);

} // namespace FullereneGrid
