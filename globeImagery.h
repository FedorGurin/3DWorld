#pragma once

#include <QCache>
#include <QHash>
#include <QImage>
#include <QList>
#include <QNetworkAccessManager>
#include <QRect>
#include <QSet>
#include <QTimer>
#include <QVector3D>
#include <QVector4D>
#include <functional>

class TerrainStreamer;

class GlobeImagery : public QObject {
public:
    struct Patch {
        int body = -1;
        int imageZoom = -1;
        QImage image;
        QVector4D bounds; // normalized longitude, map row, width and height
    };

    GlobeImagery(TerrainStreamer *terrain, QObject *parent);
    void reset();
    void updateView(int body, const QVector3D &eye, float relativeZoom);
    int level(int body) const { return window_.body == body ? window_.zoom : -1; }
    int displayedZoom(int body) const { return window_.body == body ? displayedZoom_ : -1; }
    int readyCount() const { return ready_; }
    int visibleCount() const { return window_.tiles.width() * window_.tiles.height(); }
    bool loading() const { return active_ || !queue_.isEmpty(); }
    std::function<void(Patch)> patchReady;

private:
    struct Tile {
        int body, zoom, x, y;
        quint64 key() const;
    };

    struct Window {
        int body = -1, zoom = 0;
        QRect tiles;
    };

    void enqueue(const Tile &tile, QSet<quint64> &queued);
    void pump();
    void finish(const Tile &tile, const QImage &image, bool current);
    void rebuildPatch();

    TerrainStreamer *terrain_;
    QNetworkAccessManager network_;
    QTimer redraw_;
    QCache<quint64, QImage> tiles_{320};
    QHash<quint64, qint64> retryAfter_;
    QSet<quint64> running_;
    QList<Tile> queue_;
    Window window_;
    int active_ = 0, ready_ = 0, displayedZoom_ = -1;
    quint64 generation_ = 0;
    qint64 retryWindowAt_ = 0;
};
