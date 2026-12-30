#ifndef FORMSETTINGS_H
#define FORMSETTINGS_H

#include <QDateTime>
#include <QStringList>
#include <QWidget>

#include "nputelemetry.h"

namespace Ui {
class FormSettings;
}
//форма с настройками отображения
class FormSettings : public QWidget
{
    Q_OBJECT
public:
    explicit FormSettings(QWidget *parent = 0);
    ~FormSettings();
    void setTerrainSource(bool offline, const QString &settingsFile, const QString &elevationDirectory);
    void setSasCache(const QString &directory, const QStringList &layers, const QString &active);
    void setSasRoadLayers(bool cacheAvailable, const QStringList &layers, const QString &active);
    void showAstronomicalTime(const QDateTime &time);
signals:
    void fog(bool);

    void grid(bool);
    void sky(bool);
    void astronomicalSky(bool enabled, const QDateTime &fixedUtcTime);
    void groundTrack(bool enabled);
    void vectorMapLoading(bool enabled);
    void buildingsVisible(bool visible);
    void buildingFileSelected(const QString &path);
    void flightDisplayRequested();
    void globeRequested();
    void aircraftPreviewChanged(bool manual, const AircraftControls &controls);
    void navigationLights(bool enabled);
    void vertical(bool);
    void ils(bool);
    void info(bool);
    void loadDataFlight();
    void loadLand();
    void terra(bool);
    void freq(int);
    void multTime(double);
    void densityFog(double);
    void sizeScene(double);
    void offsetMapX(double);
    void offsetMapZ(double);
    void rotateMap(double);
    //! загрузка рельефа из интернета: широта, долгота (град), размер области (км)
    void loadTerrainOnline(double lat, double lon, double sizeKm);
    //! подгрузка рельефа по ходу полета: включена, широта и долгота начала координат
    void terrainStreaming(bool enabled, double lat, double lon);
    void terrainSourceChanged(bool offline, double lat, double lon);
    void visualVarSettingsChanged(const QString &path);
    void sasDirectoryChanged(const QString &path);
    void sasLayerChanged(const QString &layer);
    void sasRoadLayerChanged(const QString &layer);
    void elevationDirectoryChanged(const QString &path);
    //! сеть: сглаживание движения, удаление молчащих объектов, запись, воспроизведение
    void smoothing(bool);
    void imagery(bool);
    void staleTimeout(int seconds);
    void recording(bool);
    void playRecording();
public slots:
    //! состояние загрузки рельефа
    void setTerrainStatus(const QString &text);
    void setBuildingStatus(const QString &text);
    //! состояние записи/воспроизведения
    void setNetStatus(const QString &text);
    void setRecordingChecked(bool value);
    //! отметка подгрузки рельефа (при включении из командной строки)
    void setTerrainStreamingChecked(bool value, double lat, double lon);
private:
    void updateTerrainControls();
    Ui::FormSettings *ui;
    QString visualVarSettings;
    QString elevationDirectory;
    QString sasDirectory;
};

#endif // FORMSETTINGS_H
