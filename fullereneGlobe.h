#pragma once

#include <QWidget>
#include "satelliteOrbits.h"
#include <array>

class GlobeSurface;
class GlobeImagery;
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
    static double regionalHalfHeight(double aspect);
    void setRegionalFrame(const QImage &frame, bool fromRegionalZoom, const QPointF &cursor);
    void updateRegionalFrame(const QImage &frame, float factor = 1.0f);
    bool regionalFrameVisible() const;
    void setObjectPosition(bool valid, double latitude, double longitude);
    void approachObject(double latitude, double longitude);
    void setSkyTime(bool astronomical, const QDateTime &utc);
    void reloadTiles();

signals:
    void localViewRequested();
    void skyTimeShiftRequested(int pixels);
    void regionalScaleChanged(float factor);
    void regionalTargetRequested(double latitude, double longitude, const QPointF &cursor, float factor, double bearing);
    void followObjectRequested();
    void objectApproachFinished();

private:
    void resizeEvent(QResizeEvent *event) override;
    void layoutOverlays();
    void requestTile(int x, int y, bool satellite);
    void placeTile(int x, int y, bool satellite, const QImage &image);
    void updateStatus();
    void loadOrbitCatalogs();
    void updateSkyAndOrbits();

    TerrainStreamer *terrain_;
    GlobeSurface *surface_;
    GlobeImagery *imagery_;
    QWidget *controls_;
    QWidget *footer_;
    QComboBox *body_;
    QLabel *status_;
    QLabel *attribution_;
    std::array<QCheckBox *, 3> orbitSwitches_;
    std::array<QVector<SatelliteOrbits::Orbit>, 3> orbits_;
    std::array<bool, 3> requestedOrbits_{};
    QDateTime fixedTime_;
    bool astronomical_ = false;
    quint64 tileGeneration_ = 0;
    QNetworkAccessManager *network_ = nullptr;
    QNetworkAccessManager *orbitNetwork_ = nullptr;
    int pending_ = 0;
    int heightsReady_ = 0;
    int imageryReady_ = 0;
};
