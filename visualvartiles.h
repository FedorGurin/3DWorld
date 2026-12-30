#pragma once

#include <QImage>
#include <QList>
#include <QString>
#include <QStringList>

class VisualVarTiles
{
public:
    explicit VisualVarTiles(const QString &settingsFile = {}, const QString &sasCache = {},
                           const QString &sasLayer = {},
                           const QString &sasRoadLayer = QStringLiteral("auto"));
    static QStringList cacheLayers(const QString &directory);
    static QStringList cacheRoadLayers(const QString &directory);
    static QString layerName(const QString &layer);
    bool isConfigured() const { return !base_.directory.isEmpty() && base_.folder; }
    bool usesSasCache() const { return directCache_; }
    bool hasSasBasemap() const { return directBasemap_; }
    QString layer() const { return QString::fromLatin1(base_.folder); }
    QImage load(int zoom, int x, int y) const;
    QImage loadDetail(int zoom, int x, int y) const;
    bool hasRoads() const { return roads_.folder != nullptr; }
    QString roadLayer() const { return QString::fromLatin1(roads_.folder); }
    QImage loadRoads(int zoom, int x, int y, bool detail = false) const;

private:
    struct Source {
        const char *folder = nullptr;
        const char *extension = nullptr;
        bool ellipsoidal = false;
        const char *type = nullptr;
        const char *name = nullptr;
        bool roads = false;
        QString directory = {};
    };
    static const QList<Source> &sources();
    static const QList<Source> &roadSources();
    QImage load(int zoom, int x, int y, bool detail) const;
    QImage readSource(const Source &source, int zoom, int x, int y, bool detail) const;
    QImage readSasTile(const Source &source, int zoom, int x, int y, bool useChildren = true) const;
    QImage readDetailTile(const Source &source, int zoom, int x, int y) const;
    QImage readTileFile(const Source &source, int zoom, int x, int y) const;
    QString levelPath(const Source &source, int zoom) const;

    Source base_;
    Source overlay_;
    Source roads_;
    bool directCache_ = false;
    bool directBasemap_ = false;
};
