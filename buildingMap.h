#ifndef BUILDINGMAP_H
#define BUILDINGMAP_H

#include <QPointF>
#include <QString>
#include <QVector>

struct BuildingFootprint
{
    QVector<QVector<QPointF>> rings;
    QVector<QPointF> roofTriangles;
    QPointF center;
    double height = 8.0;
};

class BuildingMap
{
public:
    bool load(const QString &path, QString &error);
    const QVector<BuildingFootprint> &footprints() const {return footprints_;}

private:
    QVector<BuildingFootprint> footprints_;
};

#endif
