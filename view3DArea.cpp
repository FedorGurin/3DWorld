#include "view3DArea.h"
#include "fullereneGlobe.h"
#include "terrainElevationService.h"

#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <algorithm>
#include <iterator>
#include <sstream>

#include <QOpenGLFunctions_4_0_Core>

#include "QGLViewer/manipulatedCameraFrame.h"
#include <QMessageBox>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QApplication>
#include <QPainter>
#include <QFontMetrics>
#include <QVector3D>
#include <QDataStream>
#include <QByteArray>

#include "dataPath.h"
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QStandardPaths>
#include <QSurfaceFormat>
#include <QTimer>
#include "terrainColor.h"


using namespace qglviewer;

namespace {
constexpr double initialSceneRadius = 26000.0;
constexpr double defaultNearCoefficient = 0.0001;
constexpr GLfloat propellerHubX = -1.88f;
constexpr GLfloat propellerHubY = 2.035f;
struct AircraftJoint {
    const char *group;
    GLfloat pivot[3];
    GLfloat axis[3];
    float AircraftControls::*control;
    float angleFactor;
    bool retractable = false;
};

const AircraftJoint npuJoints[] = {
    {"propeller_blade", {propellerHubX, propellerHubY, 0}, {1, 0, 0}, &AircraftControls::rpm, 1},
    {"flap_right",     {-.57f, 1.75f, 0}, {.07f, .21f,  6.2f}, &AircraftControls::flaps, 1},
    {"flap_left",      {-.57f, 1.75f, 0}, {-.07f, -.21f, 6.2f}, &AircraftControls::flaps, 1},
    {"aileron_right",  {-.57f, 1.75f, 0}, {.07f, .21f,  6.2f}, &AircraftControls::aileron, 1},
    {"aileron_left",   {-.57f, 1.75f, 0}, {-.07f, -.21f, 6.2f}, &AircraftControls::aileron, -1},
    {"elevator_right", {-4.72f, 1.80f, 0}, {0, .07f,  1.94f}, &AircraftControls::elevator, 1},
    {"elevator_left",  {-4.72f, 1.80f, 0}, {0, -.07f, 1.94f}, &AircraftControls::elevator, 1},
    {"rudder_movable", {-4.81f, 0, 0}, {0, 1, 0}, &AircraftControls::rudder, 1},
    {"gear_right",     {-.36f, -.45f, .66f}, {1, 0, 0}, &AircraftControls::gear, 90, true},
    {"gear_left",      {-.36f, -.45f, -.66f}, {1, 0, 0}, &AircraftControls::gear, -90, true},
    {"gear_nose",      {2.08f, -.49f, 0}, {0, 0, 1}, &AircraftControls::gear, -96, true},
};

bool belongsToJoint(const QString &mesh, const AircraftJoint &joint)
{
    const auto prefix = QLatin1String(joint.group);
    return mesh == prefix || mesh.startsWith(prefix + QLatin1Char('_'));
}

QVector<Vec> wheelContacts(const objl::Loader &model)
{
    QVector<Vec> contacts;
    for (const char *wheel : {"gear_nose_tire", "gear_left_tire", "gear_right_tire"}) {
        const auto mesh = std::find_if(model.LoadedMeshes.begin(), model.LoadedMeshes.end(), [wheel](const auto &mesh) {
            return mesh.MeshName == wheel;
        });
        if (mesh == model.LoadedMeshes.end() || mesh->Vertices.empty())
            continue;

        glm::vec3 low = mesh->Vertices.front().Position;
        glm::vec3 high = low;
        for (const auto &vertex : mesh->Vertices) {
            low = glm::min(low, vertex.Position);
            high = glm::max(high, vertex.Position);
        }
        contacts.append(Vec((low.x + high.x) * 0.5, low.y, (low.z + high.z) * 0.5));
    }
    return contacts;
}

glm::vec3 navigationColor(const std::string &material)
{
    if (material == "nav_red")   return glm::vec3(1.0f, 0.055f, 0.026f);
    if (material == "nav_green") return glm::vec3(0.04f, 1.0f, 0.34f);
    if (material == "nav_white") return glm::vec3(0.88f, 0.95f, 1.0f);
    return glm::vec3(0.0f);
}

void drawModelMesh(const objl::Mesh &mesh, float alpha, bool emissive)
{
    const objl::Material &mat = mesh.MeshMaterial;
    const GLfloat kd[] = {mat.Kd.x, mat.Kd.y, mat.Kd.z, alpha};
    const GLfloat ks[] = {mat.Ks.x, mat.Ks.y, mat.Ks.z, 1.0f};
    const float shininess = mat.Ns > 0.0f ? qMin(mat.Ns, 128.0f) : 32.0f;
    const glm::vec3 glow = emissive ? navigationColor(mat.name) * 0.56f : glm::vec3(0.0f);
    const GLfloat emission[] = {glow.r, glow.g, glow.b, 1.0f};
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, kd);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, ks);
    glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, emission);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, shininess);

    glBegin(GL_TRIANGLES);
    for (const auto index : mesh.Indices) {
        const objl::Vertex &v = mesh.Vertices[index];
        glNormal3f(v.Normal.x, v.Normal.y, v.Normal.z);
        glVertex3f(v.Position.x, v.Position.y, v.Position.z);
    }
    glEnd();
}

void drawPropellerBlur(float daylight)
{
    constexpr GLfloat radii[] = {.10f, .24f, .45f, .78f, 1.02f, 1.11f, 1.14f};
    constexpr GLfloat opacity[] = {0.0f, .14f, .18f, .12f, .11f, .08f, 0.0f};
    constexpr int slices = 48;
    const float light = 0.32f + 0.68f * daylight;
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_CURRENT_BIT);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    for (size_t ring = 0; ring + 1 < std::size(radii); ++ring) {
        glBegin(GL_TRIANGLE_STRIP);
        for (int n = 0; n <= slices; ++n) {
            const double azimuth = 2.0 * M_PI * n / slices;
            const GLfloat y = GLfloat(std::cos(azimuth));
            const GLfloat z = GLfloat(std::sin(azimuth));
            for (size_t j = ring; j <= ring + 1; ++j) {
                const GLfloat radius = radii[j];
                glColor4f(.59f * light, .68f * light, .74f * light, opacity[j]);
                glVertex3f(propellerHubX + 0.09f * radius, propellerHubY + radius * y, radius * z);
            }
        }
        glEnd();
    }
    glPopAttrib();
}

void drawNavigationLights(float daylight)
{
    struct Lamp {const char *material; float x, y, z;};
    static const Lamp lamps[] = {
        {"nav_red", -.02f, 1.98f, -6.328f},
        {"nav_green", -.02f, 1.98f, 6.328f},
        {"nav_white", -5.342f, .45f, 0.0f}
    };
    glPushAttrib(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_POINT_BIT);
    glDisable(GL_LIGHTING);
    glEnable(GL_POINT_SMOOTH);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glDepthMask(GL_FALSE);
    glPointSize(3.0f + 5.0f * (1.0f - daylight));
    glBegin(GL_POINTS);
    for (const Lamp &lamp : lamps) {
        const glm::vec3 color = navigationColor(lamp.material);
        glColor4f(color.r, color.g, color.b, 0.49f - 0.22f * daylight);
        glVertex3f(lamp.x, lamp.y, lamp.z);
    }
    glEnd();
    glPopAttrib();
}
}


static Vec terrainCoordinates(const Vec &position, double rotation, double offsetX, double offsetZ)
{
    const double angle = -rotation * M_PI / 180.0;
    return Vec(position.x * cos(angle) + position.z * sin(angle) - offsetX,
               position.y,
               -position.x * sin(angle) + position.z * cos(angle) - offsetZ);
}
struct TerrainGridPlacement {
    double x = 0.0;
    double z = 0.0;
    double eastScale = 1.0;
};

static TerrainGridPlacement placeTerrainGrid(const TASCII_MAP &map, const TerrainStreamer &streamer)
{
    constexpr double earthRadius = 6371000.0;
    const double lat = map.yllcorner + (map.nrows - 1) * map.cellsize / 2.0;
    const double lon = map.xllcorner + (map.ncols - 1) * map.cellsize / 2.0;
    const double cosOrigin = cos(gradToRadian(streamer.originLat()));
    return {
        earthRadius * gradToRadian(lat - streamer.originLat()),
        earthRadius * cosOrigin * gradToRadian(remainder(lon - streamer.originLon(), 360.0)),
        cosOrigin / cos(gradToRadian(qBound(-89.0, lat, 89.0)))
    };
}

#define SIZE_GRID 100
#define MAX_Y 20000.0
//#define PERIOD_ANIMATION 50
#define PERIOD_ANIMATION 1000
//! период записи точек траекторий сетевых объектов, с
#define TRAJECTORY_PERIOD 0.5
//#define VERT_GRID

#define USE_3DMODEL
#define FOG_OFF 1
//! максимальное кол-во точек в траектории одного объекта
#define MAX_TRAJECTORY_POINTS 20000
//! минимальная длина траектории при большом числе объектов
#define MIN_TRAJECTORY_POINTS 100
//! общее кол-во точек траекторий всех объектов
#define TRAJECTORY_POINTS_BUDGET 400000


view3DArea::view3DArea():QGLViewer()
{
    QSurfaceFormat surface = format();
    surface.setStencilBufferSize(qMax(8, surface.stencilBufferSize()));
    setFormat(surface);

    followZoom_.setStartValue(0.0f);
    followZoom_.setEndValue(1.0f);
    connect(&followZoom_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        if (followZoom_.state() != QAbstractAnimation::Running)
            return;
        const float distance = glm::length(vecCameraInTargetSystem);
        const float t = value.toFloat();
        const float target = followZoomStart * std::pow(followZoomEnd / followZoomStart, t);
        if (distance > 0.0f)
            vecCameraInTargetSystem *= target / distance;
        update();
    });

    const QSettings mapSettings(QStringLiteral("3DWorld"), QStringLiteral("3DWorld"));
    sasCacheDirectory = mapSettings.value(QStringLiteral("SASPlanet/directory")).toString();
    sasCacheLayer = mapSettings.value(QStringLiteral("SASPlanet/layer")).toString();
    sasRoadLayer = mapSettings.value(QStringLiteral("SASPlanet/roadLayer"), QStringLiteral("auto")).toString();

    glFunc = 0;
    terrainList        = 0;
    terrainListVersion = -1;
    terrainStreaming   = false;
    terrainImagery     = true;
    terrainTexture     = 0;
    terrainListTex     = 0;
    terrainTextureVersion = -1;
    outerGroundColor[0] = 0.3f; outerGroundColor[1] = 0.5f; outerGroundColor[2] = 0.25f;
    curIdMan = 0;
    resize(800,600);
    cameraToThisObj = nullptr;
    cameraToObjIndex= -1;
    cameraObjId     = -1;
    staleTimeoutSec = 10;
    playPosMs       = 0.0;
    playPaused      = false;
    sceneClock.start();
    cameraToBack    = false;
    txtScale        = 1.0f;
    txtSpeed        = 0.0;
    dataFromTXTFile = false;

    dialog  = new QFileDialog(this);
    dialog->setFileMode(QFileDialog::AnyFile);
    dialog->setNameFilter(("File with Data (*.txt)"));
    dialog->setDirectory(qApp->applicationDirPath());

    file    = new QFile;
    stream  = new QTextStream(file);
    setting = new FormSettings;
    connect(dialog,SIGNAL(accepted()),this,SLOT(slotAccepted()));

    lam0    = gradToRad * 57.0;
    fi0     = gradToRad * 33.0;
    rotMap  = 0.0;

    offsetMapX = 0.0;
    offsetMapZ = 0.0;

    dFog        = 0.5;

    globalCount = 0;
    ils         = true;
    vertLine    = false;
    // признаки отрисовки тумана
    fog     =  false    ;
    info    =  false    ;
    terra   =  true     ;
    sky     =  true     ;
    grid    =  false    ;
    cameraUp=  false    ;

    globalTime      = 0.0;
    globalTimeDebug = 0.0;
    multTime        = 1.0;
    // частота отрисовки по умолчанию 60 Гц
    dt = ((1.0/60)*1000.0);
    trajectoryTimer = 0.0;
    //dt=((1.0/freq)*1000.0);

    // доп. поворот камеры
    dpsi_camera     = 0.0;
    dteta_camera    = 0.0;
    dgamma_camera   = 0.0;

    rows.clear();
    trs.clear();

    current_frame_aircraft=0.0;
    current_frame_target=0.0;

    //camera_name=0;

    // указатель на рельеф
    terrain=new View3DTerrain;
    // подгрузка рельефа по ходу полета
    streamer = new TerrainStreamer(this);

    // ограничения на КАИ
    limit=new LimitPositionKAI;

    horFilter=new FilterAperiodic(0.0,0.8,PERIOD_ANIMATION/1000.0,1.0,-1.0);
    verFilter=new FilterAperiodic(0.0,0.8,PERIOD_ANIMATION/1000.0,1.0,-1.0);

    camera()->setPosition(Vec(0.0,
                              2000.0,
                              0.0));

    vecCameraInTargetSystem=glm::vec3(-1500,100,0);

    connect(setting,SIGNAL(fog(bool)),          this,SLOT(setFog(bool)));
    connect(setting,SIGNAL(grid(bool)),         this,SLOT(setGrid(bool)));
    connect(setting,SIGNAL(sky(bool)),          this,SLOT(setSky(bool)));
    connect(setting, &FormSettings::astronomicalSky, this, [this](bool enabled, const QDateTime &time) {
        astronomicalSky = enabled;
        fixedSkyTime = time;
        if (globe && globe->isVisible())
            globe->setSkyTime(enabled, time);
        update();
    });
    connect(setting, &FormSettings::groundTrack, this, [this](bool enabled) {
        groundTrack = enabled;
    });
    connect(setting, &FormSettings::flightDisplayRequested, this, &view3DArea::toggleFlightDisplay);
    connect(setting, &FormSettings::globeRequested, this, &view3DArea::showGlobe);
    connect(setting, &FormSettings::buildingFileSelected, this, [this](const QString &path) {
        loadBuildings(path);
    });
    connect(setting, &FormSettings::vectorMapLoading, this, [this](bool enabled) {
        loadVectorMap = enabled;
        if (!buildingFile.isEmpty())
            loadBuildings(buildingFile);
    });
    connect(setting, &FormSettings::buildingsVisible, this, [this](bool visible) {
        showBuildings = visible;
    });
    connect(setting, &FormSettings::aircraftPreviewChanged, this, [this](bool manual, const AircraftControls &controls) {
        manualAircraft = manual;
        previewControls = controls;
    });
    connect(setting, &FormSettings::navigationLights, this, [this](bool enabled) {
        if (navigationLights == enabled)
            return;
        navigationLights = enabled;
        if (T3DObject *model = findObjByCode(NpuTelemetry::aircraftModelCode)) {
            if (model->displayList != 0) {
                makeCurrent();
                glDeleteLists(model->displayList, 1);
                glDeleteLists(model->transparentList, 1);
                for (GLuint list : model->animatedLists)
                    glDeleteLists(list, 1);
                model->displayList = 0;
                model->transparentList = 0;
                model->animatedLists.clear();
                doneCurrent();
            }
        }
        update();
    });

    connect(setting,SIGNAL(info(bool)),         this,SLOT(setInfo(bool)));
    connect(setting,SIGNAL(ils(bool)),          this,SLOT(setILS(bool)));
    connect(setting,SIGNAL(vertical(bool)),     this,SLOT(setVertical(bool)));
    connect(setting,SIGNAL(loadLand()),         terrain,SLOT(openFileWithTerrain()));
    connect(setting,SIGNAL(loadTerrainOnline(double,double,double)),
            terrain,SLOT(loadFromInternet(double,double,double)));
    connect(terrain, &View3DTerrain::status, this, [this](const QString &message) {
        if (!terrainStreaming)
            setting->setTerrainStatus(message);
    });
    connect(streamer, &TerrainStreamer::status, this, [this](const QString &message) {
        if (terrainStreaming)
            setting->setTerrainStatus(message);
    });
    connect(terrain, &View3DTerrain::localMapSelected, this, [this] {
        setLocalTileSettings(visualVarSettingsFile, true, elevationDirectory);
        setTerrainStreaming(false, streamer->originLat(), streamer->originLon());
        setting->setTerrainStreamingChecked(false, streamer->originLat(), streamer->originLon());
        localTerrainMapSelected = true;
    });
    connect(setting, &FormSettings::terrainSourceChanged, this, [this](bool offline, double lat, double lon) {
        setLocalTileSettings(visualVarSettingsFile, offline, elevationDirectory);
        if (npuTelemetry.hasPosition()) {
            lat = streamer->originLat();
            lon = streamer->originLon();
        }
        startTerrainStreaming(lat, lon);
    });
    connect(setting, &FormSettings::visualVarSettingsChanged, this, [this](const QString &path) {
        if (!VisualVarTiles(path).isConfigured()) {
            setting->setTerrainStatus(tr("Проверьте каталог карт и тип карты в visualvar.json"));
            return;
        }
        setLocalTileSettings(path, offlineTerrain, elevationDirectory);
        startTerrainStreaming(streamer->originLat(), streamer->originLon());
    });
    connect(setting, &FormSettings::sasDirectoryChanged, this, [this](const QString &path) {
        setSasCacheDirectory(path, true);
    });
    connect(setting, &FormSettings::sasLayerChanged, this, [this](const QString &layer) {
        if (sasCacheLayer == layer)
            return;
        sasCacheLayer = layer;
        setLocalTileSettings(visualVarSettingsFile, offlineTerrain, elevationDirectory);
        storeSasCacheSettings();
    });
    connect(setting, &FormSettings::sasRoadLayerChanged, this, [this](const QString &layer) {
        if (sasRoadLayer == layer)
            return;
        sasRoadLayer = layer;
        setLocalTileSettings(visualVarSettingsFile, offlineTerrain, elevationDirectory);
        storeSasCacheSettings();
    });
    connect(setting, &FormSettings::elevationDirectoryChanged, this, [this](const QString &path) {
        setLocalTileSettings(visualVarSettingsFile, offlineTerrain, path);
        startTerrainStreaming(streamer->originLat(), streamer->originLon());
    });
    connect(setting,SIGNAL(smoothing(bool)),    this,SLOT(setSmoothing(bool)));
    connect(setting,SIGNAL(imagery(bool)),      this,SLOT(setImagery(bool)));
    connect(setting,SIGNAL(staleTimeout(int)),  this,SLOT(setStaleTimeout(int)));
    connect(setting,SIGNAL(recording(bool)),    this,SLOT(setRecording(bool)));
    connect(setting,SIGNAL(playRecording()),    this,SLOT(openPlayback()));
    connect(setting,SIGNAL(terrainStreaming(bool,double,double)),
            this,SLOT(setTerrainStreaming(bool,double,double)));
    connect(setting,SIGNAL(loadDataFlight()),   this,SLOT(openTXTFile()));
    connect(setting,SIGNAL(terra(bool)),        this,SLOT(setTerra(bool)));
    connect(setting,SIGNAL(freq(int)),          this,SLOT(setFreq(int)));
    connect(setting,SIGNAL(multTime(double)),   this,SLOT(setMultTime(double)));
    connect(setting,SIGNAL(densityFog(double)), this,SLOT(setDensityFog(double)));
    connect(setting,SIGNAL(sizeScene(double)),  this,SLOT(setSizeScene(double)));
    connect(setting,SIGNAL(offsetMapX(double)), this,SLOT(setOffsetMapX(double)));
    connect(setting,SIGNAL(offsetMapZ(double)), this,SLOT(setOffsetMapZ(double)));
    connect(setting,SIGNAL(rotateMap(double)),  this,SLOT(setRotateMap(double)));
    connect(&net,SIGNAL(resetTrajectory()),this,SLOT(slotReset()));
}
bool view3DArea::loadBuildings(const QString &path)
{
    buildingFile = path;
    if (!loadVectorMap) {
        setting->setBuildingStatus(tr("Выбран %1 · загрузка выключена").arg(QFileInfo(path).fileName()));
        return true;
    }

    QString error;
    if (loadedBuildingFile == path || buildings.load(path, error)) {
        loadedBuildingFile = path;
        setting->setBuildingStatus(tr("%1 · зданий %2").arg(QFileInfo(path).fileName()).arg(buildings.footprints().size()));
        update();
        return true;
    }
    setting->setBuildingStatus(error);
    qWarning("3DWorld: %s", qPrintable(error));
    return false;
}

bool view3DArea::startNpuTelemetry()
{
    if (!npuTelemetry.start()) {
        qWarning("3DWorld: %s", qPrintable(npuTelemetry.errorString()));
        setting->setNetStatus(tr("Не удалось открыть приём НПУ на UDP 7031"));
        return false;
    }
    vecCameraInTargetSystem = glm::vec3(-23.0f, 8.0f, 20.0f);
    return true;
}

void view3DArea::startTerrainQueries(const QHostAddress &address, quint16 port)
{
    if (port == 0)
        return;
    terrainQueries = new TerrainElevationService(streamer, terrain, this);
    terrainQueries->start(address, port);
}

void view3DArea::storeSasCacheSettings() const
{
    QSettings settings(QStringLiteral("3DWorld"), QStringLiteral("3DWorld"));
    settings.setValue(QStringLiteral("SASPlanet/directory"), sasCacheDirectory);
    settings.setValue(QStringLiteral("SASPlanet/layer"), sasCacheLayer);
    settings.setValue(QStringLiteral("SASPlanet/roadLayer"), sasRoadLayer);
}

bool view3DArea::setSasCacheDirectory(const QString &directory, bool remember)
{
    if (!directory.isEmpty() && VisualVarTiles::cacheLayers(directory).isEmpty() &&
        VisualVarTiles::cacheRoadLayers(directory).isEmpty()) {
        setting->setTerrainStatus(tr("В папке нет поддерживаемых файловых слоёв SAS.Planet"));
        return false;
    }
    sasCacheDirectory = directory.isEmpty() ? QString() : QFileInfo(directory).absoluteFilePath();
    setLocalTileSettings(visualVarSettingsFile, offlineTerrain, elevationDirectory);
    if (!sasCacheDirectory.isEmpty() && !terrainStreaming)
        startTerrainStreaming(streamer->originLat(), streamer->originLon());
    if (remember)
        storeSasCacheSettings();
    return true;
}

void view3DArea::setLocalTileSettings(const QString &settingsFile, bool offline, const QString &directory)
{
    visualVarSettingsFile = settingsFile;
    elevationDirectory = directory;
    offlineTerrain = offline;
    const VisualVarTiles source(visualVarSettingsFile, sasCacheDirectory, sasCacheLayer, sasRoadLayer);
    if (source.usesSasCache())
        sasCacheLayer = source.layer();
    streamer->setLocalTiles(source, offlineTerrain, elevationDirectory);
    if (terrainQueries)
        terrainQueries->resetCache();
    setting->setTerrainSource(offlineTerrain, visualVarSettingsFile, elevationDirectory);
    setting->setSasCache(sasCacheDirectory, VisualVarTiles::cacheLayers(sasCacheDirectory), sasCacheLayer);
    setting->setSasRoadLayers(source.usesSasCache(), VisualVarTiles::cacheRoadLayers(sasCacheDirectory), sasRoadLayer);
    setting->setTerrainStatus(!sasCacheDirectory.isEmpty() && !source.usesSasCache()
        ? tr("Проверьте путь к кэшу SAS.Planet") : QString());
    if (source.usesSasCache() && !terrainStreaming && !terrain->isRequested())
        startTerrainStreaming(streamer->originLat(), streamer->originLon());
    refreshGlobeTiles();
}

void view3DArea::receiveNpuPosition(qint64 nowMs)
{
    if (!npuTelemetry.active() || net.isPlaying() || dataFromTXTFile)
        return;
    const bool firstPosition = !npuTelemetry.hasPosition();
    TSendVehicleVisSimple aircraft{};
    if (npuTelemetry.read(nowMs, aircraft)) {
        net.updateObject(aircraft, nowMs);
        globalTime = aircraft.time;
        if (firstPosition) {
            const double lat = radianToGrad(aircraft.fi0_geo);
            const double lon = radianToGrad(aircraft.lam0_geo);
            streamer->setOrigin(lat, lon);
            if (!localTerrainMapSelected)
                startTerrainStreaming(lat, lon);
            if (autoFollowFirstNpuPosition)
                cameraObjId = aircraft.id;
        }
    } else if (npuTelemetry.hasPosition() && !npuTelemetry.isCurrent(nowMs)) {
        net.removeObject(NpuTelemetry::aircraftId);
        trs.remove(NpuTelemetry::aircraftId);
    }
}

void view3DArea::slotReset()
{
    for(auto it = trs.begin(); it != trs.end(); ++it)
        it->clear();
}
void view3DArea::appendTrajectoryPoint(int id, float x, float y, float z)
{
    // общий бюджет точек на все объекты: чем больше объектов,
    // тем короче хвост у каждого (память и время отрисовки не растут)
    const int objects  = qMax(1, net.getVehicleObj()->size());
    const int maxPoints = qBound(MIN_TRAJECTORY_POINTS,
                                 TRAJECTORY_POINTS_BUDGET / objects,
                                 MAX_TRAJECTORY_POINTS);
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
        return;
    TTrajectory &tr = trs[id];
    if (tr.size() > 0) {
        const float *last = tr.xyz.constData() + tr.xyz.size() - 3;
        const glm::vec3 movement(x - last[0], y - last[1], z - last[2]);
        if (glm::dot(movement, movement) < 0.04f)
            return;
    }
    const bool cached = tr.projected.size() == tr.xyz.size();
    if(tr.size() >= maxPoints)
    {
        // удаляем сразу 10% старых точек, чтобы не сдвигать массив на каждой точке
        const int n = tr.size() - maxPoints + qMax(1, maxPoints / 10);
        tr.xyz.remove(0, n * 3);
        if (cached)
            tr.projected.remove(0, n * 3);
    }
    tr.xyz << x << y << z;
    if (cached) {
        const Vec p = worldProjection.project(Vec(x, y, z));
        tr.projected << float(p.x) << float(p.y) << float(p.z);
    }
}
void view3DArea::setGrid(bool value)
{
    grid=value;
}
void view3DArea::setSky(bool value)
{
    sky=value;
}
void view3DArea::setImagery(bool value)
{
    streamer->setImagery(value);
    terrainImagery = value;
    refreshGlobeTiles();
}
void view3DArea::setSmoothing(bool value)
{
    net.smoothing = value;
}
void view3DArea::setStaleTimeout(int seconds)
{
    staleTimeoutSec = seconds;
}
void view3DArea::setRecording(bool value)
{
    if(value)
    {
        QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/3DWorld";
        QDir().mkpath(dir);
        startRecording(dir + "/session_" +
                       QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss") + ".rec");
    }else
    {
        net.stopRecording();
        setting->setNetStatus(QString::fromUtf8("Запись остановлена"));
    }
}
void view3DArea::startRecording(const QString &fileName)
{
    if(net.startRecording(fileName, sceneClock.elapsed()))
        setting->setNetStatus(QString::fromUtf8("Запись: %1").arg(fileName));
    else
        setting->setNetStatus(QString::fromUtf8("Не удалось открыть %1").arg(fileName));
    setting->setRecordingChecked(net.isRecording());
}
void view3DArea::openPlayback()
{
    QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/3DWorld";
    QString fileName = QFileDialog::getOpenFileName(this, QString::fromUtf8("Запись сеанса"),
                                                    dir, "3DWorld session (*.rec)");
    if(fileName.isEmpty() == false)
        startPlayback(fileName);
}
void view3DArea::startPlayback(const QString &fileName)
{
    dataFromTXTFile = false;
    slotReset();
    trs.clear();
    if(net.loadPlayback(fileName))
    {
        playPosMs  = 0.0;
        playPaused = false;
        setting->setNetStatus(QString::fromUtf8("Воспроизведение: %1 (%2 с). P - пауза, [ ] - перемотка")
                              .arg(QFileInfo(fileName).fileName())
                              .arg(net.playbackDuration() / 1000.0, 0, 'f', 1));
    }else
        setting->setNetStatus(QString::fromUtf8("Не удалось прочитать запись %1").arg(fileName));
}
void view3DArea::setTerrainStreaming(bool value, double lat, double lon)
{
    terrainStreaming = value;
    if (value) {
        localTerrainMapSelected = false;
        if (npuTelemetry.hasPosition()) {
            lat = streamer->originLat();
            lon = streamer->originLon();
        }
        if (qAbs(lat - streamer->originLat()) < 1e-9 && qAbs(lon - streamer->originLon()) < 1e-9)
            streamer->clear();
        else
            streamer->setOrigin(lat, lon);
    } else {
        streamer->clear();
    }
}
void view3DArea::openTXTFile()
{
    dialog->exec();
}
void view3DArea::setFog(bool value)
{
    fog=value;
}
void view3DArea::setTerra(bool value)
{
    terra=value;
}
void view3DArea::setInfo(bool value)
{
    info=value;
}
void view3DArea::setMultTime(double value)
{
    multTime=value;
}
void view3DArea::setDensityFog(double value)
{
    dFog=value;
}
void view3DArea::setSizeScene(double value)
{
    minimumSceneRadius = value;
    update();
}
void view3DArea::setFreq(int freq)
{
    if(freq <= 0)
        return;
    //qDebug("catch\n");
    dt=((1.0/freq)*1000.0);
    setAnimationPeriod(dt);
    stopAnimation();
    startAnimation();
}
void view3DArea::setRotateMap(double value)
{
    rotMap=value;
    mapPlacementChanged();
}
void view3DArea::setOffsetMapX(double value)
{
    offsetMapX=value;
    mapPlacementChanged();
}

void view3DArea::setOffsetMapZ(double value)
{
    offsetMapZ=value;
    mapPlacementChanged();
}

void view3DArea::setILS(bool value)
{
    ils=value;
}
void view3DArea::setVertical(bool value)
{
    vertLine=value;
}
void view3DArea::parserTXTFile()
{
    QStringList list=(stream->readAll()).split("\n",QString::SkipEmptyParts);

    rows.clear();
    for(long i=0;i<list.size();i++)
    {
        TDataRow row;
        QStringList tempList=list[i].trimmed().split("\t",QString::SkipEmptyParts);
        // в строке должно быть 9 столбцов: код, масштаб, время, x, y, z, psi, tan, gamma
        if(tempList.size() < 9)
            continue;
        //! код, б/р
        row.code=   tempList[0].toInt();
        //! масштаб, б/р
        row.scale=  tempList[1].toFloat();
        //! время, сек
        row.time=   tempList[2].toFloat();
        //! цвет
        //! считывание координат, м
        row.x_g=    tempList[3].toFloat();
        row.y_g=    tempList[4].toFloat();
        row.z_g=    tempList[5].toFloat();
        //! считывание углов ориентации объекта, град
        row.psi=    gradToRadian(tempList[6].toFloat());
        row.tan=    gradToRadian(tempList[7].toFloat());
        row.gamma=  gradToRadian(tempList[8].toFloat());
        rows.push_back(row);
    }
}

void view3DArea::slotAccepted()
{
    QStringList list=dialog->selectedFiles();
    if(list.isEmpty() == false)
        loadTXTFile(list[0]);
}
void view3DArea::loadTXTFile(const QString &fileName)
{
    file->close();
    file->setFileName(fileName);
    if (!file->open(QIODevice::ReadOnly | QIODevice::Text))
    {
        QMessageBox::warning(this, tr("3DWorld"),
                             tr("Can't open file %1").arg(fileName));
        return;
    }
    stream->setDevice(file);

    parserTXTFile();
    file->close();
    // для интерполяции нужно минимум две точки
    if(rows.size() < 2)
    {
        QMessageBox::warning(this, tr("3DWorld"),
                             tr("File does not contain enough data rows"));
        dataFromTXTFile = false;
        return;
    }

    globalCount     = 0;
    dataFromTXTFile = true;
    net.setSizeObj(1);
    if (rows.first().code == NpuTelemetry::aircraftModelCode) {
        vecCameraInTargetSystem = glm::vec3(-23.0f, 8.0f, 20.0f);
        setCameraToObject(0);
    } else {
        refreshCameraObject();
    }
    slotReset();
    globalTime=rows[0].time;
}
void view3DArea::readAllModels()
{
    //! описание моделей: код объекта, файл, реальная длина модели, м
    //! (0 - размеры в файле уже заданы в метрах)
    struct TModelInfo
    {
        int code;
        const char *file;
        QString name;
        float length;
    };
    const TModelInfo models[] = {
        {NpuTelemetry::aircraftModelCode, ":/aircraft/npu.obj", tr("Самолёт-амфибия НПУ"), 0.0f},
        {105, "libs/cone.obj",  tr("Конус"), 0.0f},
        {101, "libs/f15.obj",   QStringLiteral("F-15"), 19.4f},
        {102, "libs/f15.obj",   QStringLiteral("F-15"), 19.4f},
        {106, "libs/il76.obj",  tr("Ил-76"), 0.0f},
        {107, "libs/ship.obj",  tr("Судно"), 0.0f},
        {108, "libs/car.obj",   tr("Автомобиль"), 0.0f},
        {109, "libs/truck.obj", tr("Грузовик"), 0.0f},
    };

    list3DObj.clear();
    for(const TModelInfo &info : models)
    {
        T3DObject obj;
        obj.code            = info.code;
        obj.name            = info.name;
        obj.displayList     = 0;
        obj.transparentList = 0;
        obj.scale           = 1.0f;
        obj.radius          = 1.0f;
        list3DObj.push_back(obj);
    }
    for(int i = 0; i < list3DObj.size(); i++)
    {
        T3DObject &obj = list3DObj[i];
        const QString path = obj.code == NpuTelemetry::aircraftModelCode
            ? QString::fromLatin1(models[i].file) : findDataFile(models[i].file);
        bool loaded = false;
        if (obj.code == NpuTelemetry::aircraftModelCode) {
            QFile geometry(path);
            QFile palette(QStringLiteral(":/aircraft/npu.mtl"));
            if (geometry.open(QIODevice::ReadOnly) && palette.open(QIODevice::ReadOnly)) {
                std::istringstream model(geometry.readAll().toStdString());
                std::istringstream materials(palette.readAll().toStdString());
                loaded = obj.file.LoadEmbedded(model, materials);
            }
        } else {
            loaded = obj.file.LoadFile(path.toStdString());
        }
        if (!loaded || obj.file.LoadedMaterials.empty())
            qWarning("3DWorld: %s — %s", qPrintable(path),
                     loaded ? "no materials, using neutral paint" : "cannot load model");
        if (loaded && obj.code == NpuTelemetry::aircraftModelCode)
            obj.wheelContacts = wheelContacts(obj.file);
        // радиус описанной сферы - для отсечения невидимых объектов
        for(const objl::Vertex &v : obj.file.LoadedVertices)
            obj.radius = qMax(obj.radius, glm::length(v.Position));
        if(!loaded || models[i].length <= 0.0f)
            continue;
        // масштаб по длине модели вдоль продольной оси X
        float minX = 0.0f, maxX = 0.0f;
        bool first = true;
        for(const objl::Vertex &v : obj.file.LoadedVertices)
        {
            if(first || v.Position.x < minX) minX = v.Position.x;
            if(first || v.Position.x > maxX) maxX = v.Position.x;
            first = false;
        }
        if(maxX - minX > 1e-6f)
            obj.scale = models[i].length / (maxX - minX);
    }
}

void view3DArea::init()
{
    glFunc = context()->versionFunctions<QOpenGLFunctions_3_2_Compatibility>();
    glFunc->initializeOpenGLFunctions();

    readAllModels();
    // текстура облаков
    skyView.init();
#ifdef USE_3DMODEL

    setAxisIsDrawn(false);
    setFPSIsDisplayed(false);
    //setFullScreen(true);
#endif
    // период анимации (раньше не устанавливался - работал период QGLViewer 40 мс)
    setAnimationPeriod(dt);
    frameClock.start();
    // открыть рельеф по умолчанию
    // (если карта уже не запрошена из командной строки)
    if(terrain->isRequested() == false)
        terrain->openTerrainMap("defaultTerrain.asc");
    this->setBackgroundColor(QColor(81,168,255));
    setSceneRadius(initialSceneRadius);
    //установить период анимации
    //setAnimationPeriod(PERIOD_ANIMATION);
    startAnimation();
    camera()->setFieldOfView(gradToRadian(45));
    camera()->setZNearCoefficient(defaultNearCoefficient);
    // начальное положение камеры: обзор сцены сверху-сбоку
    camera()->setPosition(Vec(-initialSceneRadius * 0.6, initialSceneRadius * 0.4, initialSceneRadius * 0.6));
    camera()->setUpVector(Vec(0.0, 1.0, 0.0));
    camera()->lookAt(Vec(0.0, 0.0, 0.0));

//    GLenum li=GL_LIGHT1;
//    GLfloat pos[] = {1.0, 1.0, 0.0, 0.0};

//    glEnable(li);
//    glLightfv(li, GL_POSITION, pos);

}

void view3DArea::paintGL()
{
    // время сцены: реальные часы или позиция воспроизведения записи
    qint64 nowMs;
    if(net.isPlaying())
    {
        nowMs = qint64(playPosMs);
        net.advancePlayback(nowMs);
        if(dataFromTXTFile == false)
            globalTime = net.synch_time;
    }else
    {
        nowMs = sceneClock.elapsed();
        if(net.checkDatagrams(nowMs)==true && dataFromTXTFile == false)
            globalTime = net.synch_time;
        receiveNpuPosition(nowMs);
    }
    if(dataFromTXTFile == false)
    {
        // плавное движение между пакетами
        net.updateDisplay(nowMs);
        // удаление объектов, от которых давно нет данных
        const QList<int> removed = net.removeStale(nowMs, qint64(staleTimeoutSec) * 1000);
        for(int id : removed)
            trs.remove(id);
    }
    // список объектов мог измениться - обновим объект, к которому привязана камера
    refreshCameraObject();
    // если модель передает географическую точку начала координат (рад),
    // подгружаемый рельеф привязывается к ней
    if(terrainStreaming && !npuTelemetry.active() && !net.getVehicleObj()->isEmpty())
    {
        const TSendVehicleVisSimple &first = net.getVehicleObj()->first();
        if(first.fi0_geo != 0.0 || first.lam0_geo != 0.0)
            streamer->setOrigin(radianToGrad(first.fi0_geo), radianToGrad(first.lam0_geo));
    }


    updateWorldProjection();
    cameraToObject();
    updateFlightDisplay();
    if (globe && globe->isVisible()) {
        updateGlobePosition();
        if (!drawingRegionalFrame)
            return;
    }

    updateSceneBounds();
    QGLViewer::paintGL();
}

void view3DArea::updateSceneBounds()
{
    Camera *view = camera();
    sceneCameraChart = worldProjection.unproject(view->position());
    const double ground = groundSurface(sceneCameraChart.x, sceneCameraChart.z);
    const double clearance = qMax(0.0, sceneCameraChart.y - ground);
    const double groundRadius = FullereneGrid::earthRadius;
    const double height = qMax(0.0, sceneCameraChart.y);
    sceneHorizon = std::sqrt(height * (2.0 * groundRadius + height));
    const double horizonArc = groundRadius * std::atan2(sceneHorizon, groundRadius);

    if (view->type() == Camera::ORTHOGRAPHIC) {
        GLdouble halfWidth, halfHeight;
        view->getOrthoWidthHeight(halfWidth, halfHeight);
        terrainFootprint = 2.0 * qMax(halfWidth, halfHeight);
    } else {
        const double fov = qMax(view->fieldOfView(), view->horizontalFieldOfView());
        terrainFootprint = 2.0 * std::tan(fov / 2.0) * clearance;
    }

    const Vec pivot = view->pivotPoint();
    const Vec groundUnderCamera = worldProjection.project(Vec(sceneCameraChart.x, ground, sceneCameraChart.z));
    if (view->sceneCenter() != groundUnderCamera) {
        view->setSceneCenter(groundUnderCamera);
        view->setPivotPoint(pivot);
    }

    const auto *object = cameraToThisObj;
    const Vec target = object ? worldProjection.project(Vec(object->cg_x, object->cg_y, object->cg_z)) : pivot;
    const double radius = std::max({1000.0, minimumSceneRadius, 1.10 * horizonArc, terrainFootprint * 0.5,
                                    (view->position() - pivot).norm(), (view->position() - target).norm()});
    if (radius != sceneRadius())
        setSceneRadius(radius);

    // Fit the far plane around the ground and the pivot. Keep the near plane close
    // enough for the aircraft and nearby terrain even when the horizon is far away.
    const double centerDepth = std::abs(view->cameraCoordinatesOf(groundUnderCamera).z);
    const double farDepth = 1.10 * std::hypot(radius, height);
    const double clipExtent = qMax(centerDepth + 1.0, farDepth - centerDepth);
    view->setZClippingCoefficient(clipExtent / radius);
    double nearDepth = qMin(defaultNearCoefficient * (centerDepth + clipExtent), qMax(0.1, clearance * 0.25));
    const double targetDepth = -view->cameraCoordinatesOf(target).z;
    if (object && view->type() == Camera::PERSPECTIVE) {
        const auto *model = findObjByCode(object->code);
        const double modelRadius = model ? model->radius * model->scale * (dataFromTXTFile ? txtScale : 1.0f) : 0.0;
        if (targetDepth + modelRadius > 0.0)
            nearDepth = qMin(nearDepth, qMax(0.1, (targetDepth - modelRadius) * 0.5));
    } else {
        nearDepth = qMin(nearDepth, qMax(0.1, targetDepth * 0.25));
    }
    view->setZNearCoefficient(nearDepth / clipExtent);
}

void view3DArea::updateWorldProjection()
{
    double latitude = streamer->originLat(), longitude = streamer->originLon();
    if (!terrainStreaming && !npuTelemetry.hasPosition() && terrain->loadCompleate) {
        const TASCII_MAP &map = *terrain->mapH;
        latitude = map.yllcorner + (map.nrows - 1) * map.cellsize / 2.0;
        longitude = map.xllcorner + (map.ncols - 1) * map.cellsize / 2.0;
    }
    const auto previous = worldProjection;
    if (worldProjection.setOrigin(latitude, longitude)) {
        terrainListVersion = -1;
        for (auto &track : trs)
            track.projected.clear();
        if (!cameraToThisObj) {
            const Vec chart = previous.unproject(camera()->position());
            const Vec pivot = previous.unproject(camera()->pivotPoint());
            camera()->setPosition(worldProjection.project(chart));
            camera()->setPivotPoint(worldProjection.project(pivot));
        }
    }
}

void view3DArea::mapPlacementChanged()
{
    terrainListVersion = -1;
    streamer->setMapPlacement(rotMap, offsetMapX, offsetMapZ);
    update();
}

void view3DArea::emitProjected(const Vec &chart) const
{
    const Vec p = worldProjection.project(chart);
    glVertex3d(p.x, p.y, p.z);
}

void view3DArea::draw()
{
    const double d = sceneRadius();
    glDisable(GL_LIGHTING);
    updateObservation();
    ////////////////////////////////////////////////
    GLfloat fogColor[4];//= {0.1f, 0.1f, 0.5f, 1.0f}; // Цвет тумана

    QColor c(81,168,255);
    //QColor c(Qt::cyan);
    fogColor[0] = c.redF();
    fogColor[1] = c.greenF();
    fogColor[2] = c.blueF();
    fogColor[3] = 1.0;
    if(sky == true)
    {
        // при отрисовке неба туман совпадает с цветом горизонта
        glm::vec3 horizon = skyView.skyColor(0.0f, camera()->position().y);
        fogColor[0] = horizon.r;
        fogColor[1] = horizon.g;
        fogColor[2] = horizon.b;
    }

    if(fog == true)
    {
        glEnable(GL_FOG);               // Включает туман (GL_FOG)
        glFogi(GL_FOG_MODE, GL_LINEAR); // Выбираем тип тумана
        glFogfv(GL_FOG_COLOR, fogColor);// Устанавливаем цвет тумана
        glFogf(GL_FOG_DENSITY, dFog);   // Насколько густым будет туман
        glHint(GL_FOG_HINT, GL_NICEST); // Вспомогательная установка тумана
        glFogf(GL_FOG_START, d/2);      // Глубина, с которой начинается туман
        glFogf(GL_FOG_END, d);          // Глубина, где туман заканчивается.
    }else
    {
        glDisable(GL_FOG);
    }

    // отрисовка неба - фон для всей сцены
    if(sky == true)
        drawSky();
    // сначала трехмерная сцена с проверкой глубины, затем экранная символика
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glDisable(GL_BLEND);
    // отрисовка подстилающей поверхности
    if(terra == true)
        drawTerra();
    // отрисовка сетки
    if(grid == true)
        drawGrid(d);
    // отрисовка траектории
    drawTrajectory();
#ifdef USE_3DMODEL
    // отрисовка трехмерных объектов
    drawSolidObjects();
#endif
    drawVecLine();
    // облака полупрозрачные - рисуются после непрозрачных объектов
    if(sky == true)
        drawClouds();
    // отрисовка ИЛС
    if(ils == true)
        drawILS();
    drawStateLine(d);
}
void view3DArea::drawGrid(double d)
{
    glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT);
    glDisable(GL_LIGHTING);
    glColor3f(1.0f, 1.0f, 1.0f);
    constexpr int subdivisions = 24;
    const double step = d / SIZE_GRID;
    const double north = step * std::round(sceneCameraChart.x / step);
    const double east = step * std::round(sceneCameraChart.z / step);
    for (int line = -SIZE_GRID; line <= SIZE_GRID; ++line) {
        const double offset = step * line;
        glBegin(GL_LINE_STRIP);
        for (int i = 0; i <= subdivisions; ++i)
            emitProjected(Vec(north + d * (2.0 * i / subdivisions - 1.0), 1.0, east + offset));
        glEnd();
        glBegin(GL_LINE_STRIP);
        for (int i = 0; i <= subdivisions; ++i)
            emitProjected(Vec(north + offset, 1.0, east + d * (2.0 * i / subdivisions - 1.0)));
        glEnd();
    }
    glPopAttrib();
}

double view3DArea::groundSurface(double x, double z, bool *hasElevation) const
{
    if (hasElevation)
        *hasElevation = false;
    if (!terra)
        return 0.0;

    const Vec point = terrainCoordinates(Vec(x, 0.0, z), rotMap, offsetMapX, offsetMapZ);
    double height;
    if (terrainStreaming) {
        const bool found = streamer->groundHeight(point.x, point.z, height, hasElevation == nullptr);
        if (hasElevation)
            *hasElevation = found;
        return found ? height : 0.0;
    }

    if (!terrain->loadCompleate)
        return 0.0;
    const TASCII_MAP &map = *terrain->mapH;
    const TerrainGridPlacement grid = localTerrainMapSelected && npuTelemetry.hasPosition()
        ? placeTerrainGrid(map, *streamer) : TerrainGridPlacement{};
    const QVector3D &nw = map.dataVectors.first().first();
    const QVector3D &se = map.dataVectors.last().last();
    if (se.z() <= nw.z() || nw.x() <= se.x())
        return 0.0;
    const double col = ((point.z - grid.z) / grid.eastScale - nw.z()) / (se.z() - nw.z()) * (map.ncols - 1);
    const double row = (nw.x() - (point.x - grid.x)) / (nw.x() - se.x()) * (map.nrows - 1);
    if (row < 0.0 || col < 0.0 || row > map.nrows - 1 || col > map.ncols - 1)
        return 0.0;
    const int i = qMin(int(row), int(map.nrows - 2)), j = qMin(int(col), int(map.ncols - 2));
    const double u = col - j, v = row - i;
    const double a = map.data[i][j], b = map.data[i][j + 1];
    const double c = map.data[i + 1][j], d = map.data[i + 1][j + 1];
    if (hasElevation) {
        const double lat = map.yllcorner + (map.nrows - 1 - row) * map.cellsize;
        const double lon = map.xllcorner + col * map.cellsize;
        *hasElevation = terrain->elevationAt(lat, lon).has_value();
    }
    return u + v <= 1.0 ? a + u * (b - a) + v * (c - a)
                         : d + (1.0 - u) * (c - d) + (1.0 - v) * (b - d);
}

void view3DArea::drawTrajectory()
{
    constexpr GLubyte red = 76, green = 200, blue = 241;
    const auto trailAlpha = [](int index, int size) {
        const float fraction = float(index) / qMax(1, size - 1);
        return GLubyte(45 + 175 * sqrtf(fraction));
    };
    glPushAttrib(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT);
    glDisable(GL_LIGHTING);
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_LINE_SMOOTH);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glLineWidth(1.35f);
    int count = 0;
    if (dataFromTXTFile) {
        count = rows.size();
        glBegin(GL_LINE_STRIP);
        for (int i = 0; i < count; ++i) {
            const TDataRow &row = rows[i];
            glColor4ub(red, green, blue, trailAlpha(i, count));
            emitProjected(Vec(row.x_g, row.y_g, row.z_g));
        }
        glEnd();
    } else {
        QVector<GLubyte> colors;
        glEnableClientState(GL_VERTEX_ARRAY);
        glEnableClientState(GL_COLOR_ARRAY);
        for (TTrajectory &tr : trs) {
            const int size = tr.size();
            if (size < 2)
                continue;
            if (tr.projected.size() != tr.xyz.size()) {
                tr.projected.clear();
                tr.projected.reserve(tr.xyz.size());
                for (int i = 0; i < tr.xyz.size(); i += 3) {
                    const Vec p = worldProjection.project(Vec(tr.xyz[i], tr.xyz[i + 1], tr.xyz[i + 2]));
                    tr.projected << float(p.x) << float(p.y) << float(p.z);
                }
            }
            colors.resize(size * 4);
            GLubyte *color = colors.data();
            for (int i = 0; i < size; ++i) {
                *color++ = red;
                *color++ = green;
                *color++ = blue;
                *color++ = trailAlpha(i, size);
            }
            glVertexPointer(3, GL_FLOAT, 0, tr.projected.constData());
            glColorPointer(4, GL_UNSIGNED_BYTE, 0, colors.constData());
            glDrawArrays(GL_LINE_STRIP, 0, size);
            count += size;
        }
        glDisableClientState(GL_COLOR_ARRAY);
        glDisableClientState(GL_VERTEX_ARRAY);
    }
    glPopAttrib();

    if ((groundTrack || vertLine) && count > 0) {
        // Ограничиваем число проб поверхности при длинных записях и множестве бортов.
        const int stride = qMax(1, (count + 5999) / 6000);
        const double spacing = qMax(8.0, width() * 0.01);
        QHash<quint64, QVector<Vec>> guideLocations;
        QVector<Vec> guides;
        auto cellKey = [](int x, int y) {
            return (quint64(quint32(x)) << 32) | quint32(y);
        };
        auto addGuide = [&](const Vec &point, double ground) {
            if (point.y <= ground + 2.0)
                return;
            const Vec screen = camera()->projectedCoordinatesOf(worldProjection.project(point));
            if (!std::isfinite(screen.x) || !std::isfinite(screen.y) || !std::isfinite(screen.z) ||
                screen.z < 0.0 || screen.z > 1.0 || screen.x < -spacing || screen.x > width() + spacing ||
                screen.y < -spacing || screen.y > height() + spacing)
                return;
            const int cx = int(floor(screen.x / spacing)), cy = int(floor(screen.y / spacing));
            const Vec foot = camera()->projectedCoordinatesOf(worldProjection.project(Vec(point.x, ground, point.z)));
            if (!std::isfinite(foot.x) || !std::isfinite(foot.y))
                return;
            // Соседние проходы практически по той же линии не удваивают отвесы на экране.
            for (int y = cy - 1; y <= cy + 1; ++y)
                for (int x = cx - 1; x <= cx + 1; ++x)
                    for (const Vec &previous : guideLocations.value(cellKey(x, y)))
                        if (hypot(previous.x - screen.x, previous.y - screen.y) < spacing &&
                            fabs(previous.z - foot.y) < spacing)
                            return;

            guideLocations[cellKey(cx, cy)].append(Vec(screen.x, screen.y, foot.y));
            guides << Vec(point.x, ground + 1.5, point.z) << point;
        };
        auto project = [&](int size, auto pointAt) {
            if (size == 0)
                return;
            if (groundTrack) {
                glBegin(GL_LINE_STRIP);
                Vec previous = pointAt(0);
                for (int i = 0;; i = qMin(i + stride, size - 1)) {
                    const Vec point = pointAt(i);
                    const int pieces = int(qBound(1.0, ceil(hypot(point.x - previous.x, point.z - previous.z) / 90.0), 8.0));
                    for (int j = 1; j <= pieces; ++j) {
                        const Vec sample = previous + (point - previous) * (double(j) / pieces);
                        emitProjected(Vec(sample.x, groundSurface(sample.x, sample.z) + 1.5, sample.z));
                    }
                    previous = point;
                    if (i == size - 1)
                        break;
                }
                glEnd();
            }
            if (vertLine) {
                for (int i = 0; i < size; i += 5 * stride) {
                    const Vec point = pointAt(i);
                    addGuide(point, groundSurface(point.x, point.z));
                }
            }
        };

        glPushAttrib(GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT);
        glDisable(GL_LIGHTING);
        glDisable(GL_TEXTURE_2D);
        glLineWidth(2.0f);
        glColor3f(1.0f, 0.76f, 0.19f);
        if (dataFromTXTFile) {
            project(rows.size(), [&](int i) {
                return Vec(rows[i].x_g, rows[i].y_g, rows[i].z_g);
            });
        } else {
            for (const TTrajectory &tr : trs) {
                project(tr.size(), [&](int i) {
                    const float *p = tr.xyz.constData() + i * 3;
                    return Vec(p[0], p[1], p[2]);
                });
            }
        }
        glLineWidth(1.0f);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glColor4f(0.52f, 0.86f, 0.56f, 0.68f);
        glBegin(GL_LINES);
        for (const Vec &point : guides)
            emitProjected(point);
        glEnd();
        glPopAttrib();
    }
    glColor3f(1.0f, 1.0f, 1.0f);
}

void view3DArea::animate()
{
    // время сцены идет по реальным часам: не зависит от частоты кадров
    // и не отстает, если кадр отрисовывался дольше периода анимации
    const double elapsedSec = frameClock.restart() * 0.001;
    const double frameSec = qBound(0.0, elapsedSec, 0.25);
    const AircraftControls &target = manualAircraft ? previewControls : npuTelemetry.controls();
    const qint64 now = sceneClock.elapsed();
    const bool live = !net.isPlaying() && !dataFromTXTFile && npuTelemetry.isCurrent(now);
    aircraftControls.rpm = manualAircraft ? previewControls.rpm : live ? npuTelemetry.propellerRpm(now) : 0.0f;
    const double propellerTravel = 6.0 * aircraftControls.rpm * elapsedSec;
    propellerPhase = std::fmod(propellerPhase + propellerTravel, 360.0);
    // При большом угловом шаге три лопасти дают стробоскопический эффект.
    propellerBlurred = aircraftControls.rpm >= 360.0f || propellerTravel >= 48.0;
    auto advance = [frameSec](float &value, float desired, float speed) {
        const float maxStep = float(frameSec) * speed;
        value += qBound(-maxStep, desired - value, maxStep);
    };
    advance(aircraftControls.gear, target.gear, 0.65f);
    advance(aircraftControls.flaps, target.flaps, 35.0f);
    advance(aircraftControls.aileron, target.aileron, 110.0f);
    advance(aircraftControls.elevator, target.elevator, 110.0f);
    advance(aircraftControls.rudder, target.rudder, 100.0f);
    //! счетчик времени, сек
    globalTime=globalTime+frameSec*multTime;
    // продвижение воспроизведения записи (множитель времени - скорость)
    if(net.isPlaying() && playPaused == false)
    {
        playPosMs += frameSec * multTime * 1000.0;
        if(playPosMs >= net.playbackDuration())
        {
            playPosMs  = net.playbackDuration();
            playPaused = true;
        }
    }
    globalTimeDebug=globalTimeDebug+frameSec*multTime;
    //! если данные загружены из файла
    if(dataFromTXTFile==true && rows.size() >= 2)
    {
        // по окончании данных начинаем воспроизведение сначала
        if(globalTime>=(rows.back().time) || globalTime<rows.first().time)
        {
            globalCount=0;
            globalTime=rows.first().time;
            slotReset();
        }

        int index = searchTimeInterval(globalTime);
        // индекс правой границы интервала: [index-1; index]
        if(index < 1)
            index = (index == 0) ? 1 : rows.size() - 1;
        //! записываем параметры
        QVector<TSendVehicleVisSimple> *list = net.getVehicleObj();
        TSendVehicleVisSimple *solid = &((*list)[0]);
        solid->code = rows[index].code;
        txtScale    = rows[index].scale > 0.0f ? rows[index].scale : 1.0f;
        // скорость на текущем интервале файла
        {
            const TDataRow &r0 = rows[index-1], &r1 = rows[index];
            const double dtRow = r1.time - r0.time;
            const glm::vec3 d(r1.x_g - r0.x_g, r1.y_g - r0.y_g, r1.z_g - r0.z_g);
            txtSpeed = dtRow > 1e-9 ? glm::length(d) / dtRow : 0.0;
        }


        //! эти параметры нужно прогнать через блок интерполяции
        solid->cg_x = linearInterpolation(globalTime,
                                      rows[index].x_g,
                                      rows[index-1].x_g,
                                      rows[index].time,
                                      rows[index-1].time);

        solid->cg_y = linearInterpolation(globalTime,
                                      rows[index].y_g,
                                      rows[index-1].y_g,
                                      rows[index].time,
                                      rows[index-1].time);

        solid->cg_z = linearInterpolation(globalTime,
                                      rows[index].z_g,
                                      rows[index-1].z_g,
                                      rows[index].time,
                                      rows[index-1].time);

        solid->psi = linearInterpolation(globalTime,
                                       rows[index].psi,
                                       rows[index-1].psi,
                                       rows[index].time,
                                       rows[index-1].time);

        solid->tan=linearInterpolation(globalTime,
                                       rows[index].tan,
                                       rows[index-1].tan,
                                       rows[index].time,
                                       rows[index-1].time);

        solid->gamma=linearInterpolation(globalTime,
                                         rows[index].gamma,
                                         rows[index-1].gamma,
                                         rows[index].time,
                                         rows[index-1].time);

        //! заполнение траектории
        appendTrajectoryPoint(0, solid->cg_x, solid->cg_y, solid->cg_z);
    }else
    {
        // точки траекторий сетевых объектов - раз в TRAJECTORY_PERIOD секунд
        trajectoryTimer += frameSec;
        if(trajectoryTimer >= TRAJECTORY_PERIOD)
        {
            trajectoryTimer = 0.0;
            QVector<TSendVehicleVisSimple> *list = net.getVehicleObj();
            for(const auto &i:*list)
            {
                appendTrajectoryPoint(i.id, i.cg_x, i.cg_y, i.cg_z);
            }
        }
    }

    horFilter->refresh();
    verFilter->refresh();
    // отправка органов управления
    if(horFilter->delta()>10e-3 || verFilter->delta()>10e-3)
    {
        if (cameraToThisObj != nullptr && cameraToThisObj->id != NpuTelemetry::aircraftId)
        {
            float x = horFilter->curValue();
            float y = verFilter->curValue();

            stick.gamma_rus = x;
            stick.tan_rus   = y;
            stick.rud       = 0;
            stick.idObj     = cameraToThisObj->id;
            net.sendData(CONTROL_STICK,(char*)&stick,sizeof(TControlStick));
        }
    }
}

T3DObject* view3DArea::findObjByCode(int code)
{
    for(int i = 0;i < list3DObj.size();i++)
    {
        if(list3DObj[i].code == code)
            return &list3DObj[i];
    }
    return nullptr;
}
int view3DArea::searchTimeInterval(double time)
{
    for(int i = 0;i < rows.size();i++)
    {
        if(rows[i].time > time)
        {
           return i;
        }
    }
    return -1;
}
void view3DArea::drawArrayObjects()
{
//    QVector<TSendArrayVisSimple> *list = net.getArrayObj();
//    for(auto i: *list)
//    {
//        TSendArrayVisSimple *array = &((*list)[i]);
//        TSendVehicleVisSimple *solidCenter = &(list->first());
//        objl::Loader *model = 0;
//        if(findObjByCode(solid->code) != 0)
//            model = &(findObjByCode(solid->code)->file);
//        if(model != 0)
//        {
//        for (size_t j = 0; j<i.num; j++)
//        {
//            convertSphereToDekart(solidCenter->lam0_geo,
//                                  solidCenter->fi0_geo,
//                                  solid->lam_geo,
//                                  solid->fi_geo,
//                                  solid->cg_x,
//                                  solid->cg_z);
//            drawObject(model,
//                       solid->cg_x,
//                       solid->cg_y,
//                       solid->cg_z,
//                       solid->psi,
//                       solid->gamma,
//                       solid->tan);
//        }
//        }
//    }
}

void view3DArea::drawTestSolidObj()
{
    objl::Loader *model = nullptr;
    TSendVehicleVisSimple solid;
    memset((void*)&solid,0,sizeof(solid));
    if( findObjByCode(101) != nullptr)
        model = &(findObjByCode(101)->file);
    if(model == nullptr)
        return;

//    drawObject(model,
//               solid.cg_x,
//               solid.cg_y,
//               solid.cg_z,
//               solid.psi,
//               solid.gamma,
//               solid.tan);
}
bool view3DArea::objectVisible(const glm::vec3 &p, float r, float &pixelRadius)
{
    const Vec c = camera()->cameraCoordinatesOf(worldProjection.project(Vec(p.x, p.y, p.z)));
    // камера смотрит вдоль -z
    const double depth = -c.z;
    if(depth < -r)
        return false;
    const double tanV = tan(camera()->fieldOfView() / 2.0);
    const double tanH = tan(camera()->horizontalFieldOfView() / 2.0);
    const double d = qMax(depth, 1e-3);
    if(fabs(c.x) - r > d * tanH || fabs(c.y) - r > d * tanV)
        return false;
    pixelRadius = float(r / d * (height() / 2.0) / tanV);
    return true;
}
void view3DArea::drawSolidObjects()
{
    QVector<TSendVehicleVisSimple> *list = net.getVehicleObj();
    if(list->isEmpty())
        return;
    // уровни отображения: крупные на экране объекты - полной моделью
    // (не более MAX_FULL_MODELS ближайших), мелкие - метками-точками
    const int   MAX_FULL_MODELS = 64;
    const float FULL_MODEL_PIXELS = 6.0f;
    struct TCandidate {int idx; float pixels; float scale;};
    QVector<TCandidate> full;
    // метки: x, y, z, размер точки
    QVector<float> marks;
    for(int idx = 0; idx < list->size(); idx++)
    {
        const TSendVehicleVisSimple &i = (*list)[idx];
        T3DObject *model = findObjByCode(i.code);
        const bool hasModel = model != nullptr && model->file.LoadedMeshes.empty() == false;

        // при воспроизведении файла учитываем масштаб из файла
        float scale = hasModel ? model->scale : 1.0f;
        if(dataFromTXTFile == true && idx == 0)
            scale *= txtScale;
        const float r = hasModel ? model->radius * scale : 10.0f;
        const glm::vec3 p(i.cg_x, i.cg_y, i.cg_z);

        float pixelRadius = 0.0f;
        if(objectVisible(p, r, pixelRadius) == false)
            continue;
        if(hasModel && pixelRadius >= FULL_MODEL_PIXELS)
        {
            full.append({idx, pixelRadius, scale});
            continue;
        }
        // объект, к которому привязана камера, изнутри не рисуем меткой
        if(idx == cameraToObjIndex && hasModel == false)
            continue;
        marks << p.x << p.y << p.z << qBound(3.0f, pixelRadius * 1.5f, 9.0f);
    }
    // ближайшие (самые крупные на экране) - полными моделями, остальные - метками
    std::sort(full.begin(), full.end(),
              [](const TCandidate &a, const TCandidate &b) {return a.pixels > b.pixels;});
    for(int k = 0; k < full.size(); k++)
    {
        const TSendVehicleVisSimple &i = (*list)[full[k].idx];
        if(k >= MAX_FULL_MODELS)
        {
            marks << i.cg_x << i.cg_y << i.cg_z << 9.0f;
            continue;
        }
        drawObject(findObjByCode(i.code),
                   i.cg_x,
                   i.cg_y,
                   i.cg_z,
                   i.psi,
                   i.gamma,
                   i.tan,
                   full[k].scale);
    }
    if(marks.isEmpty() == false)
    {
        glPushAttrib(GL_ENABLE_BIT | GL_POINT_BIT | GL_CURRENT_BIT);
        glDisable(GL_LIGHTING);
        glEnable(GL_POINT_SMOOTH);
        glColor3f(1.0f, 0.9f, 0.3f);
        // точки группируются по размеру (glPointSize нельзя менять внутри glBegin)
        for(int size = 3; size <= 9; size += 2)
        {
            glPointSize(float(size));
            glBegin(GL_POINTS);
            for(int k = 0; k + 3 < marks.size(); k += 4)
            {
                const int sz = int(marks[k + 3]);
                if(sz >= size && sz < size + 2)
                    emitProjected(Vec(marks[k], marks[k + 1], marks[k + 2]));
            }
            glEnd();
        }
        glPopAttrib();
    }
}

void view3DArea::compileObject(T3DObject *obj)
{
    const bool aircraft = obj->code == NpuTelemetry::aircraftModelCode;
    // если модель содержит несколько уровней детализации (части с именами
    // lod0, lod1, ...), рисуем только самый детальный - иначе они
    // накладываются друг на друга
    int minLod = -1;
    for(const objl::Mesh &mesh : obj->file.LoadedMeshes)
    {
        QString name = QString::fromStdString(mesh.MeshName).toLower();
        if(name.startsWith("lod"))
        {
            int lod = name.mid(3, 1).toInt();
            if(minLod < 0 || lod < minLod)
                minLod = lod;
        }
    }
    // непрозрачные части - в первый список, прозрачные (d < 1) - во второй
    for(int pass = 0; pass < 2; pass++)
    {
        GLuint list = glGenLists(1);
        if(pass == 0)
            obj->displayList = list;
        else
            obj->transparentList = list;

        glNewList(list, GL_COMPILE);
        for(const objl::Mesh &curMesh : obj->file.LoadedMeshes)
        {
            QString name = QString::fromStdString(curMesh.MeshName).toLower();
            if(minLod >= 0 && name.startsWith("lod") && name.mid(3, 1).toInt() != minLod)
                continue;

            if (aircraft && std::any_of(std::begin(npuJoints), std::end(npuJoints),
                                        [&](const AircraftJoint &joint) {return belongsToJoint(name, joint);}))
                continue;
            const objl::Material &mat = curMesh.MeshMaterial;
            // d = 0 - значение по умолчанию, если прозрачность не задана в файле
            const float alpha = (mat.d > 0.0f && mat.d < 1.0f) ? mat.d : 1.0f;
            if((alpha < 1.0f) != (pass == 1))
                continue;

            drawModelMesh(curMesh, alpha, aircraft && navigationLights);
        }
        glEndList();
    }
    if (aircraft) {
        for (const AircraftJoint &joint : npuJoints) {
            const GLuint list = glGenLists(1);
            obj->animatedLists.append(list);
            glNewList(list, GL_COMPILE);
            for (const objl::Mesh &mesh : obj->file.LoadedMeshes) {
                const QString name = QString::fromStdString(mesh.MeshName);
                if (belongsToJoint(name, joint))
                    drawModelMesh(mesh, 1.0f, false);
            }
            glEndList();
        }
    }
}
void view3DArea::drawObject(T3DObject *obj,
                            double pos_x,
                            double pos_y,
                            double pos_z,
                            double psi_rad,
                            double gamma_rad,
                            double tan_rad,
                            float scale)
{
    glPushMatrix();
    glPushAttrib(GL_ENABLE_BIT | GL_LIGHTING_BIT | GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT);
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_TEXTURE_2D);
    glShadeModel(GL_SMOOTH);

    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    const bool npuAircraft = obj->code == NpuTelemetry::aircraftModelCode;
    // У прежних моделей могут встречаться грани с обратным порядком вершин.
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, npuAircraft ? GL_FALSE : GL_TRUE);
    if (npuAircraft)
        glLightModeli(GL_LIGHT_MODEL_LOCAL_VIEWER, GL_TRUE);

    // направленный источник света - солнце
    const Vec &sun = sceneSun;
    GLfloat pos[] = {float(sun.x), float(sun.y), float(sun.z), 0.0f};
    GLfloat ambLight[]  = {0.27f, 0.28f, 0.31f, 1.0f};
    GLfloat difLight[]  = {0.72f, 0.72f, 0.67f, 1.0f};
    GLfloat specLight[] = {0.6f, 0.6f, 0.6f, 1.0f};
    // Keep shaded surfaces readable in the visualization when the sun is below the horizon.
    const float light = 0.32f + 0.68f * skyView.daylight();
    const glm::vec3 tint = skyView.sunTint();
    const GLfloat ambient[] = {0.2f * light, 0.2f * light, 0.23f * light, 1.0f};
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
    for (int i = 0; i < 3; ++i) {
        ambLight[i] *= light;
        difLight[i] *= light * tint[i] * skyView.directSunlight();
        specLight[i] *= light * tint[i] * skyView.directSunlight();
    }

    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    glLightfv(GL_LIGHT0, GL_AMBIENT, ambLight);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, difLight);
    glLightfv(GL_LIGHT0, GL_SPECULAR, specLight);
    if (npuAircraft) {
        // Рассеянный свет неба и отражение земли сохраняют объём в тени.
        const Vec up = worldProjection.rotate(pos_x, pos_z, Vec(0, 1, 0));
        const Vec skyLightDirection = up * (0.75 + up * sun) - sun;
        const GLfloat skyDirection[] = {float(skyLightDirection.x), float(skyLightDirection.y),
                                        float(skyLightDirection.z), 0.0f};
        const GLfloat skyLight[] = {0.21f * light, 0.25f * light, 0.34f * light, 1.0f};
        const GLfloat groundDirection[] = {-float(up.x), -float(up.y), -float(up.z), 0.0f};
        const GLfloat groundLight[] = {0.15f * light, 0.14f * light, 0.12f * light, 1.0f};
        glEnable(GL_LIGHT1);
        glLightfv(GL_LIGHT1, GL_POSITION, skyDirection);
        glLightfv(GL_LIGHT1, GL_DIFFUSE, skyLight);
        glEnable(GL_LIGHT2);
        glLightfv(GL_LIGHT2, GL_POSITION, groundDirection);
        glLightfv(GL_LIGHT2, GL_DIFFUSE, groundLight);
    }

    Vec centered = worldProjection.project(Vec(pos_x, pos_y, pos_z));
    Quaternion basis;
    basis.setFromRotatedBasis(worldProjection.rotate(pos_x, pos_z, Vec(1, 0, 0)),
                              worldProjection.rotate(pos_x, pos_z, Vec(0, 1, 0)),
                              worldProjection.rotate(pos_x, pos_z, Vec(0, 0, 1)));
    if (aircraftControls.gear >= 0.999f && !obj->wheelContacts.isEmpty()) {
        const Quaternion attitude = basis * Quaternion(Vec(0, 1, 0), psi_rad)
                                          * Quaternion(Vec(0, 0, 1), tan_rad)
                                          * Quaternion(Vec(1, 0, 0), gamma_rad);
        double lift = 0.0;
        for (const Vec &contact : obj->wheelContacts) {
            const Vec wheel = worldProjection.unproject(centered + attitude.rotate(contact * scale));
            bool hasElevation = false;
            const double height = groundSurface(wheel.x, wheel.z, &hasElevation);
            if (hasElevation)
                lift = qMax(lift, height - wheel.y);
        }
        // Correct small contacts against the drawn terrain without moving the telemetry position.
        constexpr double maxGroundLift = 0.50;
        centered += basis.rotate(Vec(0, qMin(lift, maxGroundLift), 0));
    }
    glTranslated(centered.x, centered.y, centered.z);
    glMultMatrixd(basis.matrix());

    glRotated(radToGrad * psi_rad,0.0,1.0,0.0);
    glRotated(radToGrad * tan_rad,0.0,0.0,1.0);
    glRotated(radToGrad * gamma_rad,1.0,0.0,0.0);

    glScalef(scale, scale, scale);
    // при масштабировании нормали нужно нормировать заново
    glEnable(GL_NORMALIZE);

    // геометрия модели не меняется - формируем списки отображения один раз
    if(obj->displayList == 0)
        compileObject(obj);
    glCallList(obj->displayList);
    for (int i = 0; i < obj->animatedLists.size(); ++i) {
        const AircraftJoint &joint = npuJoints[i];
        const bool propeller = joint.control == &AircraftControls::rpm;
        const float value = aircraftControls.*(joint.control);
        if ((propeller && propellerBlurred) || (joint.retractable && value <= 0.001f))
            continue;
        const float angle = propeller ? float(propellerPhase)
                                      : joint.angleFactor * (joint.retractable ? 1.0f - value : value);
        glPushMatrix();
        glTranslatef(joint.pivot[0], joint.pivot[1], joint.pivot[2]);
        glRotatef(angle, joint.axis[0], joint.axis[1], joint.axis[2]);
        glTranslatef(-joint.pivot[0], -joint.pivot[1], -joint.pivot[2]);
        glCallList(obj->animatedLists[i]);
        glPopMatrix();
    }
    if (npuAircraft && navigationLights)
        drawNavigationLights(skyView.daylight());

    // прозрачные части (остекление) - с полупрозрачностью, без записи глубины
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDepthMask(GL_FALSE);
    glCallList(obj->transparentList);
    if (npuAircraft && propellerBlurred)
        drawPropellerBlur(skyView.daylight());

    glPopAttrib();
    glPopMatrix();
}
//! отрисовка ИЛС (HUD)
void view3DArea::drawILS()
{
    // HUD имеет смысл только для камеры, привязанной к объекту
    if (cameraToThisObj == nullptr || cameraUp || cameraToThisObj->code == NpuTelemetry::aircraftModelCode)
        return;

    THudData data;
    data.psi      = cameraToThisObj->psi;
    data.tan      = cameraToThisObj->tan;
    data.gamma    = cameraToThisObj->gamma;
    data.alfa     = cameraToThisObj->alfa;
    data.beta     = cameraToThisObj->beta;
    data.v        = cameraToThisObj->vc;
    data.vx       = cameraToThisObj->vc_x;
    data.vy       = cameraToThisObj->vc_y;
    data.vz       = cameraToThisObj->vc_z;
    data.altitude = cameraToThisObj->cg_y;
    data.ny       = cameraToThisObj->ny;
    const Vec center = worldProjection.project(Vec(cameraToThisObj->cg_x, cameraToThisObj->cg_y, cameraToThisObj->cg_z));
    data.position = glm::vec3(center.x, center.y, center.z);
    // при воспроизведении файла скорость считаем по точкам файла
    if(dataFromTXTFile == true)
        data.v = txtSpeed;

    // цели - все остальные объекты
    QVector<THudTarget> targets;
    QVector<TSendVehicleVisSimple> *list = net.getVehicleObj();
    for(const auto &i : *list)
    {
        if(i.id == cameraToThisObj->id)
            continue;
        THudTarget t;
        t.id       = i.id;
        const Vec point = worldProjection.project(Vec(i.cg_x, i.cg_y, i.cg_z));
        t.position = glm::vec3(point.x, point.y, point.z);
        targets.push_back(t);
    }
    hud.draw(this, data, targets);
}
void view3DArea::toggleFlightDisplay()
{
    if (!flightDisplay)
        flightDisplay = new FlightDisplay(this);
    if (flightDisplay->isVisible()) {
        flightDisplay->hide();
        return;
    }
    flightDisplay->show();
    updateFlightDisplay();
    flightDisplay->raise();
}

void view3DArea::updateFlightDisplay()
{
    if (!flightDisplay || !flightDisplay->isVisible())
        return;
    flightDisplay->setData(flightDisplayData());
}

FlightDisplayData view3DArea::flightDisplayData() const
{
    FlightDisplayData data;
    if (const auto *aircraft = cameraToThisObj) {
        const bool live = aircraft->id == NpuTelemetry::aircraftId;
        const qint64 now = sceneClock.elapsed();
        data.valid = !live || npuTelemetry.isCurrent(now);
        data.altitude = aircraft->cg_y;
        if (!live || npuTelemetry.hasHeading(now))
            data.heading = std::fmod(360.0 - radianToGrad(aircraft->psi), 360.0);
        if (!live || npuTelemetry.hasPitch(now))
            data.pitch = radianToGrad(aircraft->tan);
        if (!live || npuTelemetry.hasRoll(now))
            data.roll = radianToGrad(aircraft->gamma);
        if (dataFromTXTFile) {
            data.speed = txtSpeed;
            data.groundSpeed = true;
        } else if (!live || npuTelemetry.hasSpeed(now)) {
            data.speed = aircraft->vc;
        } else if (npuTelemetry.hasGroundSpeed(now)) {
            data.speed = npuTelemetry.groundSpeed();
            data.groundSpeed = true;
        }
        if (live || aircraft->fi != 0.0 || aircraft->unt != 0.0) {
            data.latitude = radianToGrad(aircraft->fi);
            data.longitude = radianToGrad(aircraft->unt);
        } else if (aircraft->fi_geo != 0.0 || aircraft->lam_geo != 0.0) {
            data.latitude = radianToGrad(aircraft->fi_geo);
            data.longitude = radianToGrad(aircraft->lam_geo);
        }
        if ((!live && !dataFromTXTFile) || (live && npuTelemetry.hasLoadFactor(now)))
            data.loadFactor = aircraft->ny;
    }
    return data;
}

void view3DArea::showGlobe()
{
    openGlobe(false);
}

void view3DArea::openGlobe(bool fromRegionalZoom)
{
    if (!globe) {
        globe = new FullereneGlobe(streamer, this);
        connect(globe, &FullereneGlobe::localViewRequested, this, &view3DArea::restoreLocalView);
        connect(globe, &FullereneGlobe::skyTimeShiftRequested, this, &view3DArea::shiftSkyTime);
        connect(globe, &FullereneGlobe::regionalScaleChanged, this, &view3DArea::captureRegionalFrame);
        connect(globe, &FullereneGlobe::regionalTargetRequested, this, &view3DArea::viewGlobeRegion);
        connect(globe, &FullereneGlobe::followObjectRequested, this, &view3DArea::followObjectFromGlobe);
        connect(globe, &FullereneGlobe::objectApproachFinished, this, &view3DArea::finishGlobeApproach);
    } else if (globe->isVisible()) {
        globe->setFocus();
        return;
    }
    followZoom_.stop();
    cameraDragButton = Qt::NoButton;
    regionalZoomActive = fromRegionalZoom;
    regionalZoomFactor = 1.0f;
    regionalFollowOffset = vecCameraInTargetSystem;
    regionalFollowTravel = followCameraTravel;
    regionalFreeOffset = camera()->position() - camera()->pivotPoint();
    cameraToObject();
    drawingRegionalFrame = true;
    const QImage regionalFrame = grabFramebuffer();
    drawingRegionalFrame = false;
    globe->selectEarth();
    globe->setSkyTime(astronomicalSky, fixedSkyTime);
    updateGlobePosition(true);
    const QPointF cursor = fromRegionalZoom && !cameraToThisObj && rect().contains(terrainCursor)
        ? QPointF(double(terrainCursor.x()) / qMax(1, width()), double(terrainCursor.y()) / qMax(1, height()))
        : QPointF(0.5, 0.5);
    globe->setRegionalFrame(regionalFrame, fromRegionalZoom, cursor);
    if (globeNeedsTiles) {
        globe->reloadTiles();
        globeNeedsTiles = false;
    }
    globe->setGeometry(rect());
    globe->show();
    globe->raise();
    globe->setFocus();
}

void view3DArea::captureRegionalFrame(float factor)
{
    if (!regionalZoomActive || !globe->isVisible())
        return;
    regionalZoomFactor = factor;
    if (regionalFramePending)
        return;
    regionalFramePending = true;
    QTimer::singleShot(85, this, [this] {
        regionalFramePending = false;
        if (!regionalZoomActive || !globe->isVisible() || !globe->regionalFrameVisible())
            return;
        if (cameraToThisObj) {
            vecCameraInTargetSystem = regionalFollowOffset * regionalZoomFactor;
            followCameraTravel = regionalFollowTravel * regionalZoomFactor;
        } else
            camera()->setPosition(camera()->pivotPoint() + regionalFreeOffset * regionalZoomFactor);
        drawingRegionalFrame = true;
        const QImage frame = grabFramebuffer();
        drawingRegionalFrame = false;
        globe->updateRegionalFrame(frame, regionalZoomFactor);
    });
}

double view3DArea::globeTransitionDepth() const
{
    const auto *view = camera();
    const double halfHeight = FullereneGlobe::regionalHalfHeight(view->aspectRatio());
    if (view->type() == Camera::ORTHOGRAPHIC) {
        GLdouble width, height;
        view->getOrthoWidthHeight(width, height);
        const double depth = std::abs(view->cameraCoordinatesOf(view->pivotPoint()).z);
        if (height > 0.0)
            return halfHeight * depth / height;
    }
    return halfHeight / std::tan(view->fieldOfView() * 0.5);
}

void view3DArea::viewGlobeRegion(double latitude, double longitude, const QPointF &cursor, float factor, double bearing)
{
    setCameraToObject(-1);
    cameraUp = false;
    Camera *view = camera();
    const Vec chart = worldProjection.chartCoordinates(latitude, longitude);
    const Vec point = worldProjection.project(Vec(chart.x, groundSurface(chart.x, chart.z), chart.z));
    const Vec up = worldProjection.rotate(chart.x, chart.z, Vec(0, 1, 0));
    const Vec east = worldProjection.rotate(chart.x, chart.z, Vec(0, 0, 1));
    const Vec north = worldProjection.rotate(chart.x, chart.z, Vec(1, 0, 0));
    const double cs = std::cos(bearing), sn = std::sin(bearing);
    const double depth = globeTransitionDepth();
    Quaternion orientation;
    orientation.setFromRotatedBasis(cs * east - sn * north, cs * north + sn * east, up);
    view->setOrientation(orientation);
    view->setPosition(point + up * depth);
    view->frame()->setPivotPoint(point);

    terrainCursor = QPoint(qRound(cursor.x() * width()), qRound(cursor.y() * height()));
    Vec origin, direction;
    view->convertClickToLine(terrainCursor, origin, direction);
    regionalFreeOffset = view->position() - origin + direction * (depth / (direction * up));
    regionalZoomActive = true;
    regionalZoomFactor = factor;
    view->setPosition(point + regionalFreeOffset * factor);

    drawingRegionalFrame = true;
    const QImage frame = grabFramebuffer();
    drawingRegionalFrame = false;
    globe->updateRegionalFrame(frame, factor);
}

void view3DArea::followObjectFromGlobe()
{
    if (net.getVehicleObj()->isEmpty())
        return;
    setCameraToObject(0);
    if (!cameraToThisObj)
        return;
    cameraUp = false;
    const auto &object = *cameraToThisObj;
    const auto location = worldProjection.geographic(object.cg_x, object.cg_z);
    regionalZoomActive = true;
    regionalZoomFactor = 1.0f;
    regionalFollowTravel = {};
    const glm::vec3 chase = object.code == NpuTelemetry::aircraftModelCode
        ? glm::vec3(-23.0f, 8.0f, 20.0f) : glm::vec3(-1500.0f, 100.0f, 0.0f);
    regionalFollowOffset = glm::normalize(chase) * float(globeTransitionDepth());
    regionalFreeOffset = camera()->position() - camera()->pivotPoint();
    vecCameraInTargetSystem = regionalFollowOffset;
    drawingRegionalFrame = true;
    const QImage frame = grabFramebuffer();
    drawingRegionalFrame = false;
    globe->updateRegionalFrame(frame);
    globe->approachObject(location.latitude, location.longitude);
}

void view3DArea::finishGlobeApproach()
{
    restoreLocalView();
    if (!cameraToThisObj)
        return;
    const float destination = cameraToThisObj->code == NpuTelemetry::aircraftModelCode
        ? glm::length(glm::vec3(-23.0f, 8.0f, 20.0f)) : glm::length(glm::vec3(-1500.0f, 100.0f, 0.0f));
    animateFollowDistance(destination);
}

void view3DArea::restoreLocalView()
{
    globe->hide();
    if (regionalZoomActive) {
        vecCameraInTargetSystem = regionalFollowOffset;
        followCameraTravel = regionalFollowTravel;
        if (!cameraToThisObj)
            camera()->setPosition(camera()->pivotPoint() + regionalFreeOffset);
    }
    regionalZoomActive = false;
    setFocus();
    update();
}

void view3DArea::refreshGlobeTiles()
{
    globeNeedsTiles = true;
    if (globe && globe->isVisible()) {
        globe->reloadTiles();
        globeNeedsTiles = false;
    }
}

void view3DArea::updateGlobePosition(bool center)
{
    const auto *object = cameraToThisObj;
    const Vec chart = object ? Vec(object->cg_x, object->cg_y, object->cg_z)
                             : worldProjection.unproject(camera()->pivotPoint());
    const auto [lat, lon] = worldProjection.geographic(chart.x, chart.z);
    const bool valid = object && std::isfinite(lat) && std::isfinite(lon) &&
                       (dataFromTXTFile || object->fi_geo != 0.0 || object->lam_geo != 0.0 ||
                        (object->id == NpuTelemetry::aircraftId && npuTelemetry.isCurrent(sceneClock.elapsed())));
    if (center)
        globe->centerOn(lat, lon);
    globe->setObjectPosition(valid, lat, lon);
}

void view3DArea::resizeEvent(QResizeEvent *event)
{
    QGLViewer::resizeEvent(event);
    if (globe)
        globe->setGeometry(rect());
}

void view3DArea::animateFollowDistance(float target)
{
    followZoom_.stop();
    if (glm::length(vecCameraInTargetSystem) == 0.0f)
        vecCameraInTargetSystem = glm::vec3(-12.0f, 0, 0);
    followZoomStart = glm::length(vecCameraInTargetSystem);
    followZoomEnd = target;
    followZoom_.setDuration(1650);
    followZoom_.setEasingCurve(QEasingCurve::InOutSine);
    followZoom_.start();
}

std::optional<double> view3DArea::terrainRayDistance(const Vec &origin, const Vec &direction) const
{
    if (!terra)
        return std::nullopt;

    const Vec fromCenter = origin + Vec(0.0, FullereneGrid::earthRadius, 0.0);
    const double towardCenter = -(fromCenter * direction);
    if (towardCenter <= 0.0)
        return std::nullopt;

    double elevation = 0.0;
    std::optional<double> distance;
    // Start on the same zero-height sphere as the overview raster and flat tiles.
    for (int i = 0; i < 3; ++i) {
        const double radius = FullereneGrid::earthRadius + elevation;
        const double discriminant = towardCenter * towardCenter + radius * radius - fromCenter.squaredNorm();
        if (discriminant < 0.0)
            break;
        distance = qMax(0.0, towardCenter - std::sqrt(discriminant));
        const Vec hit = worldProjection.unproject(origin + direction * *distance);
        bool hasElevation;
        const double height = groundSurface(hit.x, hit.z, &hasElevation);
        if (!hasElevation || std::abs(height - elevation) < 0.5)
            break;
        elevation = height;
    }
    return distance;
}

void view3DArea::zoomAt(const QPoint &pixel, double factor)
{
    followZoom_.stop();
    terrainCursor = pixel;
    Camera *view = camera();
    const Vec eye = view->position(), forward = view->viewDirection(), pivot = view->pivotPoint();
    Vec origin, ray;
    view->convertClickToLine(pixel, origin, ray);
    const bool orthographic = view->type() == Camera::ORTHOGRAPHIC;
    const auto ground = terrainRayDistance(origin, ray);
    double depth = std::abs((pivot - eye) * forward) / (ray * forward);
    double minimumDepth = 1.0;
    if (cameraToThisObj) {
        const auto &object = *cameraToThisObj;
        const Vec relative = worldProjection.project(Vec(object.cg_x, object.cg_y, object.cg_z)) - origin;
        const double along = relative * ray;
        const double distanceToRay = (relative - along * ray).norm();
        const auto *model = findObjByCode(object.code);
        const double radius = model ? qMax(12.0, double(model->radius * model->scale)) : 12.0;
        if (along > 0.0 && distanceToRay < radius) {
            depth = along;
            minimumDepth = radius;
        } else {
            depth = ground.value_or(relative.norm());
        }
    } else if (ground && !orthographic) {
        depth = *ground;
    }
    depth = qMax(1.0, depth);

    const double transition = globeTransitionDepth() / (ray * forward);
    const bool toGlobe = factor > 1.0 && depth * factor >= transition;
    const double wanted = factor > 1.0 ? qMin(depth * factor, qMax(depth, transition))
                                        : qMax(minimumDepth, depth * factor);
    double travel = factor < 1.0f ? qMax(0.0, depth - wanted) : depth - wanted;
    if (travel > 0.0 && ground)
        travel = qMin(travel, qMax(0.0, *ground - 1.0));
    if (travel < 0.0) {
        if (const auto behind = terrainRayDistance(origin, -ray))
            travel = qMax(travel, -qMax(0.0, *behind - 1.0));
    }
    const Vec anchor = origin + depth * ray;
    const Vec shift = travel * ray + (orthographic ? (origin - eye) * (travel / depth) : Vec());
    if (!cameraToThisObj && !orthographic)
        view->setPivotPoint(anchor);
    moveCameraTo(eye + shift);
    if (toGlobe)
        openGlobe(true);
    update();
}

void view3DArea::wheelEvent(QWheelEvent *event)
{
    const int delta = event->angleDelta().y();
    const auto modifiers = event->modifiers();
    const bool zoom = !mouseGrabber() && wheelAction(Qt::Key(0), modifiers) == ZOOM
        && wheelHandler(Qt::Key(0), modifiers) == CAMERA;
    if (delta == 0 || (!cameraToThisObj && !zoom)) {
        QGLViewer::wheelEvent(event);
        return;
    }

#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    const QPoint pixel = event->position().toPoint();
#else
    const QPoint pixel = event->pos();
#endif
    zoomAt(pixel, std::pow(1.25, -delta / 120.0));
    event->accept();
}

void view3DArea::shiftSkyTime(int pixels)
{
    if (pixels == 0)
        return;
    const QDateTime start = fixedSkyTime.isValid() ? fixedSkyTime : QDateTime::currentDateTimeUtc();
    setting->showAstronomicalTime(start.addSecs(qint64(pixels) * 60));
}

void view3DArea::moveCameraTo(const Vec &position)
{
    if (cameraToThisObj)
        followCameraTravel += worldProjection.unproject(position) - worldProjection.unproject(camera()->position());
    camera()->setPosition(position);
}

void view3DArea::panCamera(const QPointF &delta)
{
    terrainCursor = {-1, -1};
    Camera *view = camera();
    const Vec eye = view->position(), pivot = view->pivotPoint();
    double unitsPerPixelX, unitsPerPixelY;
    if (view->type() == Camera::ORTHOGRAPHIC) {
        GLdouble halfWidth, halfHeight;
        view->getOrthoWidthHeight(halfWidth, halfHeight);
        unitsPerPixelX = 2.0 * halfWidth / view->screenWidth();
        unitsPerPixelY = 2.0 * halfHeight / view->screenHeight();
    } else {
        double depth = std::abs((pivot - eye) * view->viewDirection());
        if (cameraToThisObj) {
            const auto &object = *cameraToThisObj;
            const Vec target = worldProjection.project(Vec(object.cg_x, object.cg_y, object.cg_z));
            depth = (target - eye).norm();
        }
        unitsPerPixelX = unitsPerPixelY = 2.0 * qMax(1.0, depth) * std::tan(view->fieldOfView() / 2.0)
                                       / view->screenHeight();
    }

    const Vec shift = view->frame()->translationSensitivity() *
        (-delta.x() * unitsPerPixelX * view->rightVector() + delta.y() * unitsPerPixelY * view->upVector());
    if (!cameraToThisObj)
        view->frame()->setPivotPoint(pivot + shift);
    moveCameraTo(eye + shift);
    update();
}

void view3DArea::rotateCamera(const QPointF &delta)
{
    terrainCursor = {-1, -1};
    Camera *view = camera();
    const double sensitivity = view->frame()->rotationSensitivity();
    const double yaw = -sensitivity * delta.x() * view->horizontalFieldOfView() / view->screenWidth();
    const double pitch = -sensitivity * delta.y() * view->fieldOfView() / view->screenHeight();
    const Quaternion turn = Quaternion(Vec(0, 1, 0), yaw) * Quaternion(Vec(1, 0, 0), pitch);
    const Quaternion orientation = view->orientation();
    if (cameraToThisObj) {
        followCameraRotation *= turn;
        followCameraRotation.normalize();
    } else {
        // Keep the zoom pivot at the same position relative to the camera frame.
        const Vec eye = view->position();
        const Vec pivot = orientation.inverseRotate(view->pivotPoint() - eye);
        view->frame()->setPivotPoint(eye + (orientation * turn).rotate(pivot));
    }
    view->setOrientation(orientation * turn);
    update();
}

void view3DArea::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::MiddleButton && event->modifiers() == Qt::NoModifier) {
        draggingSkyTime = true;
        skyTimeDragX = event->pos().x();
        event->accept();
        return;
    }
    if (!mouseGrabber() && event->modifiers() == Qt::NoModifier &&
        (event->button() == Qt::LeftButton || event->button() == Qt::RightButton)) {
        cameraDragButton = event->button();
        cameraDragPosition = event->localPos();
        event->accept();
        return;
    }
    QGLViewer::mousePressEvent(event);
}

void view3DArea::mouseMoveEvent(QMouseEvent *event)
{
    if (draggingSkyTime && (event->buttons() & Qt::MiddleButton)) {
        const int x = event->pos().x();
        shiftSkyTime(x - skyTimeDragX);
        skyTimeDragX = x;
        event->accept();
        return;
    }
    draggingSkyTime = false;
    if (event->buttons() & cameraDragButton) {
        const QPointF position = event->localPos();
        const QPointF delta = position - cameraDragPosition;
        cameraDragPosition = position;
        if (cameraDragButton == Qt::LeftButton)
            panCamera(delta);
        else
            rotateCamera(delta);
        event->accept();
        return;
    }
    cameraDragButton = Qt::NoButton;
    QGLViewer::mouseMoveEvent(event);
}

void view3DArea::mouseReleaseEvent(QMouseEvent *event)
{
    if (draggingSkyTime && event->button() == Qt::MiddleButton) {
        draggingSkyTime = false;
        event->accept();
        return;
    }
    if (event->button() == cameraDragButton) {
        cameraDragButton = Qt::NoButton;
        event->accept();
        return;
    }
    QGLViewer::mouseReleaseEvent(event);
}

void view3DArea::drawStateLine(double sceneRange)
{
    if (drawingRegionalFrame || !textIsEnabled())
        return;
    QStringList flight;
    if (cameraToThisObj) {
        flight << tr("Сопровождение · объект %1").arg(cameraToThisObj->id);
        if (const auto *model = findObjByCode(cameraToThisObj->code))
            if (!model->file.LoadedMeshes.empty())
                flight << model->name;
    } else
        flight << tr("Свободная камера");
    flight << tr("Объектов %1 · время %2 с").arg(net.getVehicleObj()->size()).arg(globalTime, 0, 'f', 1);
    if (net.isRecording())
        flight << tr("Идёт запись");
    if (net.isPlaying())
        flight << tr("%1 · %2 / %3 с").arg(playPaused ? tr("Пауза") : tr("Воспроизведение"))
                  .arg(playPosMs / 1000.0, 0, 'f', 1).arg(net.playbackDuration() / 1000.0, 0, 'f', 1);

    if (npuTelemetry.active() && !net.isPlaying() && !dataFromTXTFile) {
        const bool current = npuTelemetry.isCurrent(sceneClock.elapsed());
        flight << (current ? tr("ВПНП · данные актуальны") :
                   npuTelemetry.hasPosition() ? tr("ВПНП · данные потеряны") : tr("ВПНП · ожидание координат"));
        if (terra && (terrainStreaming || localTerrainMapSelected) && current &&
            cameraToThisObj && cameraToThisObj->id == NpuTelemetry::aircraftId) {
            bool hasElevation;
            const double height = groundSurface(cameraToThisObj->cg_x, cameraToThisObj->cg_z, &hasElevation);
            flight << (hasElevation
                ? tr("Рельеф %1 м · над рельефом %2 м").arg(qRound(height)).arg(qRound(cameraToThisObj->cg_y - height))
                : tr("Высоты рельефа недоступны"));
        }
    }

    if (terra && terrainStreaming) {
        const int target = streamer->tileZoom(), visible = streamer->displayedTileZoom();
        if (visible < 0)
            flight << tr("Тайлы z%1 · нет покрытия в центре").arg(target);
        else if (visible != target)
            flight << tr("Тайлы z%1 → z%2").arg(visible).arg(target);
        else
            flight << tr("Тайлы z%1").arg(target);
        if (!cameraToThisObj) {
            bool hasElevation;
            const double height = groundSurface(sceneCameraChart.x, sceneCameraChart.z, &hasElevation);
            flight << (hasElevation ? tr("Рельеф под камерой %1 м").arg(qRound(height))
                                    : tr("Под камерой нет данных высот"));
        }
        if (!streamer->loadingStatus().isEmpty())
            flight << streamer->loadingStatus();
    } else {
        flight << tr("Тайлы z—");
    }
    if (astronomicalSky) {
        const QDateTime time = fixedSkyTime.isValid() ? fixedSkyTime : QDateTime::currentDateTimeUtc();
        flight << tr("Небо · %1 UTC").arg(time.toUTC().toString(QStringLiteral("dd.MM.yyyy HH:mm")));
    }

    QString source;
    if (terra && terrainImagery) {
        if (terrainStreaming && streamer->hasImagery())
            source = streamer->imagerySource();
        else if (!terrainStreaming && terrainTexture != 0)
            source = localTerrainMapSelected ? tr("Растр из локального файла") : streamer->imageryAttribution;
    }

    QPainter painter(this);
    QFont font = QApplication::font();
    font.setPixelSize(13);
    painter.setFont(font);
    const QFontMetrics metrics(font);
    constexpr int margin = 12, pad = 9, gap = 4;
    const int available = qMax(1, width() - 2 * margin);

    auto drawPanel = [&](const QStringList &lines, int anchor, int top, int maxWidth, bool right, bool bottom = false) {
        if (lines.isEmpty())
            return 0;
        const int contentWidth = qMax(1, maxWidth - 2 * pad);
        const int flags = Qt::AlignLeft | Qt::AlignTop | Qt::TextWordWrap;
        QVector<QSize> sizes;
        int neededWidth = 1;
        int neededHeight = 0;
        for (const QString &line : lines) {
            const QRect text = metrics.boundingRect(QRect(0, 0, contentWidth, height()), flags, line);
            neededWidth = qMax(neededWidth, qMin(contentWidth, text.width()));
            sizes.append(QSize(qMax(1, text.width()), qMax(metrics.height(), text.height())));
            neededHeight += sizes.constLast().height();
        }
        const int boxWidth = neededWidth + 2 * pad;
        const int boxHeight = neededHeight + gap * (lines.size() - 1) + 2 * pad;
        const QRect panel(right ? anchor - boxWidth : anchor, bottom ? top - boxHeight : top, boxWidth, boxHeight);
        painter.fillRect(panel, QColor(13, 23, 37, 196));
        painter.setPen(QColor(237, 244, 252));
        int y = panel.y() + pad;
        for (int i = 0; i < lines.size(); ++i) {
            painter.drawText(QRect(panel.x() + pad, y, contentWidth, sizes[i].height()), flags, lines[i]);
            y += sizes[i].height() + gap;
        }
        return boxHeight;
    };

    const bool sideBySide = width() >= 690;
    const int flightHeight = drawPanel(flight, margin, margin,
                                       sideBySide ? available * 3 / 5 : available, false);
    QStringList details;
    if (currentFPS() > 0.0)
        details << tr("%1 кадр/с").arg(currentFPS(), 0, 'f', 0);
    if (cameraToThisObj) {
        const FlightDisplayData data = flightDisplayData();
        const auto measure = [&](double value, int decimals, const QString &unit) {
            return data.valid && std::isfinite(value)
                ? QLocale().toString(value, 'f', decimals) + unit : QStringLiteral("—");
        };
        details << tr("Широта  %1").arg(measure(data.latitude, 5, QStringLiteral("°")))
                << tr("Долгота  %1").arg(measure(data.longitude, 5, QStringLiteral("°")))
                << (data.groundSpeed ? tr("Путевая скорость  %1") : tr("Скорость  %1"))
                       .arg(measure(data.speed * 3.6, 0, tr(" км/ч")))
                << tr("Перегрузка  %1").arg(measure(data.loadFactor, 2, tr(" g")));
        if (cameraToThisObj->id == NpuTelemetry::aircraftId) {
            const double rpm = npuTelemetry.hasEngineRpm(sceneClock.elapsed())
                ? npuTelemetry.engineRpm() : std::numeric_limits<double>::quiet_NaN();
            details << tr("Двигатель  %1").arg(measure(rpm, 0, tr(" об/мин")));
        }
    }
    if (info)
        details << tr("Радиус сцены %1 м").arg(sceneRange, 0, 'f', 0);
    if (info && cameraToThisObj) {
        auto triple = [](const QString &label, double x, double y, double z) {
            return QStringLiteral("%1  %2 / %3 / %4").arg(label)
                .arg(x, 0, 'f', 1).arg(y, 0, 'f', 1).arg(z, 0, 'f', 1);
        };
        details << triple(tr("Курс / крен / тангаж"), curPsi, curGamma, curTeta)
                << triple(tr("Координаты X/Y/Z"), curX, curY, curZ)
                << triple(tr("Скорость X/Y/Z"), curVx_g, curVy_g, curVz_g)
                << triple(tr("Скорость в осях борта"), curVx_c, curVy_c, curVz_c)
                << triple(tr("Угловая скорость"), curWx, curWy, curWz)
                << triple(tr("Перегрузка X/Y/Z"), curNxa, curNya, curNza)
                << tr("Атака %1° · скольжение %2°").arg(curAlfa, 0, 'f', 1).arg(curBeta, 0, 'f', 1);
    }
    if (sideBySide)
        drawPanel(details, width() - margin, margin, available * 2 / 5 - margin, true);
    else
        drawPanel(details, margin, margin + flightHeight + gap, available, false);
    if (!source.isEmpty())
        drawPanel({source}, margin, height() - margin, available, false, true);
}
void view3DArea::drawVecLine()
{
    if(net.getVecObj()->isEmpty())
        return;
    for(int i = 1; i < net.getVecObj()->size();i++)
    {
        glm::vec3 vec, vec_1;
        vec = (*net.getVecObj())[i];
        vec_1 = (*net.getVecObj())[i -1 ];
        glBegin(GL_LINES);
        emitProjected(Vec(vec.x, vec.y, vec.z));
        emitProjected(Vec(vec_1.x, vec_1.y, vec_1.z));
        glEnd();
    }
}
// отрисовка земли
void view3DArea::drawTerra()
{
    glPushAttrib(GL_ENABLE_BIT | GL_LIGHTING_BIT | GL_FOG_BIT | GL_TEXTURE_BIT |
                 GL_STENCIL_BUFFER_BIT | GL_POLYGON_BIT);
    // Mark terrain coverage so the zero-height overview only fills uncovered pixels.
    GLint stencilBits = 0;
    glGetIntegerv(GL_STENCIL_BITS, &stencilBits);
    if (stencilBits > 0) {
        glEnable(GL_STENCIL_TEST);
        glStencilMask(1);
        glClearStencil(0);
        glClear(GL_STENCIL_BUFFER_BIT);
        glStencilFunc(GL_ALWAYS, 1, 1);
        glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    }
    // воздушная дымка: дальний рельеф растворяется в цвете горизонта
    // (если туман не включен в настройках)
    if(sky == true && fog == false)
    {
        const double horizon = qMax(35000.0, sceneHorizon);
        const glm::vec3 hc = skyView.skyColor(0.0f, sceneCameraChart.y);
        const GLfloat hazeColor[4] = {hc.r, hc.g, hc.b, 1.0f};
        glEnable(GL_FOG);
        glFogi(GL_FOG_MODE, GL_LINEAR);
        glFogfv(GL_FOG_COLOR, hazeColor);
        glFogf(GL_FOG_START, 0.05 * horizon);
        glFogf(GL_FOG_END, 1.6 * horizon);
    }
    glShadeModel(GL_SMOOTH);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glHint(GL_PERSPECTIVE_CORRECTION_HINT,GL_NICEST);

    // освещение солнцем, цвет вершин задает материал
    const Vec &sun = sceneSun;
    GLfloat pos[]       = {float(sun.x), float(sun.y), float(sun.z), 0.0f};
    GLfloat ambLight[]  = {0.38f, 0.40f, 0.45f, 1.0f};
    GLfloat difLight[]  = {0.85f, 0.83f, 0.76f, 1.0f};
    GLfloat noSpec[]    = {0.0f, 0.0f, 0.0f, 1.0f};
    const float light = 0.09f + 0.91f * skyView.daylight();
    const glm::vec3 tint = skyView.sunTint();
    const GLfloat ambient[] = {0.2f * light, 0.2f * light, 0.22f * light, 1.0f};
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
    for (int i = 0; i < 3; ++i) {
        ambLight[i] *= light;
        difLight[i] *= light * tint[i] * skyView.directSunlight();
    }
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glLightModeli(GL_LIGHT_MODEL_TWO_SIDE, GL_FALSE);
    glLightfv(GL_LIGHT0, GL_POSITION, pos);
    glLightfv(GL_LIGHT0, GL_AMBIENT,  ambLight);
    glLightfv(GL_LIGHT0, GL_DIFFUSE,  difLight);
    glLightfv(GL_LIGHT0, GL_SPECULAR, noSpec);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, noSpec);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    glEnable(GL_COLOR_MATERIAL);

    if(terrainStreaming == true)
    {
        Vec origin, ray;
        const bool cursorZoom = rect().contains(terrainCursor);
        camera()->convertClickToLine(cursorZoom ? terrainCursor : rect().center(), origin, ray);
        Vec chart = sceneCameraChart;
        double span = terrainFootprint;
        if (const auto distance = terrainRayDistance(origin, ray)) {
            // Aiming with the cursor takes precedence over the ordinary coverage around the camera.
            const double focusDistance = cursorZoom ? *distance : qMin(*distance, 40000.0);
            chart = worldProjection.unproject(origin + ray * focusDistance);
            if (camera()->type() == Camera::PERSPECTIVE) {
                const double fov = qMax(camera()->fieldOfView(), camera()->horizontalFieldOfView());
                span = 2.0 * std::tan(fov / 2.0) * *distance;
            }
        }
        const Vec focus = terrainCoordinates(chart, rotMap, offsetMapX, offsetMapZ);
        streamer->update(focus.x, focus.z, span);
        streamer->draw();
        // земля за подгруженной областью
        const bool isWater = streamer->waterFraction() > 0.5f;
        terrainColor(isWater ? 0.0f : 150.0f, 1.0f, outerGroundColor);
    } else if (terrain->loadCompleate) {
        // рельеф не меняется между кадрами - формируем список отображения
        // заново только после загрузки новой карты
        if(terrainList == 0 || terrainListVersion != terrain->version)
        {
            terrainListVersion = terrain->version;

            TASCII_MAP *map = terrain->mapH;
            const TerrainGridPlacement placement = localTerrainMapSelected && npuTelemetry.hasPosition()
                ? placeTerrainGrid(*map, *streamer) : TerrainGridPlacement{};
            const double angle = gradToRadian(rotMap), cs = cos(angle), sn = sin(angle);
            // земля за картой: вода, если край карты в основном водный
            {
                int water = 0, count = 0;
                double sumH = 0.0;
                for(int i = 0; i < map->nrows; i++)
                {
                    for(int j = 0; j < map->ncols; j += (i == 0 || i == map->nrows - 1) ? 1 : map->ncols - 1)
                    {
                        const double h = map->value(j, i).y();
                        if(h < 3.0) water++;
                        sumH += h;
                        count++;
                    }
                }
                const bool isWater = water * 2 > count;
                terrainColor(isWater ? 0.0f : float(sumH / qMax(count, 1)), 1.0f, outerGroundColor);
            }
            // два варианта: окрашенный по высоте и со спутниковым снимком
            for(int textured = 0; textured < 2; textured++)
            {
                GLuint &list = textured ? terrainListTex : terrainList;
                if(list == 0)
                    list = glGenLists(1);
                glNewList(list, GL_COMPILE);
                for(int i=0;i<map->nrows-1;i++)
                {
                    glBegin(GL_TRIANGLE_STRIP);
                    for(int j=0;j<map->ncols;j++)
                    {
                        for(int k = 0; k < 2; k++)
                        {
                            const QVector3D v = map->value(j, i + k);
                            const QVector3D n = map->normal(j, i + k);
                            if(textured)
                            {
                                // снимок - регулярная сетка по широте и долготе, как и карта
                                glColor3f(1.0f, 1.0f, 1.0f);
                                glTexCoord2f(float(j) / (map->ncols - 1), float(i + k) / (map->nrows - 1));
                            }else
                            {
                                float c[3];
                                terrainColor(v.y(), n.y(), c);
                                glColor3fv(c);
                            }
                            const double x = v.x() + placement.x + offsetMapX;
                            const double z = v.z() * placement.eastScale + placement.z + offsetMapZ;
                            const Vec p(x * cs + z * sn, v.y(), -x * sn + z * cs);
                            const Vec normal = worldProjection.rotate(p.x, p.z,
                                Vec(n.x() * cs + n.z() / placement.eastScale * sn, n.y(),
                                    -n.x() * sn + n.z() / placement.eastScale * cs)).unit();
                            glNormal3d(normal.x, normal.y, normal.z);
                            emitProjected(p);
                        }
                    }
                    glEnd();
                }
                glEndList();
            }
            // текстура снимка
            if(terrainTexture != 0)
                glDeleteTextures(1, &terrainTexture);
            terrainTexture = 0;
            if(map->texture.isNull() == false)
            {
                const QImage img = map->texture.convertToFormat(QImage::Format_RGBA8888);
                glGenTextures(1, &terrainTexture);
                glBindTexture(GL_TEXTURE_2D, terrainTexture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);   // GL_CLAMP_TO_EDGE
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, 0x8191, GL_TRUE);             // GL_GENERATE_MIPMAP
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, img.width(), img.height(), 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, img.constBits());
                glBindTexture(GL_TEXTURE_2D, 0);
            }
        }
        if(terrainImagery && terrainTexture != 0)
        {
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, terrainTexture);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            glCallList(terrainListTex);
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
        }else
            glCallList(terrainList);
    }
    if (showBuildings && !buildings.footprints().isEmpty())
        drawBuildings();

    if (stencilBits > 0) {
        glStencilFunc(GL_EQUAL, 0, 1);
        glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    } else {
        glEnable(GL_POLYGON_OFFSET_FILL);
        glPolygonOffset(1.0f, 8.0f);
    }
    // Continue the same reference sphere outside loaded terrain coverage.
    {
        const double groundRadius = FullereneGrid::earthRadius;
        const double extent = qMin(M_PI / 2.0, sceneRadius() / groundRadius);
        const double x = sceneCameraChart.x, z = sceneCameraChart.z;
        const Vec earthCenter(0.0, -FullereneGrid::earthRadius, 0.0);
        const Vec up = worldProjection.rotate(x, z, Vec(0, 1, 0));
        const Vec north = worldProjection.rotate(x, z, Vec(1, 0, 0));
        const Vec east = worldProjection.rotate(x, z, Vec(0, 0, 1));
        if (terrainImagery && overviewTexture == 0) {
            const QImage image = QImage(QStringLiteral(":/globe/earth.jpg")).convertToFormat(QImage::Format_RGBA8888);
            if (!image.isNull()) {
                glGenTextures(1, &overviewTexture);
                glBindTexture(GL_TEXTURE_2D, overviewTexture);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F); // GL_CLAMP_TO_EDGE
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
                glTexParameteri(GL_TEXTURE_2D, 0x8191, GL_TRUE); // GL_GENERATE_MIPMAP
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, image.width(), image.height(), 0,
                             GL_RGBA, GL_UNSIGNED_BYTE, image.constBits());
            }
        }
        const bool textured = terrainImagery && overviewTexture != 0;
        if (textured) {
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, overviewTexture);
            glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
            glColor3f(0.86f, 0.88f, 0.90f);
        } else {
            glColor3fv(outerGroundColor);
        }
        const double referenceLon = worldProjection.geographic(x, z).longitude;
        // Densely spaced rings near the camera also smooth out the vertex fog.
        const int rings = 24, slices = 48;
        for (int i = 0; i < rings; ++i) {
            const double a0 = extent * i * i / (rings * rings);
            const double a1 = extent * (i + 1) * (i + 1) / (rings * rings);
            const double c0 = std::cos(a0), c1 = std::cos(a1);
            const double s0 = std::sin(a0), s1 = std::sin(a1);
            glBegin(GL_QUAD_STRIP);
            for (int j = 0; j <= slices; ++j) {
                const double azimuth = 2.0 * M_PI * j / slices;
                const Vec tangent = north * std::cos(azimuth) + east * std::sin(azimuth);
                for (const Vec &normal : {c0 * up + s0 * tangent, c1 * up + s1 * tangent}) {
                    const Vec point = earthCenter + groundRadius * normal;
                    glNormal3d(normal.x, normal.y, normal.z);
                    if (textured) {
                        const Vec chart = worldProjection.unproject(point);
                        const auto [lat, lon] = worldProjection.geographic(chart.x, chart.z);
                        const double u = 0.5 + (referenceLon + std::remainder(lon - referenceLon, 360.0)) / 360.0;
                        const double boundedLat = gradToRadian(qBound(-85.05, lat, 85.05));
                        const double v = 0.5 - std::asinh(std::tan(boundedLat)) / (2.0 * M_PI);
                        glTexCoord2d(u, v);
                    }
                    glVertex3d(point.x, point.y, point.z);
                }
            }
            glEnd();
        }
        if (textured) {
            glBindTexture(GL_TEXTURE_2D, 0);
            glDisable(GL_TEXTURE_2D);
        }
    }
    glPopAttrib();
}
void view3DArea::drawBuildings()
{
    constexpr double earthRadius = 6371000.0;
    double latitude = streamer->originLat();
    double longitude = streamer->originLon();
    if (!terrainStreaming && !npuTelemetry.hasPosition() && terrain->loadCompleate) {
        const TASCII_MAP &map = *terrain->mapH;
        latitude = map.yllcorner + (map.nrows - 1) * map.cellsize / 2.0;
        longitude = map.xllcorner + (map.ncols - 1) * map.cellsize / 2.0;
    }
    const double metres = earthRadius * M_PI / 180.0;
    const double eastMetres = metres * cos(gradToRadian(latitude));
    auto toMap = [&](const QPointF &coordinate) {
        return Vec((coordinate.y() - latitude) * metres, 0.0,
                   remainder(coordinate.x() - longitude, 360.0) * eastMetres);
    };
    const double angle = gradToRadian(rotMap);
    const double cs = cos(angle), sn = sin(angle);
    const Vec focus = terrainCoordinates(worldProjection.unproject(camera()->position()), rotMap, offsetMapX, offsetMapZ);
    const auto inChart = [&](const Vec &point) {
        const double x = point.x + offsetMapX, z = point.z + offsetMapZ;
        return Vec(x * cs + z * sn, point.y, -x * sn + z * cs);
    };
    const auto groundAt = [&](const Vec &point) {
        const Vec chart = inChart(point);
        return groundSurface(chart.x, chart.z);
    };
    constexpr double drawDistance = 18000.0;

    for (const auto &building : buildings.footprints()) {
        const Vec center = toMap(building.center);
        if ((center - Vec(focus.x, 0.0, focus.z)).squaredNorm() > drawDistance * drawDistance)
            continue;
        double roof = groundAt(center);
        QVector<QVector<Vec>> walls;
        for (const auto &ring : building.rings) {
            QVector<Vec> wall;
            wall.reserve(ring.size());
            for (const QPointF &coordinate : ring) {
                Vec vertex = toMap(coordinate);
                const double ground = groundAt(vertex);
                roof = qMax(roof, ground);
                vertex.y = ground - 0.5;
                wall.append(vertex);
            }
            walls.append(std::move(wall));
        }
        roof += building.height;

        glColor3f(0.74f, 0.68f, 0.57f);
        glBegin(GL_QUADS);
        for (const auto &ring : walls) {
            for (int i = 0; i < ring.size(); ++i) {
                const Vec &a = ring[i], &b = ring[(i + 1) % ring.size()];
                const double dx = b.x - a.x, dz = b.z - a.z;
                const double length = hypot(dx, dz);
                if (length <= 1e-6)
                    continue;
                const Vec chart = inChart(a);
                const Vec normal = worldProjection.rotate(chart.x, chart.z,
                                                           Vec(-dz * cs + dx * sn, 0.0, dz * sn + dx * cs) / length);
                glNormal3d(normal.x, normal.y, normal.z);
                emitProjected(chart);
                emitProjected(inChart(b));
                emitProjected(inChart(Vec(b.x, roof, b.z)));
                emitProjected(inChart(Vec(a.x, roof, a.z)));
            }
        }
        glEnd();

        glColor3f(0.48f, 0.25f, 0.19f);
        glBegin(GL_TRIANGLES);
        for (const QPointF &coordinate : building.roofTriangles) {
            Vec vertex = toMap(coordinate);
            vertex.y = roof;
            const Vec chart = inChart(vertex);
            const Vec up = worldProjection.rotate(chart.x, chart.z, Vec(0, 1, 0));
            glNormal3d(up.x, up.y, up.z);
            emitProjected(chart);
        }
        glEnd();
    }
}

//! отрисовка неба
void view3DArea::updateObservation()
{
    const Vec chart = worldProjection.unproject(camera()->position());
    const auto [lat, lon] = worldProjection.geographic(chart.x, chart.z);
    const QDateTime time = fixedSkyTime.isValid() ? fixedSkyTime : QDateTime::currentDateTimeUtc();
    skyView.setObservation(astronomicalSky, lat, lon, time.toMSecsSinceEpoch());
    const auto sun = skyView.sunDirection();
    sceneSun = worldProjection.rotate(chart.x, chart.z, Vec(sun.x, sun.y, sun.z));
}
void view3DArea::drawSky()
{
    // купол должен лежать между ближней и дальней плоскостями отсечения
    const float zNear = camera()->zNear();
    const float zFar  = camera()->zFar();
    const float radius = qMax(zNear * 4.0f, zFar * 0.5f);
    const Vec pos = camera()->position();
    skyView.drawDome(pos, radius, worldProjection);
}
//! отрисовка облаков
void view3DArea::drawClouds()
{
    const float zFar   = camera()->zFar();
    const float radius = qMin(zFar * 0.8f, 80000.0f);
    const Vec pos = camera()->position();
    const Vec up = (pos + Vec(0, FullereneGrid::earthRadius, 0)).unit();
    const double nadir = -(camera()->viewDirection() * up);
    // Fade the simulated cloud layer as the camera turns down to inspect the map.
    const float opacity = float(1.0 - qBound(0.0, (nadir - 0.65) / 0.25, 1.0));
    skyView.drawClouds(pos, radius, globalTimeDebug, worldProjection, opacity);
}
void view3DArea::keyReleaseEvent(QKeyEvent *e)
{
    const bool npuChase = cameraToThisObj && cameraToThisObj->id == NpuTelemetry::aircraftId && !cameraUp;
    const float step = npuChase ? 3.0f : 50.0f;
    switch (e->key())
    {
        case Qt::Key_Right: {horFilter->setFilterValue(0.0);   break;}
        case Qt::Key_Left:  {horFilter->setFilterValue(0.0);   break;}
        case Qt::Key_Up:    {verFilter->setFilterValue(0.0);   break;}
        case Qt::Key_Down:  {verFilter->setFilterValue(0.0);   break;}
        case Qt::Key_A:     {vecCameraInTargetSystem.z-=step;    break;}
        case Qt::Key_D:     {vecCameraInTargetSystem.z+=step;    break;}
        case Qt::Key_W:     {vecCameraInTargetSystem.y-=step;    break;}
        case Qt::Key_S:     {vecCameraInTargetSystem.y+=step;    break;}
        default:{QGLViewer::keyReleaseEvent(e);}
    };

}
void view3DArea::keyPressEvent(QKeyEvent *e)
{
    switch (e->key())
    {
    case Qt::Key_Plus : {zoomAt(rect().center(), 0.8); break;}
    case Qt::Key_Minus: {zoomAt(rect().center(), 1.25); break;}
    case Qt::Key_A:     {break;}
    case Qt::Key_0    : {setCameraToObject(-1);break;}
    case Qt::Key_1:
        if (globe && globe->isVisible())
            followObjectFromGlobe();
        else
            setCameraToObject(0);
        break;
    case Qt::Key_2    : {setCameraToObject(1);break;}
    case Qt::Key_3    : {setCameraToObject(2);break;}
    case Qt::Key_4    : {setCameraToObject(3);break;}
    case Qt::Key_5    : {setCameraToObject(4);break;}
    case Qt::Key_6    : {setCameraToObject(5);break;}
    case Qt::Key_7    : {setCameraToObject(6);break;}
    case Qt::Key_8    : {setCameraToObject(7);break;}
    case Qt::Key_9    : {setCameraToObject(8);break;}
    case Qt::Key_Insert:
        followCameraRotation = {};
        followCameraTravel = {};
        cameraToBack = true;
        break;
    // управление воспроизведением записи
    case Qt::Key_P:
    {
        if(net.isPlaying())
        {
            if(playPaused && playPosMs >= net.playbackDuration())
                playPosMs = 0.0;
            playPaused = !playPaused;
        }
        break;
    }
    case Qt::Key_BracketLeft:
    case Qt::Key_BracketRight:
    {
        if(net.isPlaying())
        {
            playPosMs += (e->key() == Qt::Key_BracketRight ? 10000.0 : -10000.0);
            playPosMs  = qBound(0.0, playPosMs, double(net.playbackDuration()));
        }
        break;
    }
    case Qt::Key_Home:
    {
        if(net.isPlaying())
            playPosMs = 0.0;
        break;
    }
    // перебор объектов по кругу (для любого их числа)
    case Qt::Key_PageDown:
    case Qt::Key_PageUp:
    {
        const int n = net.getVehicleObj()->size();
        if(n > 0)
        {
            int next = cameraToObjIndex + (e->key() == Qt::Key_PageDown ? 1 : -1);
            next = (next % n + n) % n;
            setCameraToObject(next);
        }
        break;
    }
    case Qt::Key_T:     {dteta_camera+=0.01;break;}
    case Qt::Key_G:     {dteta_camera-=0.01;break;}
    case Qt::Key_F:     {dpsi_camera+=0.01;break;}
    case Qt::Key_H:     {dpsi_camera-=0.01;break;}

    case Qt::Key_Right: {horFilter->setFilterValue(1.0);   break;}
    case Qt::Key_Left:  {horFilter->setFilterValue(-1.0);   break;}
    case Qt::Key_Up:    {verFilter->setFilterValue(-1.0);   break;}
    case Qt::Key_Down:  {verFilter->setFilterValue(1.0);   break;}
    case Qt::Key_I:
    {
        // включение/выключение HUD
        ils = !ils;
        break;
    }
    case Qt::Key_U:
    {
        followCameraRotation = {};
        followCameraTravel = {};
        if(cameraUp==false)
        {
            cameraUp=true;
            vecCameraInTargetSystem.y=30000.0;
            ils=false;
        }
        else
        {
            cameraUp=false;
            ils=true;
            vecCameraInTargetSystem=glm::vec3(-1500,100,0);
        }
        break;
    }
    case Qt::Key_F7:   {showGlobe(); break;}
    case Qt::Key_F8:   {toggleFlightDisplay(); break;}
    case Qt::Key_Z:
    {
        setting->show();
        break;
    }
    case Qt::Key_K:
    {
        sky = !sky;
        break;
    }
    /*case Qt::Key_F1    :
        {
            fov+=M_PI/180;
            camera()->setFieldOfView(fov);
            break;
        }
    case Qt::Key_F2    :
        {
            fov-=M_PI/180;
            camera()->setFieldOfView(fov);
            break;
        }
    case Qt::Key_F3    :
        {
            hfov+=M_PI/180;
            camera()->setHorizontalFieldOfView(hfov);
            break;
        }
    case Qt::Key_F4    :
        {
            hfov-=M_PI/180;
            camera()->setHorizontalFieldOfView(hfov);
            break;
        }
    case Qt::Key_I:
        {
            if(ils==true) ils=false;
            else ils=true;
            break;
        }*/
    case Qt::Key_O:
        {
            //! открыть файл
            //openTXTFile();
            break;
        }
    case Qt::Key_S:
        {
            break;
        }
    case Qt::Key_Q:
    {

        dpsi_camera=0.0;
        dteta_camera=0.0;
        dgamma_camera=0.0;
        followCameraRotation = {};
        followCameraTravel = {};

        vecCameraInTargetSystem=glm::vec3(-1500,100,0);

        break;
    }
    case Qt::Key_L    :
        {
            //terrain->openFileWithTerrain();
            //alignmentForm->show();
            //stopAnimation();
            //setFPSIsDisplayed(true);
            break;}
    default:
        {
            QGLViewer::keyPressEvent(e);}
    };
}
//void view3DArea::loadFile(QString nameFile,Lib3dsFile **file3ds)
//{

//    //! отрисовка сетки
//    setGridIsDrawn(false);
//    //! отрисовка осей
//    setAxisIsDrawn(false);
//    //! Путь к 3D модели
//    QString name=qApp->applicationDirPath()+nameFile;

//    *file3ds = lib3ds_file_open(name.toLatin1().constData());

//    if (!(*file3ds))
//    {
//        QMessageBox(QMessageBox::Information,"Information","3ds file not found");
//        qWarning("Error : Unable to open file ");
//        exit(1);
//    }

////    if ((*file3ds)->cameras)
////        camera_name = (*(*file3ds)->cameras)->name;
////    else
////        camera_name = NULL;

//    lib3ds_file_eval((*file3ds),0);

//    initScene(*file3ds);
//}
void view3DArea::setCameraToObject(int num)
{
    cameraToBack=false;
    followCameraRotation = {};
    followCameraTravel = {};
    terrainCursor = {-1, -1};
    followZoom_.stop();
    // камера привязывается к идентификатору объекта: номер объекта в списке
    // меняется при удалении "замолчавших" объектов
    QVector<TSendVehicleVisSimple> *list = net.getVehicleObj();
    if (num >= 0 && num < list->size()) {
        cameraObjId = (*list)[num].id;
    } else {
        cameraObjId = -1;
        if (num < 0)
            autoFollowFirstNpuPosition = false;
    }
    refreshCameraObject();
}
void view3DArea::refreshCameraObject()
{
    // указатель на элемент QVector становится недействительным при изменении
    // списка, поэтому он каждый раз заново ищется по идентификатору
    QVector<TSendVehicleVisSimple> *list = net.getVehicleObj();
    const int idx = cameraObjId >= 0 ? net.testFlightObjInList(cameraObjId) : -1;
    if(idx >= 0 && idx < list->size() && (*list)[idx].id == cameraObjId)
    {
        cameraToObjIndex = idx;
        cameraToThisObj  = &(*list)[idx];
    }else
    {
        cameraToObjIndex = -1;
        cameraToThisObj  = nullptr;
    }
}
void view3DArea::slotFov(double value)
{
    //fov=value;
    //camera()->setFieldOfView(fov*M_PI/180.0);
}
void view3DArea::slotReadRes()
{
    QSize s=this->size();

}
glm::mat3 view3DArea::signleCalcMatrixPsi(TSendVehicleVisSimple *solid)
{
    double psi=solid->psi;

    glm::mat3 matrixPsi1;

    matrixPsi1[0][0]=cos(psi);
    matrixPsi1[0][1]=0.0;
    matrixPsi1[0][2]=-sin(psi);

    matrixPsi1[1][0]=0.0;
    matrixPsi1[1][1]=1.0;
    matrixPsi1[1][2]=0.0;

    matrixPsi1[2][0]=sin(psi);
    matrixPsi1[2][1]=0.0;
    matrixPsi1[2][2]=cos(psi);

    return matrixPsi1;
}

glm::mat3 view3DArea::signleCalcMatrix(TSendVehicleVisSimple *solid)
{
    double psi=solid->psi;
    double gamma=solid->gamma;
    double tan=solid->tan;

    glm::mat3 matrixPsi1;
    glm::mat3 matrixGamma1;
    glm::mat3 matrixTan1;

    matrixPsi1[0][0]=cos(psi);
    matrixPsi1[0][1]=0.0;
    matrixPsi1[0][2]=-sin(psi);

    matrixPsi1[1][0]=0.0;
    matrixPsi1[1][1]=1.0;
    matrixPsi1[1][2]=0.0;

    matrixPsi1[2][0]=sin(psi);
    matrixPsi1[2][1]=0.0;
    matrixPsi1[2][2]=cos(psi);

    //===================================================
    matrixGamma1[0][0]=1.0;
    matrixGamma1[0][1]=0.0;
    matrixGamma1[0][2]=0.0;

    matrixGamma1[1][0]=0.0;
    matrixGamma1[1][1]=cos(gamma);
    matrixGamma1[1][2]=sin(gamma);

    matrixGamma1[2][0]=0.0;
    matrixGamma1[2][1]=-sin(gamma);
    matrixGamma1[2][2]=cos(gamma);
    //==================================================
    matrixTan1[0][0]=cos(tan);
    matrixTan1[0][1]=sin(tan);
    matrixTan1[0][2]=0.0;

    matrixTan1[1][0]=-sin(tan);
    matrixTan1[1][1]=cos(tan);
    matrixTan1[1][2]=0.0;

    matrixTan1[2][0]=0.0;
    matrixTan1[2][1]=0.0;
    matrixTan1[2][2]=1.0;

    glm::mat3 tM=matrixPsi1*matrixTan1;
    glm::mat3 vec=tM*matrixGamma1;

    return vec;
}
void view3DArea::cameraToObject()
{
    if(cameraToThisObj == nullptr)
        return;

    const bool levelChase = cameraToThisObj->code == NpuTelemetry::aircraftModelCode && !cameraUp && !cameraToBack;
    glm::mat3 matr = (levelChase || cameraUp) ? signleCalcMatrixPsi(cameraToThisObj) : signleCalcMatrix(cameraToThisObj);
    glm::vec3 vec1(cameraToThisObj->cg_x,
                   cameraToThisObj->cg_y,
                   cameraToThisObj->cg_z);

    if(cameraUp==true)
    {
        vecCameraInTargetSystem.x=0.0;
        //vecCameraInTargetSystem.y=30000.0;
        vecCameraInTargetSystem.z=0.0;
    }
    glm::vec3 vecInObj=vecCameraInTargetSystem;
    vecCameraInGeoSys=vec1+(vecInObj*glm::transpose(matr));


    const Vec chaseEye(vecCameraInGeoSys.x, vecCameraInGeoSys.y, vecCameraInGeoSys.z);
    const Vec eye = chaseEye + followCameraTravel;
    camera()->setPosition(worldProjection.project(eye));
    camera()->setPivotPoint(worldProjection.project(Vec(eye.x, 0.0, eye.z)));

    curGamma    = radToGrad * cameraToThisObj->gamma;
    curPsi      = radToGrad * cameraToThisObj->psi;
    curTeta     = radToGrad * cameraToThisObj->tan;

    curAlfa=    radToGrad * cameraToThisObj->alfa;
    curBeta=    radToGrad * cameraToThisObj->beta;
    curVx_g=      cameraToThisObj->vg_x;
    curVy_g=      cameraToThisObj->vg_y;
    curVz_g=      cameraToThisObj->vg_z;

    curVx_c=    cameraToThisObj->vc_x;
    curVy_c=    cameraToThisObj->vc_y;
    curVz_c=    cameraToThisObj->vc_z;

    curNxa=     cameraToThisObj->nx;
    curNya=     cameraToThisObj->ny;
    curNza=     cameraToThisObj->nz;

    curWx=     radianToGrad(cameraToThisObj->omega_x);
    curWy=     radianToGrad(cameraToThisObj->omega_y);
    curWz=     radianToGrad(cameraToThisObj->omega_z);


    curV = cameraToThisObj->vc;
    curY = cameraToThisObj->cg_y;
    curX = cameraToThisObj->cg_x;
    curZ = cameraToThisObj->cg_z;

    curFi= radianToGrad(cameraToThisObj->fi);
    curUnt= radianToGrad(cameraToThisObj->unt);

    if (levelChase) {
        camera()->setUpVector(worldProjection.rotate(vec1.x, vec1.z, Vec(0, 1, 0)));
        camera()->setViewDirection(worldProjection.project(Vec(vec1.x, vec1.y, vec1.z)) -
                                   worldProjection.project(chaseEye));
        camera()->setOrientation(camera()->orientation() * followCameraRotation);
        return;
    }

    // углы повортов камеры в радианах
    double tan_tar_radian=  cameraToThisObj->tan;
    double gamma_tar_radian=cameraToThisObj->gamma;
    double psi_tar_radian=  cameraToThisObj->psi;
    double d_psi_tar_rad=0.0;
    if(cameraToBack==true)      d_psi_tar_rad=M_PI;

    // кватернион поворотов
    Quaternion qPI_2(   Vec(0.0, 1.0, 0.0),-M_PI/2.0);
    Quaternion qPsi(    Vec(0.0, 1.0, 0.0),psi_tar_radian+d_psi_tar_rad+dpsi_camera);
    Quaternion qTeta(   Vec(0.0, 0.0, 1.0),-gamma_tar_radian+dgamma_camera);
    Quaternion qGamma(  Vec(1.0, 0.0, 0.0),tan_tar_radian+dteta_camera);

    if(cameraUp==true)
    {
        Quaternion tempG(Vec(1.0, 0.0, 0.0),-M_PI/2);
        qGamma=tempG;
        Quaternion tempTan(Vec(0.0, 0.0, 1.0),0);
        qTeta=tempTan;
    }
    Quaternion basis;
    basis.setFromRotatedBasis(worldProjection.rotate(vec1.x, vec1.z, Vec(1, 0, 0)),
                              worldProjection.rotate(vec1.x, vec1.z, Vec(0, 1, 0)),
                              worldProjection.rotate(vec1.x, vec1.z, Vec(0, 0, 1)));
    camera()->frame()->setOrientation(basis);

    camera()->frame()->rotate(qPI_2);
    camera()->frame()->rotate(qPsi);
    camera()->frame()->rotate(qGamma);
    camera()->frame()->rotate(qTeta * followCameraRotation);
}

/*void view3DArea::setCameraToAircraft()
{
    if(airCraft.setBindingCamera==true)
    {
        //qDebug("x=%f\n",aircraft.x);
        //! положение камеры
        camera()->setPosition(Vec(aircraft.x,aircraft.y,aircraft.z));

        //! углы повортов камеры в радианах
        teta_radian=gradToRadian(aircraft.teta+teta0);
        gamma_radian=gradToRadian(aircraft.gamma+gamma0);
        psi_radian=KursToPsi(gradToRadian(aircraft.psi+psi0));

        //! кватернион поворотов
        Quaternion qPI_2(   Vec(0.0, 1.0, 0.0),-M_PI/2.0);
        Quaternion qPsi(    Vec(0.0, 1.0, 0.0),psi_radian);
        Quaternion qTeta(   Vec(0.0, 0.0, 1.0),-gamma_radian);
        Quaternion qGamma(  Vec(1.0, 0.0, 0.0),teta_radian);

        //! единичный кватернион
        Quaternion identity;
        camera()->frame()->setOrientation(identity);

        camera()->frame()->rotate(qPI_2);
        camera()->frame()->rotate(qPsi);
        camera()->frame()->rotate(qGamma);
        camera()->frame()->rotate(qTeta);

        //camera()->setFieldOfView(fov*M_PI/180.0);
        //camera()->setHorizontalFieldOfView(hfov);
    }
}
*/
//void view3DArea::initScene(Lib3dsFile *file3ds)
//{
//    camera()->setFieldOfView(gradToRadian(45));
//    camera()->setZNearCoefficient(0.0001);
//    if (!file3ds)   return;

//    // Lights
//    // GLfloat amb[] = {0.5, 0.5, 0.5, 1.0};
//    // GLfloat dif[] = {0.0, 0.0, 0.0, 0.0};
//    // GLfloat spe[] = {1.0, 1.0, 1.0, 1.0};
//    GLfloat pos[] = {1.0, 1.0, 0.0, 0.0};
//    int li=GL_LIGHT0;

//   // for (Lib3dsLight* l=*((*file3ds).lights); l; l=l->next)
//     for (int i=0; i<file3ds->nlights;i++)
//    {
//        glEnable(li);
//        glLightfv(li, GL_POSITION, pos);
//    }
//    Quaternion qPI_2( Vec(0.0, 1.0, 0.0),M_PI/2.0);
//    camera()->frame()->setTranslation(Vec(0.0, 0.0, 1.0));
//    camera()->frame()->setRotation(qPI_2);
//    // Camera
//    Lib3dsCamera* camera3ds = NULL;
//    if(file3ds->ncameras!=0)
//        camera3ds = file3ds->cameras[0];
////    Lib3dsNode* c = lib3ds_file_node_by_name(file3ds, camera_name, LIB3DS_NODE_CAMERA);
////    Lib3dsNode* t = lib3ds_file_node_by_name(file3ds, camera_name, LIB3DS_NODE_CAMERA_TARGET);

//    if (camera3ds==NULL)
//        return;


//    camera()->setPosition(Vec(camera3ds->position));

//    camera()->lookAt(Vec(camera3ds->target));
//    //camera()->lookAt(Vec(t->data.target.pos));
//    Vec up=camera()->frame()->transformOf(Vec(0.0, 0.0, 1.0));
//    float angle=atan2(up.x, up.y);
//    Quaternion q(Vec(0.0, 0.0, 1.0), camera3ds->roll-angle);
//    camera()->frame()->rotate(q);
//    camera()->setFieldOfView(M_PI/180.0*camera3ds->fov);
//    camera()->setZNearCoefficient(0.0);

//    setSceneRadius(radiusScene);
//    setFPSIsDisplayed(true);

//}

//void view3DArea::renderNode(Lib3dsFile *file,Lib3dsNode *node)
//{
//    for (Lib3dsNode* p=node->childs; p!=0; p=p->next)
//        renderNode(file,p);

////    if (node->type == LIB3DS_OBJECT_NODE)
////    {
////        if (strcmp(node->name,"$$$DUMMY")==0)
////            return;

////        if (!node->user_ptr)
////        {
////            Lib3dsMesh *mesh=lib3ds_file_mesh_by_name(file, node->name);
////            if (!mesh)
////                return;

////            node->user.d = glGenLists(1);
////            glNewList(node->user.d, GL_COMPILE);

////            Lib3dsVector *normalL = new Lib3dsVector[3*mesh->faces];

////            Lib3dsMatrix M;

////            lib3ds_matrix_copy(M, mesh->matrix);
////            lib3ds_matrix_inv(M);

////            glMultMatrixf(&M[0][0]);

////            lib3ds_mesh_calculate_normals(mesh, normalL);

////            for (unsigned int p=0; p<mesh->faces; ++p)
////            {
////                Lib3dsFace *f=&mesh->faceL[p];
////                Lib3dsMaterial *mat=0;

////                if (material[0])
////                    mat=lib3ds_file_material_by_name(file, material);

////                if (mat)
////                {
////                    static GLfloat a[4]={0,0,0,1};
////                    float s;

////                    glMaterialfv(GL_FRONT, GL_AMBIENT, a);//
////                    glMaterialfv(GL_FRONT, GL_DIFFUSE, mat->diffuse);
////                    //  glMaterialfv(GL_FRONT, GL_SPECULAR, mat->specular);

////                    s = pow(2, 10.0*mat->shininess);
////                    if (s>128.0)
////                        s=128.0;
////                    glMaterialf(GL_FRONT, GL_SHININESS, s);
////                }
////                else
////                {
////                    Lib3dsRgba a={0.2, 0.2, 0.2, 1.0};
////                    Lib3dsRgba d={0.8, 0.8, 0.8, 1.0};
////                    //Lib3dsRgba s={1.0, 1.0, 1.0, 1.0};
////                    glMaterialfv(GL_FRONT, GL_AMBIENT, a);
////                    glMaterialfv(GL_FRONT, GL_DIFFUSE, d);
////                    //	glMaterialfv(GL_FRONT, GL_SPECULAR, s);
////                }

////                glBegin(GL_TRIANGLES);
////                glNormal3fv(normal);
////                for (int i=0; i<3; ++i)
////                {
////                    glNormal3fv(normalL[3*p+i]);
////                    glVertex3fv(mesh->pointL[points[i]].pos);
////                }
////                glEnd();
////            }
////            delete[] normalL;
////            glEndList();
////        }
////        if (node->user_ptr)
////        {
////            glPushMatrix();

////            Lib3dsObjectData* d = &node->data.object;
////            glMultMatrixf(&node->matrix[0][0]);
////            glTranslatef(-d->pivot[0], -d->pivot[1], -d->pivot[2]);
////            glCallList(node->user.d);
////            glPopMatrix();
////        }
////    }
//}

void view3DArea::slotRes(int w,int h)
{
    resize(w,h);
}
void view3DArea::slotPosWindow(int x,int y)
{
    move(x,y);
}


