#include "visualvartiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QtMath>
#include <cmath>

namespace {
constexpr int imageSize = 256;
constexpr int maxParentLevels = 8;
constexpr double eccentricity = 0.08181919084262149;
}

VisualVarTiles::VisualVarTiles(const QString &settingsFile)
{
    QFile file(settingsFile);
    if (settingsFile.isEmpty() || !file.open(QIODevice::ReadOnly))
        return;
    const auto settings = QJsonDocument::fromJson(file.readAll()).object();
    const auto folder = settings.value(QStringLiteral("folders")).toObject().value(QStringLiteral("maps")).toString();
    if (folder.isEmpty())
        return;
    // VisualVar resolves relative folders against its directory, which contains xml/visualvar.json.
    QDir baseDirectory = QFileInfo(settingsFile).absoluteDir();
    if (baseDirectory.dirName() == QStringLiteral("xml"))
        baseDirectory.cdUp();
    directory_ = baseDirectory.absoluteFilePath(folder);
    const auto map = settings.value(QStringLiteral("map")).toObject();
    static const QHash<QString, Source> maps = {
        {QStringLiteral("google_sat_ea"), {"vesat", "jpg", false}},
        {QStringLiteral("google_sat"), {"sat", "jpg", false}},
        {QStringLiteral("google_map"), {"map", "png", false}},
        {QStringLiteral("google_land"), {"land", "jpg", false}},
        {QStringLiteral("bing_sat"), {"vesatbird_N", "jpg", false}},
        {QStringLiteral("nokia_map"), {"ovi_com_map", "png", false}},
        {QStringLiteral("nokia_hyb"), {"ovi_com_Hyb", "jpg", false}},
        {QStringLiteral("yand_sat"), {"yasat", "jpg", true}},
        {QStringLiteral("yand_map"), {"yamapng", "png", true}},
    };
    base_ = maps.value(map.value(QStringLiteral("type")).toString(QStringLiteral("google_sat_ea")));
    const auto layer = map.value(QStringLiteral("layer")).toString();
    if (layer == QStringLiteral("google_hyb"))
        overlay_ = {"both", "png", false};
    else if (layer == QStringLiteral("yand_hyb"))
        overlay_ = {"yahyb", "png", true};
}

QImage VisualVarTiles::readSasTile(const Source &source, int zoom, int x, int y) const
{
    const auto path = [&](int level, int tileX, int tileY) {
        // SAS.Planet names zoom 0 (one world tile) z1, whereas XYZ calls it z0.
        return QStringLiteral("%1/%2/z%3/%4/x%5/%6/y%7.%8")
                .arg(directory_, QLatin1String(source.folder)).arg(level + 1)
                .arg(tileX / 1024).arg(tileX).arg(tileY / 1024).arg(tileY)
                .arg(QLatin1String(source.extension));
    };
    for (int depth = 0; depth <= qMin(zoom, maxParentLevels); ++depth) {
        const QImage tile(path(zoom - depth, x >> depth, y >> depth));
        if (tile.isNull())
            continue;
        const int crop = tile.width() >> depth;
        if (crop < 1 || tile.width() != tile.height())
            continue;
        if (depth == 0 && tile.size() == QSize(imageSize, imageSize))
            return tile;
        const int mask = (1 << depth) - 1;
        return tile.copy((x & mask) * crop, (y & mask) * crop, crop, crop)
                   .scaled(imageSize, imageSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    // A field cache may only contain more detailed imagery. Assemble the covered area.
    QImage result;
    for (int depth = 1; depth <= 3; ++depth) {
        const auto levelPath = QStringLiteral("%1/%2/z%3").arg(directory_, QLatin1String(source.folder)).arg(zoom + depth + 1);
        if (!QFileInfo(levelPath).isDir())
            continue;
        const int scale = 1 << depth;
        const int size = imageSize / scale;
        for (int row = 0; row < scale; ++row) {
            for (int column = 0; column < scale; ++column) {
                const QImage tile(path(zoom + depth, x * scale + column, y * scale + row));
                if (tile.isNull())
                    continue;
                if (result.isNull()) {
                    result = QImage(imageSize, imageSize, QImage::Format_ARGB32_Premultiplied);
                    result.fill(Qt::transparent);
                }
                QPainter painter(&result);
                painter.setRenderHint(QPainter::SmoothPixmapTransform);
                painter.drawImage(QRect(column * size, row * size, size, size), tile);
            }
        }
    }
    return result;
}

QImage VisualVarTiles::readSource(const Source &source, int zoom, int x, int y) const
{
    if (!source.ellipsoidal)
        return readSasTile(source, zoom, x, y);

    // Convert each Mercator row to Yandex's ellipsoidal grid as in VisualVar.
    const int tiles = 1 << zoom;
    const double world = double(imageSize) * tiles;
    double rows[imageSize];
    for (int row = 0; row < imageSize; ++row) {
        const double latitude = std::atan(std::sinh(M_PI * (1.0 - 2.0 * (y * imageSize + row + 0.5) / world)));
        const double eSin = eccentricity * std::sin(latitude);
        const double northing = std::asinh(std::tan(latitude)) - eccentricity * std::atanh(eSin);
        rows[row] = (0.5 - northing / (2.0 * M_PI)) * world - 0.5;
    }
    const int first = qBound(0, int(std::floor(rows[0])) / imageSize, tiles - 1);
    const int last = qBound(0, int(std::ceil(rows[imageSize - 1])) / imageSize, tiles - 1);
    QImage strip(imageSize, (last - first + 1) * imageSize, QImage::Format_ARGB32_Premultiplied);
    strip.fill(Qt::transparent);
    QPainter merge(&strip);
    bool found = false;
    for (int tileY = first; tileY <= last; ++tileY) {
        const auto tile = readSasTile(source, zoom, x, tileY);
        if (!tile.isNull()) {
            merge.drawImage(0, (tileY - first) * imageSize, tile);
            found = true;
        }
    }
    merge.end();
    if (!found)
        return {};

    QImage image(imageSize, imageSize, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (int row = 0; row < imageSize; ++row) {
        const double sourceY = qBound(0.0, rows[row] - first * imageSize, double(strip.height() - 1));
        painter.drawImage(QRectF(0, row, imageSize, 1), strip, QRectF(0, sourceY, imageSize, 1));
    }
    return image;
}

QImage VisualVarTiles::load(int zoom, int x, int y) const
{
    if (!isConfigured())
        return {};
    QImage image = readSource(base_, zoom, x, y);
    if (!image.isNull() && overlay_.folder) {
        const QImage overlay = readSource(overlay_, zoom, x, y);
        if (!overlay.isNull()) {
            image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            QPainter painter(&image);
            painter.drawImage(0, 0, overlay);
        }
    }
    return image;
}
