#include "globeImagery.h"
#include "terrainStreamer.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QNetworkReply>
#include <QPainter>
#include <QSaveFile>
#include <QtConcurrentRun>
#include <QtMath>
#include <algorithm>
#include <array>

namespace {
constexpr int tileSize = 256;
constexpr int patchSide = 6;
constexpr int maxRequests = 6;

struct PlanetMap {
    const char *body;
    const char *layer;
    const char *extension;
    int lastLevel;
};

constexpr std::array<PlanetMap, 3> maps{{
    {"Venus", "Venus_Magellan_C3-MDIR_Global_Mosaic_2025m", "png", 5},
    {"Mars", "Mars_Viking_MDIM21_ClrMosaic_global_232m", "jpg", 7},
    {"Moon", "LRO_WAC_Mosaic_Global_303ppd_v02", "jpg", 8}
}};

int columns(int body, int zoom)
{
    return (body == 0 ? 1 : 2) << zoom;
}

int wrapped(int x, int count)
{
    return (x % count + count) % count;
}
}

quint64 GlobeImagery::Tile::key() const
{
    return (quint64(body) << 40) | (quint64(zoom) << 32) | (quint64(x) << 16) | quint64(y);
}

GlobeImagery::GlobeImagery(TerrainStreamer *terrain, QObject *parent) : QObject(parent), terrain_(terrain)
{
    redraw_.setSingleShot(true);
    redraw_.setInterval(180);
    connect(&redraw_, &QTimer::timeout, this, &GlobeImagery::rebuildPatch);
}

void GlobeImagery::reset()
{
    ++generation_;
    window_ = {};
    queue_.clear();
    tiles_.clear();
    retryAfter_.clear();
    redraw_.stop();
    ready_ = 0;
    displayedZoom_ = -1;
    retryWindowAt_ = 0;
    for (auto *reply : network_.findChildren<QNetworkReply *>())
        reply->abort();
    patchReady({});
}

void GlobeImagery::updateView(int body, const QVector3D &eye, float relativeZoom)
{
    if (body == 0 && (!terrain_->imagery() || relativeZoom < 1.25f)) {
        if (window_.body != -1) {
            window_ = {};
            queue_.clear();
            ready_ = 0;
            displayedZoom_ = -1;
            patchReady({terrain_->imagery() ? body : -1, -1, {}, {}});
        }
        return;
    }

    const int minimum = body == 0 ? 3 : 0;
    const int maximum = body == 0 ? 9 : maps[body - 1].lastLevel;
    const int level = qBound(minimum, minimum + int(std::floor(std::log2(qMax(relativeZoom, 0.5f) * 2))), maximum);
    const int cols = columns(body, level), rows = 1 << level;
    const double u = 0.5 + std::atan2(eye.y(), eye.x()) / (2.0 * M_PI);
    const double latitude = std::asin(qBound(-1.0f, eye.z(), 1.0f));
    const double v = body == 0 ? 0.5 - std::asinh(std::tan(qBound(-1.4844, latitude, 1.4844))) / (2.0 * M_PI)
                               : 0.5 - latitude / M_PI;
    const int cx = int(std::floor(u * cols)), cy = qBound(0, int(v * rows), rows - 1);
    const int width = qMin(cols, patchSide), height = qMin(rows, patchSide);
    const QRect bounds(width == cols ? 0 : cx - width / 2, qBound(0, cy - height / 2, rows - height), width, height);
    const bool sameWindow = body == window_.body && level == window_.zoom && bounds == window_.tiles;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (sameWindow && (terrain_->isOffline() || now < retryWindowAt_ || loading()))
        return;

    retryWindowAt_ = now + 30000;
    if (body != window_.body)
        displayedZoom_ = -1;
    window_ = {body, level, bounds};
    if (!sameWindow)
        ready_ = 0;
    queue_.clear();
    QSet<quint64> queued;
    // First cover the visible area with parents, then replace them with finer tiles.
    for (int z = minimum; z <= level; ++z) {
        const int scale = 1 << (level - z);
        const int first = int(std::floor(double(bounds.left()) / scale));
        const int last = int(std::floor(double(bounds.right()) / scale));
        QList<QPoint> candidates;
        for (int y = bounds.top() / scale; y <= bounds.bottom() / scale; ++y) {
            for (int x = first; x <= last; ++x)
                candidates.append({x, y});
        }
        const QPoint focus(cx / scale, cy / scale);
        std::sort(candidates.begin(), candidates.end(), [focus](const QPoint &a, const QPoint &b) {
            return (a - focus).manhattanLength() < (b - focus).manhattanLength();
        });
        for (const auto &cell : candidates)
            enqueue({body, z, wrapped(cell.x(), columns(body, z)), cell.y()}, queued);
    }
    if (!sameWindow && !redraw_.isActive())
        redraw_.start();
    pump();
}

void GlobeImagery::enqueue(const Tile &tile, QSet<quint64> &queued)
{
    const quint64 key = tile.key();
    if (tiles_.contains(key) || queued.contains(key) || retryAfter_.value(key) > QDateTime::currentMSecsSinceEpoch())
        return;
    queue_.append(tile);
    queued.insert(key);
}

void GlobeImagery::pump()
{
    // A reply and a disk lookup occupy the same slot so zooming can't flood either queue.
    for (int i = 0; i < queue_.size() && active_ < maxRequests;) {
        const Tile tile = queue_[i];
        if (running_.contains(tile.key())) {
            ++i;
            continue;
        }
        queue_.removeAt(i);
        if (tiles_.contains(tile.key()) || retryAfter_.value(tile.key()) > QDateTime::currentMSecsSinceEpoch())
            continue;
        TerrainStreamer::OverviewTile source;
        if (tile.body == 0) {
            source = terrain_->overviewTile(tile.zoom, tile.x, tile.y, true);
        } else {
            const auto &map = maps[tile.body - 1];
            const QString coordinates = QStringLiteral("%1/%2/%3.%4").arg(tile.zoom).arg(tile.y).arg(tile.x)
                                                                         .arg(QLatin1String(map.extension));
            source.cachePath = QStringLiteral("%1/planets/%2/%3/%4")
                .arg(terrain_->cacheDir, QLatin1String(map.body), QLatin1String(map.layer), coordinates);
            source.read = [path = source.cachePath] { return QImage(path); };
            if (!terrain_->isOffline())
                source.url = QStringLiteral("https://trek.nasa.gov/tiles/%1/EQ/%2/1.0.0/default/default028mm/%3")
                             .arg(QLatin1String(map.body), QLatin1String(map.layer), coordinates);
        }
        const auto generation = generation_;
        ++active_;
        running_.insert(tile.key());
        using Images = TerrainStreamer::OverviewTile::Images;
        auto *worker = new QFutureWatcher<Images>(this);
        connect(worker, &QFutureWatcher<Images>::finished, this, [this, worker, tile, source, generation] {
            const auto images = worker->result();
            worker->deleteLater();
            if (generation != generation_ || !images.base.isNull() || source.url.isEmpty()) {
                finish(tile, images.composite(), generation == generation_);
                return;
            }
            QNetworkRequest request{QUrl(source.url)};
            request.setTransferTimeout(8000);
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            request.setRawHeader("User-Agent", "3DWorld fullerene globe");
            auto *reply = network_.get(request);
            connect(reply, &QNetworkReply::finished, this,
                    [this, reply, tile, generation, path = source.cachePath, roads = images.roads] {
                if (generation != generation_) {
                    reply->deleteLater();
                    finish(tile, {}, false);
                    return;
                }
                const QByteArray data = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
                reply->deleteLater();
                const QImage image = QImage::fromData(data);
                if (image.size() == QSize(tileSize, tileSize)) {
                    QDir().mkpath(QFileInfo(path).path());
                    QSaveFile file(path);
                    if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size())
                        file.commit();
                }
                finish(tile, Images{image.size() == QSize(tileSize, tileSize) ? image : QImage(), roads}.composite(), true);
            });
        });
        worker->setFuture(QtConcurrent::run([source] { return source.readImages(); }));
    }
}

void GlobeImagery::finish(const Tile &tile, const QImage &image, bool current)
{
    --active_;
    running_.remove(tile.key());
    if (current) {
        if (image.isNull()) {
            if (retryAfter_.size() >= 4096)
                retryAfter_.clear();
            retryAfter_.insert(tile.key(), QDateTime::currentMSecsSinceEpoch() + 30000);
        } else {
            tiles_.insert(tile.key(), new QImage(image));
        }
        if (!redraw_.isActive() && tile.body == window_.body)
            redraw_.start();
    }
    pump();
}

void GlobeImagery::rebuildPatch()
{
    const auto [body, level, bounds] = window_;
    if (body < 0)
        return;
    const int cols = columns(body, level), rows = 1 << level;
    QImage atlas(bounds.size() * tileSize, QImage::Format_ARGB32_Premultiplied);
    atlas.fill(Qt::transparent);
    QPainter painter(&atlas);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    ready_ = 0;
    int imageZoom = -1;
    for (int y = bounds.top(); y <= bounds.bottom(); ++y) {
        for (int x = bounds.left(); x <= bounds.right(); ++x) {
            const int column = wrapped(x, cols);
            const QRect cell((x - bounds.left()) * tileSize, (y - bounds.top()) * tileSize, tileSize, tileSize);
            // Compose the entire ancestry so partially covered local tiles keep their parent's imagery.
            for (int z = body == 0 ? 3 : 0; z <= level; ++z) {
                const int scale = 1 << (level - z);
                const auto *tile = tiles_.object(Tile{body, z, column / scale, y / scale}.key());
                if (!tile)
                    continue;
                imageZoom = qMax(imageZoom, z);
                const double w = double(tile->width()) / scale, h = double(tile->height()) / scale;
                painter.drawImage(cell, *tile, QRectF((column % scale) * w, (y % scale) * h, w, h));
                if (z == level)
                    ++ready_;
            }
        }
    }
    painter.end();
    displayedZoom_ = imageZoom;
    patchReady({body, imageZoom, imageZoom >= 0 ? atlas.convertToFormat(QImage::Format_RGBA8888) : QImage(),
                {float(bounds.x()) / cols, float(bounds.y()) / rows,
                 float(bounds.width()) / cols, float(bounds.height()) / rows}});
}
