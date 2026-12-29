#include "fullereneGrid.h"

#include <QtMath>
#include <algorithm>
#include <map>

namespace FullereneGrid {
namespace {

// The seed and face order are from fractal/fullerene-cpp at bf04cf4.
Mesh dodecahedron()
{
    const double phi = (1.0 + std::sqrt(5.0)) / 2.0;
    const double pole = phi * phi / 2.0;
    const double middle = (phi - 1.0) / 2.0;
    const auto point = [](double radius, double degrees, double z) {
        const double angle = qDegreesToRadians(degrees);
        return QVector3D(radius * std::cos(angle), radius * std::sin(angle), z).normalized();
    };

    Mesh mesh;
    for (double angle : {0.0, 72.0, 144.0, -144.0, -72.0})
        mesh.directions.append(point(1.0, angle, -pole));
    for (int k = 0; k < 10; ++k)
        mesh.directions.append(point(phi, 144.0 - 36.0 * k, k % 2 ? middle : -middle));
    for (double angle : {180.0, 108.0, 36.0, -36.0, -108.0})
        mesh.directions.append(point(1.0, angle, pole));
    mesh.faces = {{0, 1, 2, 3, 4},      {1, 0, 9, 8, 7},      {2, 1, 7, 6, 5},
                  {3, 2, 5, 14, 13},    {4, 3, 13, 12, 11},   {0, 4, 11, 10, 9},
                  {15, 16, 17, 18, 19}, {16, 15, 14, 5, 6},   {17, 16, 6, 7, 8},
                  {18, 17, 8, 9, 10},   {19, 18, 10, 11, 12}, {15, 19, 12, 13, 14}};
    return mesh;
}

Mesh chamfer(const Mesh &mesh)
{
    Mesh next;
    next.directions = mesh.directions;
    next.directions.reserve(4 * mesh.directions.size());
    next.faces.reserve(4 * mesh.faces.size());

    QVector<int> offsets;
    std::map<std::pair<int, int>, QVector<int>> edges;
    for (int i = 0; i < mesh.faces.size(); ++i) {
        const auto &face = mesh.faces[i];
        QVector3D center;
        for (int index : face)
            center += mesh.directions[index];
        center /= face.size();

        offsets.append(next.directions.size());
        QVector<int> reduced;
        for (int j = 0; j < face.size(); ++j) {
            const int a = face[j], b = face[(j + 1) % face.size()];
            edges[std::minmax(a, b)].append(i);
            reduced.append(next.directions.size());
            next.directions.append((mesh.directions[a] + center).normalized());
        }
        next.faces.append(std::move(reduced));
    }
    const auto copy = [&](int face, int vertex) {
        return offsets[face] + mesh.faces[face].indexOf(vertex);
    };
    for (const auto &[edge, faces] : edges) {
        const auto &[a, b] = edge;
        const int first = faces[0], second = faces[1];
        next.faces.append({a, copy(first, a), copy(first, b), b, copy(second, b), copy(second, a)});
    }
    return next;
}

} // namespace

Mesh build(int level)
{
    Mesh mesh = dodecahedron();
    for (int i = 0; i < level; ++i)
        mesh = chamfer(mesh);
    return mesh;
}

QVector3D direction(double latitude, double longitude)
{
    const double lat = qDegreesToRadians(latitude);
    const double lon = qDegreesToRadians(longitude);
    return QVector3D(std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat));
}

} // namespace FullereneGrid
