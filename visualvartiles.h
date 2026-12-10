#pragma once

#include <QImage>
#include <QString>

class VisualVarTiles
{
public:
    explicit VisualVarTiles(const QString &settingsFile = {});
    bool isConfigured() const { return !directory_.isEmpty() && base_.folder; }
    QImage load(int zoom, int x, int y) const;

private:
    struct Source {
        const char *folder = nullptr;
        const char *extension = nullptr;
        bool ellipsoidal = false;
    };
    QImage readSource(const Source &source, int zoom, int x, int y) const;
    QImage readSasTile(const Source &source, int zoom, int x, int y) const;

    QString directory_;
    Source base_;
    Source overlay_;
};
