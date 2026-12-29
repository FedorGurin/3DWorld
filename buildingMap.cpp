#include "buildingMap.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QRegularExpression>
#include <QtGui/qopengl.h>

#ifdef Q_OS_MACOS
#include <OpenGL/glu.h>
#else
#include <GL/glu.h>
#endif

#ifndef GLAPIENTRY
#define GLAPIENTRY APIENTRY
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <list>
#include <memory>

namespace {

struct Tessellation {
    std::list<std::array<GLdouble, 3>> points;
    QVector<QPointF> triangles;
    bool failed = false;
};

void GLAPIENTRY edgeFlag(GLboolean) {}

void GLAPIENTRY addVertex(void *vertex, void *context)
{
    const auto *coords = static_cast<const GLdouble *>(vertex);
    static_cast<Tessellation *>(context)->triangles.append(QPointF(coords[0], coords[1]));
}

void GLAPIENTRY combineVertex(GLdouble coords[3], void *[4], GLfloat[4], void **result, void *context)
{
    auto &points = static_cast<Tessellation *>(context)->points;
    points.push_back({coords[0], coords[1], coords[2]});
    *result = points.back().data();
}

void GLAPIENTRY tessellationFailed(GLenum, void *context)
{
    static_cast<Tessellation *>(context)->failed = true;
}

QVector<QPointF> tessellate(const QVector<QVector<QPointF>> &rings)
{
    std::unique_ptr<GLUtesselator, decltype(&gluDeleteTess)> tess(gluNewTess(), gluDeleteTess);
    if (!tess)
        return {};
    Tessellation result;
    // Регистрация edgeFlag заставляет GLU выдавать отдельные треугольники.
    using TessCallback = void (GLAPIENTRY *)();
    gluTessCallback(tess.get(), GLU_TESS_EDGE_FLAG, reinterpret_cast<TessCallback>(edgeFlag));
    gluTessCallback(tess.get(), GLU_TESS_VERTEX_DATA, reinterpret_cast<TessCallback>(addVertex));
    gluTessCallback(tess.get(), GLU_TESS_COMBINE_DATA, reinterpret_cast<TessCallback>(combineVertex));
    gluTessCallback(tess.get(), GLU_TESS_ERROR_DATA, reinterpret_cast<TessCallback>(tessellationFailed));
    gluTessNormal(tess.get(), 0.0, 0.0, 1.0);
    gluTessBeginPolygon(tess.get(), &result);
    for (const auto &ring : rings) {
        gluTessBeginContour(tess.get());
        for (const QPointF &point : ring) {
            result.points.push_back({point.x(), point.y(), 0.0});
            GLdouble *coords = result.points.back().data();
            gluTessVertex(tess.get(), coords, coords);
        }
        gluTessEndContour(tess.get());
    }
    gluTessEndPolygon(tess.get());
    return result.failed ? QVector<QPointF>() : result.triangles;
}

double dimension(const QJsonValue &value)
{
    if (value.isDouble())
        return value.toDouble();
    static const QRegularExpression number(QStringLiteral(R"(^\s*(\d+(?:[.,]\d+)?)\s*(m|ft)?\s*$)"));
    const auto match = number.match(value.toString());
    if (!match.hasMatch())
        return 0.0;
    const double amount = match.captured(1).replace(',', '.').toDouble();
    return match.captured(2) == QStringLiteral("ft") ? amount * 0.3048 : amount;
}

BuildingFootprint readPolygon(const QJsonArray &coordinates)
{
    BuildingFootprint building;
    for (const auto &part : coordinates) {
        QVector<QPointF> ring;
        for (const auto &vertex : part.toArray()) {
            const QJsonArray xy = vertex.toArray();
            if (xy.size() < 2 || !xy[0].isDouble() || !xy[1].isDouble())
                return {};
            const QPointF point(xy[0].toDouble(), xy[1].toDouble());
            if (qAbs(point.x()) > 180.0 || qAbs(point.y()) > 90.0)
                return {};
            if (ring.isEmpty() || ring.constLast() != point)
                ring.append(point);
        }
        if (ring.size() > 1 && ring.constFirst() == ring.constLast())
            ring.removeLast();
        if (ring.size() < 3) {
            if (building.rings.isEmpty())
                return {};
            continue;
        }

        double area = 0.0;
        const QPointF origin = ring.constFirst();
        for (int i = 0; i < ring.size(); ++i) {
            const QPointF a = ring.at(i) - origin;
            const QPointF b = ring.at((i + 1) % ring.size()) - origin;
            area += a.x() * b.y() - a.y() * b.x();
        }
        if (qAbs(area) <= 1e-15) {
            if (building.rings.isEmpty())
                return {};
            continue;
        }
        if ((area > 0.0) != building.rings.isEmpty())
            std::reverse(ring.begin(), ring.end());
        building.rings.append(ring);
    }
    if (building.rings.isEmpty())
        return {};
    for (const QPointF &point : building.rings.constFirst())
        building.center += point;
    building.center /= building.rings.constFirst().size();
    building.roofTriangles = tessellate(building.rings);
    return building;
}

}

bool BuildingMap::load(const QString &path, QString &error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = file.errorString();
        return false;
    }
    QJsonParseError parseError{};
    const QJsonObject root = QJsonDocument::fromJson(file.readAll(), &parseError).object();
    if (parseError.error != QJsonParseError::NoError) {
        error = parseError.errorString();
        return false;
    }
    const QString type = root.value(QStringLiteral("type")).toString();
    const QJsonArray features = type == QStringLiteral("Feature") ? QJsonArray{root} :
        root.value(QStringLiteral("features")).toArray();
    QVector<BuildingFootprint> parsed;
    for (const auto &value : features) {
        const QJsonObject feature = value.toObject();
        QJsonObject tags = feature.value(QStringLiteral("properties")).toObject();
        const QJsonObject nested = tags.value(QStringLiteral("tags")).toObject();
        for (auto it = nested.begin(); it != nested.end(); ++it)
            tags.insert(it.key(), it.value());
        const QString kind = tags.value(QStringLiteral("building")).toString();
        if (kind.isEmpty() || kind == QStringLiteral("no"))
            continue;
        const double metres = dimension(tags.value(QStringLiteral("height")));
        const double levels = dimension(tags.value(QStringLiteral("building:levels")));
        const double height = metres > 0.0 ? metres : (levels > 0.0 ? 3.0 * levels : 8.0);
        const QJsonObject geometry = feature.value(QStringLiteral("geometry")).toObject();
        const QString geometryType = geometry.value(QStringLiteral("type")).toString();
        const QJsonArray coordinates = geometry.value(QStringLiteral("coordinates")).toArray();
        const QJsonArray polygons = geometryType == QStringLiteral("Polygon") ? QJsonArray{coordinates} :
            geometryType == QStringLiteral("MultiPolygon") ? coordinates : QJsonArray();
        for (const auto &polygon : polygons) {
            BuildingFootprint building = readPolygon(polygon.toArray());
            if (!building.rings.isEmpty() && !building.roofTriangles.isEmpty()) {
                building.height = height;
                parsed.append(std::move(building));
            }
        }
    }
    if (parsed.isEmpty()) {
        error = QObject::tr("В GeoJSON нет контуров зданий с тегом building.");
        return false;
    }
    footprints_ = std::move(parsed);
    return true;
}
