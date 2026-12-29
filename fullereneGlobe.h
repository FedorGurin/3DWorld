#pragma once

#include <QWidget>
#include "satelliteOrbits.h"
#include <array>

class GlobeSurface;
class QCheckBox;
class QComboBox;
class QLabel;
class QNetworkAccessManager;
class TerrainStreamer;

class FullereneGlobe : public QWidget {
    Q_OBJECT
public:
    explicit FullereneGlobe(TerrainStreamer *terrain, QWidget *parent);
    void selectEarth();
    void centerOn(double latitude, double longitude);
    void setRegionalFrame(const QImage &frame, bool fromRegionalZoom);
    void setObjectPosition(bool valid, double latitude, double longitude);
    void setSkyTime(bool astronomical, const QDateTime &utc);
    void reloadTiles();

signals:
    void localViewRequested();
    void skyTimeShiftRequested(int pixels);

private:
    void placeTile(int x, int y, bool satellite, const QImage &image);
    void updateStatus();
    void loadOrbitCatalogs();
    void updateSkyAndOrbits();

    TerrainStreamer *terrain_;
    GlobeSurface *surface_;
    QComboBox *body_;
    QLabel *status_;
    QLabel *attribution_;
    QCheckBox *gps_;
    QCheckBox *starlink_;
    std::array<QVector<SatelliteOrbits::Orbit>, 2> orbits_;
    std::array<bool, 2> requestedOrbits_{};
    QDateTime fixedTime_;
    bool astronomical_ = false;
    QNetworkAccessManager *network_ = nullptr;
    QNetworkAccessManager *orbitNetwork_ = nullptr;
    int pending_ = 0;
    int heightsReady_ = 0;
    int imageryReady_ = 0;
};
