#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkDatagram>
#include <QUdpSocket>
#include <QVector>

class TerrainStreamer;
class View3DTerrain;

class TerrainElevationService : public QObject {
public:
    static constexpr quint16 defaultPort = 7032;
    TerrainElevationService(TerrainStreamer *tiles, const View3DTerrain *grid, QObject *parent);
    bool start(const QHostAddress &address, quint16 port);
    void resetCache();

private:
    struct Query {
        QNetworkDatagram datagram;
        QJsonObject response;
        double latitude = 0.0, longitude = 0.0;
    };

    struct Tile {
        QImage image;
        int zoom = 0;
    };

    void receiveQueries();
    void receiveQuery(const QNetworkDatagram &datagram);
    void findTile(quint64 key, int x, int y);
    void finish(quint64 key, const Tile &tile, const QString &status);
    void sendHeight(const Query &query, const Tile &tile);
    void send(const Query &query, const QString &status, QJsonObject fields = {});

    TerrainStreamer *tiles_;
    const View3DTerrain *grid_;
    QUdpSocket socket_;
    QNetworkAccessManager network_;
    QCache<quint64, Tile> recent_{64};
    QHash<quint64, QVector<Query>> pending_;
    quint64 generation_ = 0;
};
