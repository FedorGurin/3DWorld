#include "visualvartiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QVector>
#include <QtMath>
#include <cmath>

namespace {
constexpr int imageSize = 256;
constexpr int detailSize = 1024;
constexpr int maxParentLevels = 8;
constexpr double eccentricity = 0.08181919084262149;
}

const QList<VisualVarTiles::Source> &VisualVarTiles::sources()
{
    static const QList<Source> maps = {
        {"vesat", "jpg", false, "google_sat_ea", "Google Earth"},
        {"sat", "jpg", false, "google_sat", "Google Satellite"},
        {"yasat", "jpg", true, "yand_sat", "Яндекс Спутник"},
        {"vesatbird_N", "jpg", false, "bing_sat", "Bing Satellite"},
        {"map", "png", false, "google_map", "Google Maps"},
        {"land", "jpg", false, "google_land", "Google Terrain"},
        {"yamapng", "png", true, "yand_map", "Яндекс Карты"},
        {"ovi_com_map", "png", false, "nokia_map", "HERE Maps"},
        {"ovi_com_Hyb", "jpg", false, "nokia_hyb", "HERE Hybrid"},
    };
    return maps;
}

QStringList VisualVarTiles::cacheLayers(const QString &directory)
{
    QStringList layers;
    if (directory.isEmpty())
        return layers;
    const QDir cache(directory);
    for (const auto &source : sources()) {
        const QString folder = QString::fromLatin1(source.folder);
        const QDir layer = cache.dirName() == folder ? cache : QDir(cache.filePath(folder));
        if (!layer.entryList({QStringLiteral("z[0-9]*")}, QDir::Dirs | QDir::Readable).isEmpty()) {
            if (cache.dirName() == folder)
                return {folder};
            layers.append(folder);
        }
    }
    return layers;
}

QString VisualVarTiles::layerName(const QString &layer)
{
    for (const auto &source : sources())
        if (layer == QLatin1String(source.folder))
            return QString::fromUtf8(source.name);
    return layer;
}

VisualVarTiles::VisualVarTiles(const QString &settingsFile, const QString &sasCache, const QString &sasLayer)
{
    QFile file(settingsFile);
    if (!settingsFile.isEmpty() && file.open(QIODevice::ReadOnly)) {
        const auto settings = QJsonDocument::fromJson(file.readAll()).object();
        const auto folder = settings.value(QStringLiteral("folders")).toObject().value(QStringLiteral("maps")).toString();
        if (!folder.isEmpty()) {
            // VisualVar resolves relative folders against its directory, which contains xml/visualvar.json.
            QDir baseDirectory = QFileInfo(settingsFile).absoluteDir();
            if (baseDirectory.dirName() == QStringLiteral("xml"))
                baseDirectory.cdUp();
            directory_ = baseDirectory.absoluteFilePath(folder);
        }
        const auto map = settings.value(QStringLiteral("map")).toObject();
        const auto type = map.value(QStringLiteral("type")).toString(QStringLiteral("google_sat_ea"));
        for (const auto &source : sources())
            if (type == QLatin1String(source.type))
                base_ = source;
        const auto layer = map.value(QStringLiteral("layer")).toString();
        if (layer == QStringLiteral("google_hyb"))
            overlay_ = {"both", "png", false};
        else if (layer == QStringLiteral("yand_hyb"))
            overlay_ = {"yahyb", "png", true};
    }

    const auto layers = cacheLayers(sasCache);
    if (layers.isEmpty())
        return;
    const auto previous = layer();
    const auto selected = layers.contains(sasLayer) ? sasLayer : layers.contains(previous) ? previous : layers.first();
    const QDir cache(sasCache);
    directory_ = cache.dirName() == selected ? QFileInfo(cache.absolutePath()).absolutePath() : cache.absolutePath();
    for (const auto &source : sources())
        if (selected == QLatin1String(source.folder))
            base_ = source;
    if (previous != selected)
        overlay_ = {};
    directCache_ = true;
}

QString VisualVarTiles::levelPath(const Source &source, int zoom) const
{
    // SAS.Planet names the one-tile world z1, whereas XYZ calls it z0.
    return QStringLiteral("%1/%2/z%3").arg(directory_, QLatin1String(source.folder)).arg(zoom + 1);
}

QImage VisualVarTiles::readTileFile(const Source &source, int zoom, int x, int y) const
{
    const auto stem = QStringLiteral("%1/%2/x%3/%4/y%5.")
        .arg(levelPath(source, zoom)).arg(x / 1024).arg(x).arg(y / 1024).arg(y);
    const auto extension = QLatin1String(source.extension);
    QImage image(stem + extension);
    if (directCache_ && image.isNull()) {
        for (const auto *candidate : {"jpg", "png", "jpeg", "webp"}) {
            if (QLatin1String(candidate) != extension && image.load(stem + QLatin1String(candidate)))
                break;
        }
    }
    return image;
}

QImage VisualVarTiles::readSasTile(const Source &source, int zoom, int x, int y) const
{
    for (int depth = 0; depth <= qMin(zoom, maxParentLevels); ++depth) {
        const auto tile = readTileFile(source, zoom - depth, x >> depth, y >> depth);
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
        if (!QFileInfo(levelPath(source, zoom + depth)).isDir())
            continue;
        const int scale = 1 << depth;
        const int size = imageSize / scale;
        for (int row = 0; row < scale; ++row) {
            for (int column = 0; column < scale; ++column) {
                const auto tile = readTileFile(source, zoom + depth, x * scale + column, y * scale + row);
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

QImage VisualVarTiles::readDetailTile(const Source &source, int zoom, int x, int y) const
{
    QImage image;
    QPainter painter;
    // Paint fine tiles over the available coarse coverage. Missing cells stay transparent.
    for (int depth = 0; depth <= 4; ++depth) {
        const QDir level(levelPath(source, zoom + depth));
        if (!level.exists())
            continue;
        const int count = 1 << depth;
        const int size = detailSize / count;
        for (int column = 0; column < count; ++column) {
            const int tileX = x * count + column;
            if (!QFileInfo(level.filePath(QStringLiteral("%1/x%2").arg(tileX / 1024).arg(tileX))).isDir())
                continue;
            for (int row = 0; row < count; ++row) {
                const auto tile = readTileFile(source, zoom + depth, tileX, y * count + row);
                if (tile.isNull())
                    continue;
                if (!painter.isActive()) {
                    image = QImage(detailSize, detailSize, QImage::Format_ARGB32_Premultiplied);
                    image.fill(Qt::transparent);
                    painter.begin(&image);
                    painter.setRenderHint(QPainter::SmoothPixmapTransform);
                }
                painter.drawImage(QRect(column * size, row * size, size, size), tile);
            }
        }
    }
    if (painter.isActive())
        painter.end();
    return image;
}

QImage VisualVarTiles::readSource(const Source &source, int zoom, int x, int y, bool detail) const
{
    const auto read = [&](int row) { return detail ? readDetailTile(source, zoom, x, row)
                                                  : readSasTile(source, zoom, x, row); };
    if (!source.ellipsoidal)
        return read(y);

    // Convert each Mercator row to Yandex's ellipsoidal grid as in VisualVar.
    const int tiles = 1 << zoom;
    const int size = detail ? detailSize : imageSize;
    const double world = double(size) * tiles;
    QVector<double> rows(size);
    for (int row = 0; row < size; ++row) {
        const double latitude = std::atan(std::sinh(M_PI * (1.0 - 2.0 * (y * size + row + 0.5) / world)));
        const double eSin = eccentricity * std::sin(latitude);
        const double northing = std::asinh(std::tan(latitude)) - eccentricity * std::atanh(eSin);
        rows[row] = (0.5 - northing / (2.0 * M_PI)) * world - 0.5;
    }
    const int first = qBound(0, int(std::floor(rows.first())) / size, tiles - 1);
    const int last = qBound(0, int(std::ceil(rows.last())) / size, tiles - 1);
    QImage strip(size, (last - first + 1) * size, QImage::Format_ARGB32_Premultiplied);
    strip.fill(Qt::transparent);
    QPainter merge(&strip);
    bool found = false;
    for (int tileY = first; tileY <= last; ++tileY) {
        const auto tile = read(tileY);
        if (!tile.isNull()) {
            merge.drawImage(0, (tileY - first) * size, tile);
            found = true;
        }
    }
    merge.end();
    if (!found)
        return {};

    QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    painter.setCompositionMode(QPainter::CompositionMode_Source);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    for (int row = 0; row < size; ++row) {
        const double sourceY = qBound(0.0, rows[row] - first * size, double(strip.height() - 1));
        painter.drawImage(QRectF(0, row, size, 1), strip, QRectF(0, sourceY, size, 1));
    }
    return image;
}

QImage VisualVarTiles::load(int zoom, int x, int y) const
{
    return load(zoom, x, y, false);
}

QImage VisualVarTiles::loadDetail(int zoom, int x, int y) const
{
    return directCache_ ? load(zoom, x, y, true) : QImage();
}

QImage VisualVarTiles::load(int zoom, int x, int y, bool detail) const
{
    if (!isConfigured())
        return {};
    QImage image = readSource(base_, zoom, x, y, detail);
    if (!image.isNull() && overlay_.folder) {
        const auto overlay = readSource(overlay_, zoom, x, y, detail);
        if (!overlay.isNull()) {
            image = image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
            QPainter painter(&image);
            painter.drawImage(0, 0, overlay);
        }
    }
    return image;
}
