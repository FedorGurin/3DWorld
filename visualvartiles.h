#pragma once

#include <QImage>
#include <QList>
#include <QString>
#include <QStringList>

class VisualVarTiles
{
public:
    explicit VisualVarTiles(const QString &settingsFile = {}, const QString &sasCache = {},
                           const QString &sasLayer = {});
    static QStringList cacheLayers(const QString &directory);
    static QString layerName(const QString &layer);
    bool isConfigured() const { return !directory_.isEmpty() && base_.folder; }
    bool usesSasCache() const { return directCache_; }
    QString layer() const { return QString::fromLatin1(base_.folder); }
    QImage load(int zoom, int x, int y) const;
    QImage loadDetail(int zoom, int x, int y) const;

private:
    struct Source {
        const char *folder = nullptr;
        const char *extension = nullptr;
        bool ellipsoidal = false;
        const char *type = nullptr;
        const char *name = nullptr;
    };
    static const QList<Source> &sources();
    QImage load(int zoom, int x, int y, bool detail) const;
    QImage readSource(const Source &source, int zoom, int x, int y, bool detail) const;
    QImage readSasTile(const Source &source, int zoom, int x, int y) const;
    QImage readDetailTile(const Source &source, int zoom, int x, int y) const;
    QImage readTileFile(const Source &source, int zoom, int x, int y) const;
    QString levelPath(const Source &source, int zoom) const;

    QString directory_;
    Source base_;
    Source overlay_;
    bool directCache_ = false;
};
