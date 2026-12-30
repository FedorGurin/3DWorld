#include "terrainElevationService.h"
#include "terrainStreamer.h"
#include "view3DTerrain.h"
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QSaveFile>
#include <QTimer>
#include <QtConcurrentRun>
#include <cmath>
#include <limits>
#include <utility>
#ifdef Q_OS_LINUX
#include <netinet/in.h>
#include <sys/socket.h>
#include <cstring>
#endif

namespace {
constexpr int terrainZoom = 11;
constexpr int tileSize = 256;
constexpr int maxDatagram = 512;
constexpr int maxTileRequests = 6;
constexpr int maxSubscribers = 24;

void writeReply(QUdpSocket &socket, const QNetworkDatagram &reply)
{
#ifdef Q_OS_LINUX
    const auto source = reply.senderAddress();
    const auto destination = reply.destinationAddress();
    if (source.protocol() == QAbstractSocket::IPv4Protocol &&
        destination.protocol() == QAbstractSocket::IPv4Protocol) {
        // Linux takes the IPv4 source address from ipi_spec_dst. Qt 5 fills ipi_addr instead.
        sockaddr_in peer{};
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = htonl(destination.toIPv4Address());
        peer.sin_port = htons(quint16(reply.destinationPort()));

        QByteArray payload = reply.data();
        iovec buffer{payload.data(), size_t(payload.size())};
        alignas(cmsghdr) char control[CMSG_SPACE(sizeof(in_pktinfo))]{};
        msghdr message{};
        message.msg_name = &peer;
        message.msg_namelen = sizeof(peer);
        message.msg_iov = &buffer;
        message.msg_iovlen = 1;
        message.msg_control = control;
        message.msg_controllen = sizeof(control);
        auto *header = CMSG_FIRSTHDR(&message);
        header->cmsg_level = IPPROTO_IP;
        header->cmsg_type = IP_PKTINFO;
        header->cmsg_len = CMSG_LEN(sizeof(in_pktinfo));
        in_pktinfo info{};
        info.ipi_spec_dst.s_addr = htonl(source.toIPv4Address());
        std::memcpy(CMSG_DATA(header), &info, sizeof(info));
        ::sendmsg(int(socket.socketDescriptor()), &message, 0);
        return;
    }
#endif
    socket.writeDatagram(reply);
}
}

TerrainElevationService::TerrainElevationService(TerrainStreamer *tiles, const View3DTerrain *grid, QObject *parent)
    : QObject(parent), tiles_(tiles), grid_(grid)
{
    connect(&socket_, &QUdpSocket::readyRead, this, &TerrainElevationService::receiveQueries);
}

bool TerrainElevationService::start(const QHostAddress &address, quint16 port)
{
    if (socket_.bind(address, port, QUdpSocket::DontShareAddress))
        return true;
    qWarning("3DWorld: terrain query UDP %s:%u: %s", qPrintable(address.toString()), unsigned(port),
             qPrintable(socket_.errorString()));
    return false;
}

void TerrainElevationService::resetCache()
{
    ++generation_;
    recent_.clear();
    for (const auto &subscribers : std::as_const(pending_))
        for (const auto &query : subscribers)
            send(query, QStringLiteral("source_changed"));
    pending_.clear();
    for (auto *reply : network_.findChildren<QNetworkReply *>())
        reply->abort();
}

void TerrainElevationService::receiveQueries()
{
    // Yield to the display loop when a client sends a burst of requests.
    for (int i = 0; i < 32 && socket_.hasPendingDatagrams(); ++i)
        receiveQuery(socket_.receiveDatagram(maxDatagram + 1));
    if (socket_.hasPendingDatagrams())
        QTimer::singleShot(0, this, &TerrainElevationService::receiveQueries);
}

void TerrainElevationService::receiveQuery(const QNetworkDatagram &datagram)
{
    if (!datagram.isValid())
        return;
    const auto payload = datagram.data();
    const QJsonObject request = payload.size() <= maxDatagram ? QJsonDocument::fromJson(payload).object() : QJsonObject();
    Query query{datagram, {}};
    const auto id = request.value(QStringLiteral("id"));
    if (id.isDouble() || (id.isString() && id.toString().size() <= 64))
        query.response.insert(QStringLiteral("id"), id);
    const auto operation = request.value(QStringLiteral("op"));
    constexpr double missing = std::numeric_limits<double>::quiet_NaN();
    query.latitude = request.value(QStringLiteral("lat")).toDouble(missing);
    query.longitude = request.value(QStringLiteral("lon")).toDouble(missing);
    if ((!operation.isUndefined() && operation != QStringLiteral("terrain.height")) ||
        !std::isfinite(query.latitude) || qAbs(query.latitude) > 90.0 ||
        !std::isfinite(query.longitude) || qAbs(query.longitude) > 180.0) {
        send(query, QStringLiteral("invalid_request"));
        return;
    }
    query.response.insert(QStringLiteral("lat"), query.latitude);
    query.response.insert(QStringLiteral("lon"), query.longitude);
    if (const auto height = grid_->elevationAt(query.latitude, query.longitude)) {
        send(query, QStringLiteral("ok"), {{QStringLiteral("height_m"), *height},
                                          {QStringLiteral("source"), QStringLiteral("asc")}});
        return;
    }
    if (qAbs(query.latitude) > TerrainStreamer::mercatorLatitudeLimit) {
        send(query, QStringLiteral("no_data"));
        return;
    }
    const auto point = TerrainStreamer::elevationTilePosition(query.latitude, query.longitude, terrainZoom);
    const int x = int(point.x()), y = int(point.y());
    const quint64 key = (quint64(x) << 32) | quint64(y);
    if (const auto *cached = recent_.object(key)) {
        sendHeight(query, *cached);
        return;
    }
    auto current = pending_.find(key);
    if (current != pending_.end()) {
        if (current->size() < maxSubscribers)
            current->append(std::move(query));
        else
            send(query, QStringLiteral("busy"));
        return;
    }
    if (pending_.size() >= maxTileRequests) {
        send(query, QStringLiteral("busy"));
        return;
    }
    pending_.insert(key, {query});
    findTile(key, x, y);
}

void TerrainElevationService::findTile(quint64 key, int x, int y)
{
    const auto preferred = tiles_->overviewTile(terrainZoom, x, y, false);
    const auto generation = generation_;
    QVector<TerrainStreamer::OverviewTile> sources;
    sources.append(preferred);
    for (int depth = 1; depth <= terrainZoom; ++depth)
        sources.append(tiles_->overviewTile(terrainZoom - depth, x >> depth, y >> depth, false));

    auto *worker = new QFutureWatcher<Tile>(this);
    connect(worker, &QFutureWatcher<Tile>::finished, this, [this, worker, generation, key, preferred] {
        const Tile tile = worker->result();
        worker->deleteLater();
        if (generation != generation_)
            return;
        if (!tile.image.isNull() || preferred.url.isEmpty()) {
            finish(key, tile, QStringLiteral("no_data"));
            return;
        }
        QNetworkRequest request{QUrl(preferred.url)};
        request.setTransferTimeout(4000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        auto *reply = network_.get(request);
        connect(reply, &QNetworkReply::finished, this, [this, reply, generation, key, path = preferred.cachePath] {
            reply->deleteLater();
            if (generation != generation_)
                return;
            const bool ok = reply->error() == QNetworkReply::NoError;
            const QByteArray bytes = ok ? reply->readAll() : QByteArray();
            const auto image = QImage::fromData(bytes, "PNG");
            if (image.size() != QSize(tileSize, tileSize)) {
                const auto status = reply->error() == QNetworkReply::ContentNotFoundError
                    ? QStringLiteral("no_data") : QStringLiteral("source_unavailable");
                finish(key, {}, status);
                return;
            }
            QDir().mkpath(QFileInfo(path).path());
            QSaveFile file(path);
            if (file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size())
                file.commit();
            finish(key, {image, terrainZoom}, {});
        });
    });
    worker->setFuture(QtConcurrent::run([sources] {
        for (int i = 0; i < sources.size(); ++i) {
            const auto image = sources[i].read();
            if (!image.isNull())
                return Tile{image, terrainZoom - i};
        }
        return Tile{};
    }));
}

void TerrainElevationService::finish(quint64 key, const Tile &tile, const QString &status)
{
    const auto subscribers = pending_.take(key);
    if (!tile.image.isNull()) {
        recent_.insert(key, new Tile(tile));
        for (const auto &query : subscribers)
            sendHeight(query, tile);
    } else {
        for (const auto &query : subscribers)
            send(query, status);
    }
}

void TerrainElevationService::sendHeight(const Query &query, const Tile &tile)
{
    const auto point = TerrainStreamer::elevationTilePosition(query.latitude, query.longitude, tile.zoom);
    const double x = (point.x() - std::floor(point.x())) * tileSize;
    const double y = (point.y() - std::floor(point.y())) * tileSize;
    const double height = TerrainStreamer::sampleTerrarium(tile.image, x, y);
    send(query, QStringLiteral("ok"), {{QStringLiteral("height_m"), height},
                                      {QStringLiteral("source"), QStringLiteral("terrarium")},
                                      {QStringLiteral("zoom"), tile.zoom}});
}

void TerrainElevationService::send(const Query &query, const QString &status, QJsonObject fields)
{
    for (auto it = query.response.constBegin(); it != query.response.constEnd(); ++it)
        fields.insert(it.key(), it.value());
    fields.insert(QStringLiteral("op"), QStringLiteral("terrain.height"));
    fields.insert(QStringLiteral("status"), status);
    // Use the local address that received the query so connected UDP clients accept the reply.
    writeReply(socket_, query.datagram.makeReply(QJsonDocument(fields).toJson(QJsonDocument::Compact)));
}
