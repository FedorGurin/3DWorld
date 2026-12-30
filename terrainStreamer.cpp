#include "terrainStreamer.h"
#include "terrainColor.h"

#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QSaveFile>
#include <QStandardPaths>
#include <QVector3D>
#include <math.h>
#include <algorithm>
#include <cmath>
#include <utility>

#ifndef GL_GENERATE_MIPMAP
#define GL_GENERATE_MIPMAP 0x8191
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

//! радиус Земли, м
static const double EARTH_R = FullereneGrid::earthRadius;
//! размер тайла, пиксели
static const int TILE_PX = 256;
//! одновременных запросов
static const int MAX_IN_FLIGHT = 8;
//! операций с OpenGL (компиляция блока, загрузка текстуры) за один кадр
static const int MAX_COMPILE_PER_FRAME = 6;
//! глубина "юбки" по краям блока, закрывающей щели между тайлами, м
static const float SKIRT_DEPTH = 300.0f;
//! разница уровней детализации ближнего и дальнего слоев (4x4 тайла в одном)
static const int LEVEL_ZOOM_STEP = 2;
static const int MAX_PARENT_LEVELS = 4;
// Keep native XYZ z18 pixels around the flight at a bounded memory cost.
static constexpr int SAS_DETAIL_ZOOM = 16;
static constexpr int DETAIL_WORKERS = 2;
static constexpr int RETAINED_DETAIL_TILES = 9;
static constexpr int DETAIL_TILE_LIMIT = 28;

static double tileToLon(double tx, int z)
{
    return tx / double(1 << z) * 360.0 - 180.0;
}
static double tileToLat(double ty, int z)
{
    const double n = M_PI * (1.0 - 2.0 * ty / double(1 << z));
    return atan(sinh(n)) * 180.0 / M_PI;
}
static double lonToTile(double lon, int z)
{
    return (lon + 180.0) / 360.0 * (1 << z);
}
static double latToTile(double lat, int z)
{
    const double r = lat * M_PI / 180.0;
    return (1.0 - log(tan(r) + 1.0 / cos(r)) / M_PI) / 2.0 * (1 << z);
}

QPointF TerrainStreamer::elevationTilePosition(double latitude, double longitude, int zoom)
{
    const double size = 1 << zoom;
    const double last = std::nextafter(size, 0.0);
    return {qBound(0.0, lonToTile(longitude == 180.0 ? -180.0 : longitude, zoom), last),
            qBound(0.0, latToTile(latitude, zoom), last)};
}

TerrainStreamer::TerrainStreamer(QObject *parent) : QObject(parent)
{
    urlTemplate = "https://s3.amazonaws.com/elevation-tiles-prod/terrarium/{z}/{x}/{y}.png";
    // Sentinel-2 cloudless 2016 (EOX IT Services GmbH, лицензия CC BY 4.0);
    // другой источник можно задать переменной окружения TERRAIN_IMAGERY_URL
    imageryUrl = "https://tiles.maps.eox.at/wmts/1.0.0/s2cloudless_3857/default/g/{z}/{y}/{x}.jpg";
    imageryAttribution = "Sentinel-2 cloudless - https://s2maps.eu by EOX IT Services GmbH "
                         "(Contains modified Copernicus Sentinel data 2016 & 2017)";
    const QByteArray envUrl = qgetenv("TERRAIN_IMAGERY_URL");
    if(envUrl.isEmpty() == false)
    {
        imageryUrl = QString::fromUtf8(envUrl);
        imageryAttribution = QString::fromUtf8(qgetenv("TERRAIN_IMAGERY_ATTRIBUTION"));
    }
    cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + "/terrain";
    manager  = new QNetworkAccessManager(this);
    connect(manager, SIGNAL(finished(QNetworkReply*)), this, SLOT(replyFinished(QNetworkReply*)));
    inFlight = 0;
    lat0 = 43.35;
    lon0 = 42.44;
    projection.setOrigin(lat0, lon0);
    imageryEnabled = true;

    // ближний слой: ~14 км на тайл в средних широтах, 9x9 тайлов;
    // дальний слой: в 4 раза крупнее, 7x7 тайлов (около +-200 км)
    TLevel nearLevel;
    nearLevel.zoom   = 11;
    nearLevel.radius = 4;
    nearLevel.step   = 4;
    nearLevel.blocks = 1;
    nearLevel.centerX = nearLevel.centerY = -1;
    TLevel farLevel = nearLevel;
    farLevel.zoom   = nearLevel.zoom - LEVEL_ZOOM_STEP;
    farLevel.radius = 3;
    farLevel.step   = 4;
    farLevel.blocks = 1 << LEVEL_ZOOM_STEP;
    levels << nearLevel << farLevel;
}

TerrainStreamer::~TerrainStreamer()
{
}

void TerrainStreamer::setOrigin(double lat, double lon)
{
    if(fabs(lat - lat0) < 1e-9 && fabs(lon - lon0) < 1e-9)
        return;
    lat0 = qBound(-84.0, lat, 84.0);
    lon0 = lon;
    projection.setOrigin(lat0, lon0);
    // координаты всех тайлов зависят от начала координат
    clear();
}

void TerrainStreamer::setMapPlacement(double rotationDegrees, double north, double east)
{
    const double angle = rotationDegrees * M_PI / 180.0;
    if (mapAngle == angle && mapNorth == north && mapEast == east)
        return;
    mapAngle = angle;
    mapNorth = north;
    mapEast = east;
    for (auto &level : levels)
        for (auto &tile : level.tiles)
            releaseGeometry(tile);
}

void TerrainStreamer::setImagery(bool value)
{
    if(imageryEnabled == value)
        return;
    imageryEnabled = value;
    // при включении запрашиваем снимки для уже загруженных тайлов
    if(value)
    {
        for(int l = 0; l < levels.size(); l++)
            levels[l].centerX = levels[l].centerY = -1;
        detailX = detailY = -1;
        pumpRasterDetail();
    }
}

void TerrainStreamer::setLocalTiles(const VisualVarTiles &source, bool offline, const QString &directory)
{
    visualVarTiles = source;
    offlineTiles = offline;
    elevationDirectory = directory;
    clear();
}

QString TerrainStreamer::imagerySource() const
{
    QStringList sources;
    if (visualVarTiles.isConfigured()) {
        sources << (visualVarTiles.usesSasCache()
            ? tr("SAS.Planet · %1").arg(VisualVarTiles::layerName(visualVarTiles.layer()))
            : tr("Локальные тайлы VisualVar / SAS.Planet"));
    }
    if (visualVarTiles.hasRoads())
        sources << tr("Дороги SAS.Planet · %1").arg(VisualVarTiles::layerName(visualVarTiles.roadLayer()));
    if (!imageryAttribution.isEmpty() && (!offlineTiles || !visualVarTiles.isConfigured()))
        sources << imageryAttribution;
    return sources.join(QStringLiteral(" · "));
}

QImage TerrainStreamer::OverviewTile::Images::composite() const
{
    if (base.isNull())
        return roads;
    if (roads.isNull())
        return base;
    QImage combined = base.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&combined);
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(combined.rect(), roads);
    painter.end();
    return combined;
}

TerrainStreamer::OverviewTile::Images TerrainStreamer::OverviewTile::readImages() const
{
    return {read ? read() : QImage(), readRoads ? readRoads() : QImage()};
}

TerrainStreamer::OverviewTile TerrainStreamer::overviewTile(int zoom, int x, int y, bool satellite) const
{
    if (satellite && !imageryEnabled)
        return {};
    OverviewTile tile;
    tile.cachePath = satellite ? imagePath(zoom, x, y) : tilePath(zoom, x, y);
    const QSize tileSize(TILE_PX, TILE_PX);
    tile.read = [source = visualVarTiles, directory = elevationDirectory, path = tile.cachePath,
                 zoom, x, y, satellite, tileSize] {
        if (satellite) {
            const QImage local = source.load(zoom, x, y);
            return local.isNull() ? QImage(path) : local;
        }
        if (!directory.isEmpty()) {
            const QImage local(QStringLiteral("%1/%2/%3/%4.png").arg(directory).arg(zoom).arg(x).arg(y));
            if (local.size() == tileSize)
                return local;
        }
        const QImage cached(path);
        return cached.size() == tileSize ? cached : QImage();
    };
    if (satellite && visualVarTiles.hasRoads())
        tile.readRoads = [source = visualVarTiles, zoom, x, y] { return source.loadRoads(zoom, x, y); };
    if (!offlineTiles)
        tile.url = makeUrl(satellite ? imageryUrl : urlTemplate, zoom, x, y);
    return tile;
}

void TerrainStreamer::releaseGeometry(TTile &tile)
{
    tile.geometryVersion = ++nextTileSerial;
    for(GLuint list : tile.listColor)
        if(list != 0) deadLists.append(list);
    for(GLuint list : tile.listTex)
        if(list != 0) deadLists.append(list);
    tile.listColor.clear();
    tile.listTex.clear();
}

void TerrainStreamer::releaseTile(TTile &tile)
{
    releaseGeometry(tile);
    if(tile.texture != 0)
        deadTextures.append(tile.texture);
    tile.texture = 0;
}

void TerrainStreamer::clear()
{
    for(int l = 0; l < levels.size(); l++)
    {
        for(auto it = levels[l].tiles.begin(); it != levels[l].tiles.end(); ++it)
            releaseTile(*it);
        levels[l].tiles.clear();
        levels[l].centerX = levels[l].centerY = -1;
    }
    heightQueue.clear();
    imageQueue.clear();
    for (const auto &detail : std::as_const(rasterDetails))
        releaseRasterDetail(detail);
    rasterDetails.clear();
    detailQueue.clear();
    detailX = detailY = detailZoom = -1;
    detailRadius = 1;
    lastStatus.clear();
    heightError.clear();
    for (QNetworkReply *reply : manager->findChildren<QNetworkReply *>()) {
        if (reply->isRunning())
            reply->abort();
    }
}

QString TerrainStreamer::tilePath(int zoom, int x, int y) const
{
    return QString("%1/%2/%3/%4.png").arg(cacheDir).arg(zoom).arg(x).arg(y);
}

QImage TerrainStreamer::localElevation(int zoom, int x, int y) const
{
    const QSize tileSize(TILE_PX, TILE_PX);
    if (!elevationDirectory.isEmpty()) {
        const QImage local(QString("%1/%2/%3/%4.png").arg(elevationDirectory).arg(zoom).arg(x).arg(y));
        if (local.size() == tileSize)
            return local;
    }
    const QImage cached(tilePath(zoom, x, y));
    return cached.size() == tileSize ? cached : QImage();
}

void TerrainStreamer::useCachedParent(TTile &tile, int zoom)
{
    for (int depth = 1; depth <= qMin(zoom, MAX_PARENT_LEVELS); ++depth) {
        const int parentZoom = zoom - depth;
        if (parentZoom <= tile.elevationZoom)
            break;
        const QImage image = localElevation(parentZoom, tile.x >> depth, tile.y >> depth);
        if (!image.isNull()) {
            buildTile(tile, image, parentZoom);
            return;
        }
    }
}

void TerrainStreamer::useElevation(TTile &tile, const QImage &image, int zoom)
{
    buildTile(tile, image, zoom);
    tile.state = 2;
    if (tile.level == 0)
        return;

    // Подробный растр остаётся на месте, когда под ним появляется дальний рельеф.
    auto &nearTiles = levels[0].tiles;
    const int blocks = levels[tile.level].blocks;
    for (int row = 0; row < blocks; ++row) {
        for (int col = 0; col < blocks; ++col) {
            auto child = nearTiles.find(key(tile.x * blocks + col, tile.y * blocks + row));
            if (child != nearTiles.end() && child->elevationZoom < zoom)
                buildTile(*child, image, zoom);
        }
    }
}

QString TerrainStreamer::imagePath(int zoom, int x, int y) const
{
    // кэш снимков разделен по источнику
    const QString src = QString::number(qHash(imageryUrl), 16);
    return QString("%1/imagery_%2/%3/%4/%5.img").arg(cacheDir, src).arg(zoom).arg(x).arg(y);
}

QString TerrainStreamer::makeUrl(const QString &tmpl, int zoom, int x, int y) const
{
    QString url = tmpl;
    url.replace("{z}", QString::number(zoom));
    url.replace("{x}", QString::number(x));
    url.replace("{y}", QString::number(y));
    return url;
}

int TerrainStreamer::tileZoom() const
{
    const int heightZoom = levels[0].zoom;
    return imageryEnabled ? qMax(detailZoom, heightZoom + 1) : heightZoom;
}

int TerrainStreamer::displayedTileZoom() const
{
    if (imageryEnabled) {
        const qint64 detailKey = (qint64(qMax(0, detailZoom)) << 40) |
                                 (qint64(qMax(0, detailX)) << 20) | qMax(0, detailY);
        const auto detail = rasterDetails.constFind(detailKey);
        if (detail != rasterDetails.cend() && detail->geometry && detail->texture)
            return detail->zoom;
    }
    for (const auto &level : levels) {
        if (level.centerX < 0 || level.centerY < 0)
            continue;
        const auto tile = level.tiles.constFind(key(level.centerX, level.centerY));
        if (tile == level.tiles.cend() || tile->listColor.isEmpty())
            continue;
        if (imageryEnabled && tile->texture && !tile->listTex.isEmpty())
            return tile->previewTexture ? tile->previewZoom : level.zoom + 1;
        if (!imageryEnabled && tile->elevationZoom >= 0)
            return tile->elevationZoom;
    }
    return -1;
}

int TerrainStreamer::readyCount() const
{
    int n = 0;
    for(const TLevel &level : levels)
        for(const TTile &t : level.tiles)
            if(t.elevationZoom >= 0)
                n++;
    return n;
}

float TerrainStreamer::waterFraction() const
{
    // по дальнему слою - он покрывает всю область вокруг
    long water = 0, count = 0;
    for(const TTile &t : levels.last().tiles)
    {
        water += t.water;
        count += t.count;
    }
    return count > 0 ? float(water) / count : 0.0f;
}

bool TerrainStreamer::hasImagery() const
{
    if(imageryEnabled == false)
        return false;
    for (const auto &detail : rasterDetails)
        if (detail.geometry != 0)
            return true;
    for(const TLevel &level : levels)
        for(const TTile &t : level.tiles)
            if(t.texture != 0)
                return true;
    return false;
}

bool TerrainStreamer::groundHeight(double x, double z, double &height, bool includeFlat) const
{
    const auto [lat, lon] = projection.geographic(x, z);
    if (qAbs(lat) > 85.05)
        return false;
    for (const TLevel &level : levels) {
        const double tx = lonToTile(lon, level.zoom);
        const double ty = latToTile(lat, level.zoom);
        const int tileX = int(tx) % (1 << level.zoom);
        const auto tile = level.tiles.constFind(key(tileX, int(ty)));
        if (tile == level.tiles.cend() || tile->listColor.isEmpty() ||
            (!includeFlat && tile->elevationZoom < 0))
            continue;

        // Используем тот же диагональный разрез ячейки, что и при отрисовке.
        const int cells = tile->g - 1;
        const double gridX = (tx - floor(tx)) * cells;
        const double gridY = (ty - floor(ty)) * cells;
        const int col = qMin(int(gridX), cells - 1);
        const int row = qMin(int(gridY), cells - 1);
        const float *nw = tile->vertices.constData() + (row * tile->g + col) * 9;
        const float *ne = nw + 9;
        const float *sw = nw + tile->g * 9;
        const float *se = sw + 9;
        const double u = gridX - col;
        const double v = qBound(0.0, (x - nw[0]) / (sw[0] - nw[0]), 1.0);
        height = u + v <= 1.0 ? nw[1] + u * (ne[1] - nw[1]) + v * (sw[1] - nw[1])
                              : se[1] + (1.0 - u) * (sw[1] - se[1]) + (1.0 - v) * (ne[1] - se[1]);
        return true;
    }
    return false;
}

void TerrainStreamer::update(double focusX, double focusZ, double imagerySpan)
{
    const auto [lat, lon] = projection.geographic(focusX, focusZ);
    for(int l = 0; l < levels.size(); l++)
        updateLevel(l, qBound(-84.0, lat, 84.0), lon);
    if (imageryEnabled)
        updateRasterDetail(qBound(-84.0, lat, 84.0), lon, imagerySpan);
    pump();
}

void TerrainStreamer::updateRasterDetail(double latitude, double longitude, double imagerySpan)
{
    constexpr int firstDetailZoom = 13, lastDetailZoom = 15;
    const bool sasCache = visualVarTiles.hasSasBasemap();
    const double circumference = 2.0 * M_PI * EARTH_R * std::cos(latitude * M_PI / 180.0);
    const double desiredZoom = std::log2(2.5 * circumference / qMax(1.0, imagerySpan));
    int zoom = sasCache ? SAS_DETAIL_ZOOM : qBound(firstDetailZoom - 1, int(desiredZoom), lastDetailZoom);
    if (!sasCache && detailZoom >= firstDetailZoom - 1 && std::abs(zoom - detailZoom) == 1 &&
        std::abs(desiredZoom - qMax(zoom, detailZoom)) < 0.15)
        zoom = detailZoom;

    const auto center = elevationTilePosition(latitude, longitude, zoom);
    const int cx = int(center.x()), cy = int(center.y());
    const int count = 1 << zoom;
    const double tileWidth = circumference / count;
    const int radius = sasCache && imagerySpan > tileWidth * (detailRadius == 2 ? 1.8 : 2.5) ? 2 : 1;
    if (cx == detailX && cy == detailY && zoom == detailZoom && radius == detailRadius)
        return;
    detailX = cx;
    detailY = cy;
    detailZoom = zoom;
    detailRadius = radius;
    detailQueue.clear();

    const bool requestDetail = zoom >= firstDetailZoom;
    QVector<QPair<double, qint64>> retained;
    for (auto it = rasterDetails.begin(); it != rasterDetails.end();) {
        const double scale = std::ldexp(1.0, zoom - it->zoom);
        const double dx = std::abs(std::remainder((it->x + 0.5) * scale - (cx + 0.5), double(count)));
        const double dy = std::abs((it->y + 0.5) * scale - (cy + 0.5));
        const int parentShift = it->zoom - levels[0].zoom;
        if (requestDetail && it->zoom == zoom && dx <= radius + 0.5 && std::abs(it->y - cy) <= radius) {
            ++it;
        } else if ((it->texture || !it->image.isNull()) &&
                   levels[0].tiles.contains(key(it->x >> parentShift, it->y >> parentShift))) {
            retained.append({dx * dx + dy * dy, it.key()});
            ++it;
        } else {
            releaseRasterDetail(*it);
            it = rasterDetails.erase(it);
        }
    }
    // Keep loaded imagery across zoom steps until the newly requested patches arrive.
    std::sort(retained.begin(), retained.end());
    const int side = 1 + 2 * radius;
    const int retain = qMin(RETAINED_DETAIL_TILES, DETAIL_TILE_LIMIT - side * side);
    for (int i = retain; i < retained.size(); ++i)
        releaseRasterDetail(rasterDetails.take(retained[i].second));
    if (!requestDetail)
        return;

    QVector<QPoint> offsets;
    for (int y = -radius; y <= radius; ++y)
        for (int x = -radius; x <= radius; ++x)
            offsets.append({x, y});
    std::sort(offsets.begin(), offsets.end(), [](const QPoint &a, const QPoint &b) {
        return a.manhattanLength() < b.manhattanLength();
    });
    for (const auto &offset : offsets) {
        const int x = (cx + offset.x() + count) % count;
        const int y = cy + offset.y();
        if (y < 0 || y >= count)
            continue;
        // Ordering by zoom paints finer imagery over retained coarse imagery.
        const qint64 k = (qint64(zoom) << 40) | (qint64(x) << 20) | y;
        auto it = rasterDetails.find(k);
        if (it == rasterDetails.end()) {
            RasterDetail detail{};
            detail.zoom = zoom;
            detail.x = x;
            detail.y = y;
            detail.serial = ++nextTileSerial;
            it = rasterDetails.insert(k, detail);
        }
        if (!it->requested)
            detailQueue.append(k);
    }
    pumpRasterDetail();
}

void TerrainStreamer::pumpRasterDetail()
{
    while (imageryEnabled && detailInFlight < DETAIL_WORKERS && !detailQueue.isEmpty()) {
        const auto k = detailQueue.takeFirst();
        auto it = rasterDetails.find(k);
        if (it == rasterDetails.end())
            continue;
        it->requested = true;
        ++detailInFlight;
        auto source = overviewTile(it->zoom, it->x, it->y, true);
        if (visualVarTiles.hasSasBasemap()) {
            source.read = [cache = visualVarTiles, x = it->x, y = it->y] {
                return cache.loadDetail(SAS_DETAIL_ZOOM, x, y);
            };
            if (visualVarTiles.hasRoads())
                source.readRoads = [cache = visualVarTiles, x = it->x, y = it->y] {
                    return cache.loadRoads(SAS_DETAIL_ZOOM, x, y, true);
                };
            source.url.clear();
        }
        auto *worker = new QFutureWatcher<OverviewTile::Images>(this);
        connect(worker, &QFutureWatcher<OverviewTile::Images>::finished, this, [this, worker, k, serial = it->serial, source] {
            const auto images = worker->result();
            worker->deleteLater();
            const auto tile = rasterDetails.find(k);
            const bool current = tile != rasterDetails.end() && tile->serial == serial;
            if (current && !imageryEnabled && images.base.isNull())
                tile->requested = false;
            if (!current || !imageryEnabled || !images.base.isNull() || source.url.isEmpty()) {
                finishRasterDetail(k, serial, images.composite());
                return;
            }
            QNetworkRequest request{QUrl(source.url)};
            request.setTransferTimeout(5000);
            request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            request.setRawHeader("User-Agent", "3DWorld terrain streamer");
            auto *reply = manager->get(request);
            reply->setProperty("rasterDetail", true);
            reply->setProperty("key", k);
            reply->setProperty("serial", serial);
            reply->setProperty("path", source.cachePath);
            if (!images.roads.isNull())
                reply->setProperty("roads", images.roads);
        });
        worker->setFuture(QtConcurrent::run([source] { return source.readImages(); }));
    }
}

void TerrainStreamer::finishRasterDetail(qint64 k, quint64 serial, const QImage &image)
{
    auto it = rasterDetails.find(k);
    if (it != rasterDetails.end() && it->serial == serial && !image.isNull()) {
        it->image = image;
        auto &near = levels[0];
        const int shift = it->zoom - near.zoom;
        const auto parent = near.tiles.find(key(it->x >> shift, it->y >> shift));
        if (parent != near.tiles.end() && parent->g == 0)
            buildTile(*parent, {});
    }
    --detailInFlight;
    pumpRasterDetail();
    pump();
}

void TerrainStreamer::releaseRasterDetail(const RasterDetail &tile)
{
    if (tile.geometry)
        deadLists.append(tile.geometry);
    if (tile.texture)
        deadTextures.append(tile.texture);
}

void TerrainStreamer::updateLevel(int levelIndex, double lat, double lon)
{
    TLevel &level = levels[levelIndex];
    const int n = 1 << level.zoom;
    const int cx = int(floor(lonToTile(lon, level.zoom))) % n;
    const int cy = int(floor(latToTile(lat, level.zoom)));
    if(cx == level.centerX && cy == level.centerY)
        return;
    level.centerX = cx;
    level.centerY = cy;

    // выгружаем тайлы, ушедшие далеко от точки
    for(auto it = level.tiles.begin(); it != level.tiles.end();)
    {
        int dx = abs(it->x - cx);
        dx = qMin(dx, n - dx);
        if(dx > level.radius + 1 || abs(it->y - cy) > level.radius + 1)
        {
            releaseTile(*it);
            it = level.tiles.erase(it);
        }else
            ++it;
    }
    // убираем из очередей запросы к выгруженным тайлам
    auto gone = [&](const TRequest &r) {return r.level == levelIndex && level.tiles.contains(r.key) == false;};
    heightQueue.erase(std::remove_if(heightQueue.begin(), heightQueue.end(), gone), heightQueue.end());
    imageQueue.erase(std::remove_if(imageQueue.begin(), imageQueue.end(), gone), imageQueue.end());

    // недостающие тайлы, ближние - первыми
    QList<QPair<int, qint64> > missing;
    for(int dy = -level.radius; dy <= level.radius; dy++)
    {
        for(int dx = -level.radius; dx <= level.radius; dx++)
        {
            const int tx = ((cx + dx) % n + n) % n;
            const int ty = cy + dy;
            if(ty < 0 || ty >= n)
                continue;
            const qint64 k = key(tx, ty);
            auto it = level.tiles.find(k);
            if(it == level.tiles.end())
            {
                TTile t;
                t.level = levelIndex;
                t.serial = ++nextTileSerial;
                t.x = tx; t.y = ty;
                t.state = 0;
                t.g = 0;
                t.imagePending = -1;
                t.hasImagePart = false;
                t.opaqueImage = false;
                t.texture = 0;
                t.water = t.count = 0;
                it = level.tiles.insert(k, t);
                missing.append(qMakePair(dx * dx + dy * dy, k));
            }else if(imageryEnabled && it->imagePending < 0 && it->texture == 0)
                missing.append(qMakePair(dx * dx + dy * dy, k));
        }
    }
    std::sort(missing.begin(), missing.end(),
              [](const QPair<int, qint64> &a, const QPair<int, qint64> &b) {return a.first < b.first;});
    QList<TRequest> heights, images, overviewParts;
    QHash<QString, QImage> cachedPreviews;
    for(const auto &m : missing)
    {
        TTile &t = level.tiles[m.second];
        if(t.state == 0)
            heights.append({levelIndex, m.second, -1});
        if(imageryEnabled && t.imagePending < 0 && t.texture == 0)
        {
            t.imagePending = 4;
            t.image = QImage(2 * TILE_PX, 2 * TILE_PX, QImage::Format_ARGB32_Premultiplied);
            t.image.fill(Qt::transparent);
            // At the globe hand-off the region may already have the overview in the shared cache.
            // Crop that image in XYZ coordinates while the four sharper quadrants are pending.
            for (int zoom = level.zoom; zoom >= levels.last().zoom; --zoom) {
                const int depth = level.zoom - zoom, scale = 1 << depth;
                const auto path = imagePath(zoom, t.x / scale, t.y / scale);
                auto preview = cachedPreviews.constFind(path);
                if (preview == cachedPreviews.cend())
                    preview = cachedPreviews.insert(path, QImage(path));
                if (preview->isNull())
                    continue;
                const int width = preview->width() / scale, height = preview->height() / scale;
                if (width <= 0 || height <= 0)
                    continue;
                t.preview = preview->copy((t.x % scale) * width, (t.y % scale) * height, width, height);
                t.previewZoom = zoom;
                QPainter painter(&t.image);
                painter.setRenderHint(QPainter::SmoothPixmapTransform);
                painter.drawImage(t.image.rect(), t.preview);
                if (t.g == 0)
                    buildTile(t, {});
                break;
            }
            // Load the broad view under the cursor before the surrounding sharp tiles.
            auto &parts = levelIndex != 0 && t.x == cx && t.y == cy ? overviewParts : images;
            for(int p = 0; p < 4; p++)
                parts.append({levelIndex, m.second, p});
        }
    }
    // ближний слой - в начало очереди: он важнее дальнего
    if(levelIndex == 0)
    {
        heightQueue = heights + heightQueue;
        imageQueue  = images + imageQueue;
    }else
    {
        heightQueue += heights;
        imageQueue = overviewParts + imageQueue + images;
    }
}

void TerrainStreamer::pump()
{
    while(inFlight < MAX_IN_FLIGHT && (!heightQueue.isEmpty() || !imageQueue.isEmpty()))
    {
        const bool loadImage = !imageQueue.isEmpty() && (heightQueue.isEmpty() || preferImagery);
        preferImagery = !loadImage;
        const TRequest r = loadImage ? imageQueue.takeFirst() : heightQueue.takeFirst();
        startRequest(r);
    }
    const int ready = readyCount();
    const QString source = offlineTiles ? tr("Предзагруженная карта") : tr("Через интернет");
    QString message = tr("%1 · тайлов высот: %2").arg(source).arg(ready);
    if (pendingCount() > 0)
        message += tr(" · загрузка (%1)").arg(pendingCount());
    if (ready == 0 && !heightError.isEmpty())
        message += tr(" · %1").arg(heightError);
    else if (ready == 0 && pendingCount() == 0)
        message += tr(" · в этом районе нет высот");
    if (message != lastStatus) {
        lastStatus = message;
        emit status(lastStatus);
    }
}

void TerrainStreamer::startRequest(const TRequest &r)
{
    TLevel &level = levels[r.level];
    auto it = level.tiles.find(r.key);
    if(it == level.tiles.end())
        return;
    TTile &tile = *it;
    const int zoom = level.zoom, x = tile.x, y = tile.y;
    if (r.part >= 0) {
        if (visualVarTiles.isConfigured() || visualVarTiles.hasRoads()) {
            const auto serial = tile.serial;
            const auto source = visualVarTiles;
            auto *worker = new QFutureWatcher<OverviewTile::Images>(this);
            connect(worker, &QFutureWatcher<OverviewTile::Images>::finished, this, [this, worker, r, serial] {
                const auto images = worker->result();
                worker->deleteLater();
                --inFlight;
                auto &tiles = levels[r.level].tiles;
                const auto it = tiles.find(r.key);
                if (it != tiles.end() && it->serial == serial) {
                    if (!images.base.isNull())
                        imagePart(*it, r.part, images.composite());
                    else
                        loadRaster(r, *it, images.roads);
                }
                pump();
            });
            ++inFlight;
            worker->setFuture(QtConcurrent::run([source, zoom, x, y, r] {
                const int tx = 2 * x + (r.part & 1), ty = 2 * y + (r.part >> 1);
                return OverviewTile::Images{source.load(zoom + 1, tx, ty), source.loadRoads(zoom + 1, tx, ty)};
            }));
        } else {
            loadRaster(r, tile);
        }
        return;
    }

    if (tile.state != 0)
        return;
    const QImage cached = localElevation(zoom, x, y);
    if (!cached.isNull()) {
        useElevation(tile, cached, zoom);
        return;
    }
    useCachedParent(tile, zoom);
    if (offlineTiles) {
        tile.state = 3;
        return;
    }
    tile.state = 1;
    requestTile(r, tile, makeUrl(urlTemplate, zoom, x, y), tilePath(zoom, x, y));
}

void TerrainStreamer::loadRaster(const TRequest &r, TTile &tile, const QImage &roads)
{
    const int zoom = levels[r.level].zoom + 1;
    const int x = 2 * tile.x + (r.part & 1);
    const int y = 2 * tile.y + (r.part >> 1);
    const QString path = imagePath(zoom, x, y);
    const QImage cached(path);
    if (!cached.isNull() || offlineTiles) {
        imagePart(tile, r.part, OverviewTile::Images{cached, roads}.composite());
        return;
    }
    requestTile(r, tile, makeUrl(imageryUrl, zoom, x, y), path, roads);
}

void TerrainStreamer::requestTile(const TRequest &r, const TTile &tile, const QString &url, const QString &path,
                                  const QImage &roads)
{
    QNetworkRequest request{QUrl(url)};
    request.setTransferTimeout(5000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setRawHeader("User-Agent", "3DWorld terrain streamer");
    QNetworkReply *reply = manager->get(request);
    reply->setProperty("level", r.level);
    reply->setProperty("key", r.key);
    reply->setProperty("part", r.part);
    reply->setProperty("path", path);
    reply->setProperty("serial", tile.serial);
    if (!roads.isNull())
        reply->setProperty("roads", roads);
    inFlight++;
}

void TerrainStreamer::replyFinished(QNetworkReply *reply)
{
    reply->deleteLater();
    if (reply->property("rasterDetail").toBool()) {
        const QByteArray data = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
        const QImage image = QImage::fromData(data);
        const QString path = reply->property("path").toString();
        if (!image.isNull()) {
            QDir().mkpath(QFileInfo(path).path());
            QSaveFile file(path);
            if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size())
                file.commit();
        }
        const auto combined = OverviewTile::Images{image, reply->property("roads").value<QImage>()}.composite();
        finishRasterDetail(reply->property("key").toLongLong(), reply->property("serial").toULongLong(), combined);
        return;
    }
    inFlight--;
    const int levelIndex = reply->property("level").toInt();
    const qint64 k = reply->property("key").toLongLong();
    const int part = reply->property("part").toInt();
    auto it = levels[levelIndex].tiles.find(k);
    // тайл уже выгружен или сменилось начало координат
    if(it == levels[levelIndex].tiles.end() || reply->property("serial").toULongLong() != it->serial)
    {
        pump();
        return;
    }
    QImage image;
    QByteArray data;
    if(reply->error() == QNetworkReply::NoError)
    {
        data = reply->readAll();
        image.loadFromData(data);
    }
    if (image.size() != QSize(TILE_PX, TILE_PX) && part < 0)
        image = {};
    if (!image.isNull())
    {
        const QString path = reply->property("path").toString();
        QDir().mkpath(QFileInfo(path).path());
        QSaveFile f(path);
        if (f.open(QIODevice::WriteOnly) && f.write(data) == data.size())
            f.commit();
    }
    if(part < 0)
    {
        if(image.isNull())
        {
            it->state = 3;
            heightError = reply->error() == QNetworkReply::NoError
                ? tr("сервер вернул неверный тайл высот")
                : tr("ошибка загрузки высот: %1").arg(reply->errorString());
        }else
            useElevation(*it, image, levels[levelIndex].zoom);
    }else
    {
        if(image.isNull())
            emit status(QString::fromUtf8("Ошибка загрузки снимка: %1").arg(reply->errorString()));
        imagePart(*it, part, OverviewTile::Images{image, reply->property("roads").value<QImage>()}.composite());
    }
    pump();
}

void TerrainStreamer::imagePart(TTile &tile, int part, const QImage &image)
{
    if(tile.imagePending <= 0)
        return;
    if (!image.isNull())
    {
        tile.hasImagePart = true;
        QPainter painter(&tile.image);
        painter.drawImage(QRect((part & 1) * TILE_PX, (part >> 1) * TILE_PX, TILE_PX, TILE_PX), image);
    }
    tile.imagePending--;
    if (tile.imagePending != 0)
        return;
    if (!tile.hasImagePart) {
        tile.image = {};
        return;
    }
    tile.opaqueImage = true;
    for (int y = 0; y < tile.image.height() && tile.opaqueImage; ++y) {
        const auto *pixels = reinterpret_cast<const QRgb *>(tile.image.constScanLine(y));
        for (int x = 0; x < tile.image.width(); ++x) {
            if (qAlpha(pixels[x]) != 255) {
                tile.opaqueImage = false;
                break;
            }
        }
    }
    if (tile.g == 0)
        buildTile(tile, {});
}

static double terrariumHeight(QRgb color)
{
    return qRed(color) * 256.0 + qGreen(color) + qBlue(color) / 256.0 - 32768.0;
}

double TerrainStreamer::sampleTerrarium(const QImage &image, double x, double y)
{
    // Пиксели Terrarium задают высоты в центрах ячеек.
    x = qBound(0.0, x - 0.5, double(TILE_PX - 1));
    y = qBound(0.0, y - 0.5, double(TILE_PX - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = qMin(x0 + 1, TILE_PX - 1), y1 = qMin(y0 + 1, TILE_PX - 1);
    const double u = x - x0, v = y - y0;
    const double north = (1 - u) * terrariumHeight(image.pixel(x0, y0)) + u * terrariumHeight(image.pixel(x1, y0));
    const double south = (1 - u) * terrariumHeight(image.pixel(x0, y1)) + u * terrariumHeight(image.pixel(x1, y1));
    return (1 - v) * north + v * south;
}

void TerrainStreamer::buildTile(TTile &tile, const QImage &image, int sourceZoom)
{
    const TLevel &level = levels[tile.level];
    releaseGeometry(tile);
    tile.elevationZoom = sourceZoom;
    const int sourceScale = sourceZoom < 0 ? 1 : 1 << (level.zoom - sourceZoom);
    const double sourceSize = double(TILE_PX) / sourceScale;
    const double sourceX = (tile.x % sourceScale) * sourceSize;
    const double sourceY = (tile.y % sourceScale) * sourceSize;
    const int cells = TILE_PX / level.step;
    const int g = cells + 1;
    const double cosLat0 = cos(lat0 * M_PI / 180.0);

    // высоты и координаты узлов
    QVector<QVector3D> pos(g * g);
    for(int i = 0; i < g; i++)
    {
        const double v = double(i) / cells;
        const double lat = tileToLat(tile.y + v, level.zoom);
        const double x = (lat - lat0) * M_PI / 180.0 * EARTH_R;
        for(int j = 0; j < g; j++)
        {
            const double u = double(j) / cells;
            const double lon = tileToLon(tile.x + u, level.zoom);
            // разность долгот с учетом перехода через 180 град
            double dLon = lon - lon0;
            if(dLon > 180.0)  dLon -= 360.0;
            if(dLon < -180.0) dLon += 360.0;
            const double z = dLon * M_PI / 180.0 * EARTH_R * cosLat0;
            const double h = image.isNull() ? 0.0 :
                qMax(0.0, sampleTerrarium(image, sourceX + u * sourceSize, sourceY + v * sourceSize));
            pos[i * g + j] = QVector3D(x, h, z);
        }
    }
    tile.water = tile.count = 0;
    tile.g = g;
    tile.vertices.resize(g * g * 9);
    for(int i = 0; i < g; i++)
    {
        for(int j = 0; j < g; j++)
        {
            const QVector3D &p = pos[i * g + j];
            const QVector3D north = pos[qMax(i - 1, 0) * g + j] - pos[qMin(i + 1, g - 1) * g + j];
            const QVector3D east  = pos[i * g + qMin(j + 1, g - 1)] - pos[i * g + qMax(j - 1, 0)];
            QVector3D n = QVector3D::crossProduct(east, north).normalized();
            if(n.y() < 0.0f)
                n = -n;
            float c[3];
            terrainColor(image.isNull() ? 150.0f : p.y(), n.y(), c);
            float *v = &tile.vertices[(i * g + j) * 9];
            v[0] = p.x(); v[1] = p.y(); v[2] = p.z();
            v[3] = n.x(); v[4] = n.y(); v[5] = n.z();
            v[6] = c[0];  v[7] = c[1];  v[8] = c[2];
            if (!image.isNull()) {
                if (p.y() < 3.0f)
                    tile.water++;
                tile.count++;
            }
        }
    }
}

TerrainStreamer::ProjectedVertex TerrainStreamer::projectVertex(const float *p, double cs, double sn) const
{
    const double x = p[0] + mapNorth, z = p[2] + mapEast;
    const qglviewer::Vec chart(x * cs + z * sn, p[1], -x * sn + z * cs);
    const auto normal = projection.rotate(chart.x, chart.z, {p[3] * cs + p[5] * sn, p[4], -p[3] * sn + p[5] * cs});
    const auto point = projection.project(chart);
    const auto skirt = point - SKIRT_DEPTH * projection.rotate(chart.x, chart.z, {0, 1, 0});
    return {QVector3D(point.x, point.y, point.z), QVector3D(normal.x, normal.y, normal.z),
            QVector3D(skirt.x, skirt.y, skirt.z)};
}

GLuint TerrainStreamer::compileRegion(const TTile &tile, const QVector<ProjectedVertex> &projected,
                                     int i0, int i1, int j0, int j1, bool textured, bool detail)
{
    const int g = tile.g;
    const float *v = tile.vertices.constData();
    const float inv = 1.0f / float(g - 1);
    const double cs = std::cos(mapAngle), sn = std::sin(mapAngle);
    auto vertex = [&](int i, int j, bool skirt)
    {
        const float *p = v + (i * g + j) * 9;
        if(textured)
        {
            // снимок модулируется освещением - цвет вершины белый
            glColor3f(1.0f, 1.0f, 1.0f);
            if (detail)
                glTexCoord2f(float(j - j0) / (j1 - j0), float(i - i0) / (i1 - i0));
            else
                glTexCoord2f(j * inv, i * inv);
        }else
            glColor3fv(p + 6);
        const auto &position = detail ? projectVertex(p, cs, sn) : projected[i * g + j];
        const auto &point = skirt ? position.skirt : position.point;
        glNormal3f(position.normal.x(), position.normal.y(), position.normal.z());
        glVertex3f(point.x(), point.y(), point.z());
    };
    GLuint list = glGenLists(1);
    glNewList(list, GL_COMPILE);
    for(int i = i0; i < i1; i++)
    {
        glBegin(GL_TRIANGLE_STRIP);
        for(int j = j0; j <= j1; j++)
        {
            vertex(i, j, false);
            vertex(i + 1, j, false);
        }
        glEnd();
    }
    if (detail || tile.elevationZoom < 0) {
        glEndList();
        return list;
    }
    // "юбки" по четырем краям блока закрывают щели на стыках
    glBegin(GL_QUAD_STRIP);
    for(int j = j0; j <= j1; j++) {vertex(i0, j, false); vertex(i0, j, true);}
    glEnd();
    glBegin(GL_QUAD_STRIP);
    for(int j = j0; j <= j1; j++) {vertex(i1, j, false); vertex(i1, j, true);}
    glEnd();
    glBegin(GL_QUAD_STRIP);
    for(int i = i0; i <= i1; i++) {vertex(i, j0, false); vertex(i, j0, true);}
    glEnd();
    glBegin(GL_QUAD_STRIP);
    for(int i = i0; i <= i1; i++) {vertex(i, j1, false); vertex(i, j1, true);}
    glEnd();
    glEndList();
    return list;
}

void TerrainStreamer::compileTile(TTile &tile, bool textured)
{
    const double cs = cos(mapAngle), sn = sin(mapAngle);
    QVector<ProjectedVertex> projected;
    projected.reserve(tile.g * tile.g);
    for (int i = 0; i < tile.vertices.size(); i += 9)
        projected.append(projectVertex(tile.vertices.constData() + i, cs, sn));
    const int blocks = levels[tile.level].blocks;
    const int cellsPerBlock = (tile.g - 1) / blocks;
    QVector<GLuint> &lists = textured ? tile.listTex : tile.listColor;
    lists.clear();
    for(int bi = 0; bi < blocks; bi++)
        for(int bj = 0; bj < blocks; bj++)
            lists.append(compileRegion(tile, projected,
                                       bi * cellsPerBlock, (bi + 1) * cellsPerBlock,
                                       bj * cellsPerBlock, (bj + 1) * cellsPerBlock,
                                       textured));
}

static GLuint uploadTerrainTexture(const QImage &image)
{
    const auto img = image.convertToFormat(QImage::Format_RGBA8888);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width(), img.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE, img.constBits());
    glBindTexture(GL_TEXTURE_2D, 0);
    return texture;
}

void TerrainStreamer::uploadTileTexture(TTile &tile, int &compileBudget)
{
    if (compileBudget <= 0)
        return;
    if (tile.imagePending == 0 && !tile.image.isNull() && (!tile.texture || tile.previewTexture)) {
        if (tile.texture)
            glDeleteTextures(1, &tile.texture);
        tile.texture = uploadTerrainTexture(tile.image);
        tile.previewTexture = false;
        tile.image = tile.preview = {};
        --compileBudget;
    } else if (!tile.texture && !tile.preview.isNull()) {
        tile.texture = uploadTerrainTexture(tile.preview);
        tile.previewTexture = true;
        tile.opaqueImage = !tile.preview.hasAlphaChannel();
        tile.preview = {};
        --compileBudget;
    }
}

void TerrainStreamer::drawTile(TTile &tile, const QSet<qint64> *covered, int &compileBudget)
{
    if (tile.g == 0)
        return;
    if (tile.listColor.isEmpty()) {
        if (compileBudget <= 0)
            return;
        compileTile(tile, false);
        --compileBudget;
    }

    const TTile *parentRaster = nullptr;
    const int subdivisions = levels.last().blocks;
    if (imageryEnabled) {
        uploadTileTexture(tile, compileBudget);
        if (tile.level == 0 && (!tile.texture || !tile.opaqueImage)) {
            auto &parents = levels.last().tiles;
            const auto parent = parents.find(key(tile.x / subdivisions, tile.y / subdivisions));
            if (parent != parents.end()) {
                uploadTileTexture(*parent, compileBudget);
                if (parent->texture)
                    parentRaster = &*parent;
            }
        }
        if ((tile.texture || parentRaster) && tile.listTex.isEmpty() && compileBudget > 0) {
            compileTile(tile, true);
            --compileBudget;
        }
    }
    const bool textured = imageryEnabled && tile.texture && !tile.listTex.isEmpty();
    const bool inherited = parentRaster && !tile.listTex.isEmpty();
    const auto drawBlocks = [&](const QVector<GLuint> &lists) {
        const int blocks = levels[tile.level].blocks;
        for (int i = 0; i < blocks; ++i) {
            for (int j = 0; j < blocks; ++j) {
                if (covered && covered->contains(key(tile.x * blocks + j, tile.y * blocks + i)))
                    continue;
                glCallList(lists[i * blocks + j]);
            }
        }
    };
    if (!(textured && tile.opaqueImage) && !(inherited && parentRaster->opaqueImage))
        drawBlocks(tile.listColor);
    if (textured || inherited) {
        glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TRANSFORM_BIT);
        glEnable(GL_TEXTURE_2D);
        glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        if (inherited) {
            // A sharper mesh can arrive before its image, especially with no DEM.
            // Use the matching quadrant of the broad raster on that same mesh.
            glMatrixMode(GL_TEXTURE);
            glPushMatrix();
            const float uvScale = 1.0f / subdivisions;
            glTranslatef((tile.x % subdivisions) * uvScale, (tile.y % subdivisions) * uvScale, 0.0f);
            glScalef(uvScale, uvScale, 1.0f);
            if (!parentRaster->opaqueImage)
                glEnable(GL_BLEND);
            glBindTexture(GL_TEXTURE_2D, parentRaster->texture);
            drawBlocks(tile.listTex);
            glPopMatrix();
        }
        if (textured) {
            if (!tile.opaqueImage)
                glEnable(GL_BLEND);
            glBindTexture(GL_TEXTURE_2D, tile.texture);
            drawBlocks(tile.listTex);
        }
        glBindTexture(GL_TEXTURE_2D, 0);
        glPopAttrib();
    }
}

void TerrainStreamer::drawRasterDetail(int &compileBudget)
{
    if (!imageryEnabled || rasterDetails.isEmpty())
        return;
    const auto &near = levels[0];
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_TEXTURE_BIT | GL_POLYGON_BIT);
    glEnable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(-1.0f, -1.0f);
    glDepthMask(GL_FALSE);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    for (auto &detail : rasterDetails) {
        if (!detail.texture && detail.image.isNull())
            continue;
        const int subdivisions = 1 << (detail.zoom - near.zoom);
        const auto terrain = near.tiles.constFind(key(detail.x / subdivisions, detail.y / subdivisions));
        if (terrain == near.tiles.cend() || terrain->listColor.isEmpty())
            continue;
        if (detail.geometryVersion != terrain->geometryVersion && detail.geometry) {
            glDeleteLists(detail.geometry, 1);
            detail.geometry = 0;
        }
        if (!detail.geometry && compileBudget > 0) {
            if (!detail.texture) {
                detail.texture = uploadTerrainTexture(detail.image);
                detail.image = {};
            }
            const int cells = (terrain->g - 1) / subdivisions;
            const int i = (detail.y % subdivisions) * cells;
            const int j = (detail.x % subdivisions) * cells;
            detail.geometry = compileRegion(*terrain, {}, i, i + cells, j, j + cells, true, true);
            detail.geometryVersion = terrain->geometryVersion;
            --compileBudget;
        }
        if (detail.texture && detail.geometry) {
            glBindTexture(GL_TEXTURE_2D, detail.texture);
            glCallList(detail.geometry);
        }
    }
    glPopAttrib();
}

void TerrainStreamer::draw()
{
    for(GLuint list : deadLists)
        glDeleteLists(list, 1);
    deadLists.clear();
    if(deadTextures.isEmpty() == false)
        glDeleteTextures(deadTextures.size(), deadTextures.constData());
    deadTextures.clear();

    int budget = MAX_COMPILE_PER_FRAME;
    // ближний слой
    QSet<qint64> drawnNear;
    for(auto it = levels[0].tiles.begin(); it != levels[0].tiles.end(); ++it)
    {
        drawTile(*it, nullptr, budget);
        if(it->g != 0 && !it->listColor.isEmpty())
            drawnNear.insert(it.key());
    }
    // дальний слой - только там, где нет ближних тайлов
    for(auto it = levels[1].tiles.begin(); it != levels[1].tiles.end(); ++it)
        drawTile(*it, &drawnNear, budget);
    drawRasterDetail(budget);
}
