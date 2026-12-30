#ifndef TERRAINSTREAMER_H
#define TERRAINSTREAMER_H

#include <QObject>
#include <QHash>
#include <QImage>
#include <QList>
#include <QMap>
#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector>
#include <QtGui/qopengl.h>
#include <functional>

#include "visualvartiles.h"
#include "fullereneGrid.h"

class QNetworkAccessManager;
class QNetworkReply;

//! подгрузка рельефа вокруг движущейся точки (камеры/объекта):
//! сцена не ограничена размерами одной карты - тайлы высот (AWS Terrain
//! Tiles) и спутниковых снимков загружаются по мере полета и выгружаются
//! позади. Два уровня детализации: подробные тайлы рядом и крупные вдали
class TerrainStreamer : public QObject
{
    Q_OBJECT
public:
    explicit TerrainStreamer(QObject *parent = nullptr);
    ~TerrainStreamer();

    //! географическая точка начала координат сцены, град
    void setOrigin(double lat, double lon);
    void setMapPlacement(double rotationDegrees, double north, double east);
    double originLat() const {return lat0;}
    double originLon() const {return lon0;}
    //! обновление набора тайлов вокруг точки (x - на север, z - на восток, м)
    void update(double focusX, double focusZ, double imagerySpan = 0.0);
    //! отрисовка загруженных тайлов (вызывается с контекстом OpenGL)
    void draw();
    //! удаление всех тайлов
    void clear();
    //! наложение спутниковых снимков
    void setImagery(bool value);
    bool imagery() const {return imageryEnabled;}
    void setLocalTiles(const VisualVarTiles &source, bool offline, const QString &elevationDirectory);
    QString imagerySource() const;
    QString loadingStatus() const {return lastStatus;}
    struct OverviewTile {
        struct Images {
            QImage base;
            QImage roads;
            QImage composite() const;
        };
        std::function<QImage()> read;
        std::function<QImage()> readRoads;
        QString url;
        QString cachePath;
        Images readImages() const;
    };
    OverviewTile overviewTile(int zoom, int x, int y, bool satellite) const;
    bool isOffline() const {return offlineTiles;}
    static constexpr double mercatorLatitudeLimit = 85.0511287798066;
    static QPointF elevationTilePosition(double latitude, double longitude, int zoom);
    static double sampleTerrarium(const QImage &image, double pixelX, double pixelY);

    //! адрес тайлов высот и снимков: {z}, {x}, {y} заменяются номерами тайла
    QString urlTemplate;
    QString imageryUrl;
    //! подпись источника снимков (выводится на экран)
    QString imageryAttribution;
    //! каталог кэша тайлов
    QString cacheDir;

    //! высота отрисованной поверхности в координатах карты, м
    bool groundHeight(double x, double z, double &height, bool includeFlat = false) const;
    //! доля воды среди загруженных точек дальнего уровня
    float waterFraction() const;
    //! активный уровень XYZ для запрашиваемых тайлов
    int tileZoom() const;
    int displayedTileZoom() const;
    //! кол-во загруженных и ожидаемых тайлов
    int readyCount() const;
    int pendingCount() const {return inFlight + detailInFlight + heightQueue.size() + imageQueue.size()
        + (imageryEnabled ? detailQueue.size() : 0);}
    //! есть ли на экране тайлы со снимками
    bool hasImagery() const;
signals:
    //! состояние подгрузки
    void status(const QString &text);
private slots:
    void replyFinished(QNetworkReply *reply);
private:
    struct TTile
    {
        int level, x, y;
        quint64 serial;
        quint64 geometryVersion = 0;
        //! высоты: 0 - в очереди, 1 - загружается, 2 - готов, 3 - ошибка
        int state;
        //! вершины: позиция, нормаль, цвет (9 float на вершину), сетка g x g
        QVector<float> vertices;
        int g;
        int elevationZoom = -1;
        //! списки отображения: окрашенный по высоте и со снимком
        //! (ближний уровень - один блок, дальний - 4x4 блока)
        QVector<GLuint> listColor;
        QVector<GLuint> listTex;
        //! снимок: осталось загрузить частей (-1 - не запрашивался), изображение, текстура
        int imagePending;
        bool hasImagePart;
        bool opaqueImage;
        QImage image, preview;
        int previewZoom = -1;
        bool previewTexture = false;
        GLuint texture;
        int water, count;
    };
    struct TLevel
    {
        int zoom;
        int radius;
        int step;
        //! блоков на сторону тайла (совпадают с тайлами предыдущего уровня)
        int blocks;
        QHash<qint64, TTile> tiles;
        int centerX, centerY;
    };
    struct TRequest
    {
        int level;
        qint64 key;
        //! -1 - высоты, 0..3 - часть снимка
        int part;
    };
    struct ProjectedVertex {
        QVector3D point, normal, skirt;
    };
    struct RasterDetail {
        int zoom, x, y;
        quint64 serial;
        quint64 geometryVersion = 0;
        bool requested = false;
        QImage image;
        GLuint texture = 0;
        GLuint geometry = 0;
    };
    static qint64 key(int x, int y) {return (qint64(x) << 32) | qint64(quint32(y));}
    QString tilePath(int zoom, int x, int y) const;
    QString imagePath(int zoom, int x, int y) const;
    QString makeUrl(const QString &tmpl, int zoom, int x, int y) const;
    QImage localElevation(int zoom, int x, int y) const;
    void useElevation(TTile &tile, const QImage &image, int zoom);
    void useCachedParent(TTile &tile, int zoom);
    //! обновление набора тайлов одного уровня
    void updateLevel(int levelIndex, double lat, double lon);
    //! запуск загрузки следующих тайлов из очереди
    void pump();
    void startRequest(const TRequest &r);
    void loadRaster(const TRequest &r, TTile &tile, const QImage &roads = {});
    void requestTile(const TRequest &r, const TTile &tile, const QString &url, const QString &path,
                     const QImage &roads = {});
    //! построение сетки тайла из изображения высот
    void buildTile(TTile &tile, const QImage &image, int sourceZoom = -1);
    //! часть снимка готова
    void imagePart(TTile &tile, int part, const QImage &image);
    void updateRasterDetail(double latitude, double longitude, double imagerySpan);
    void pumpRasterDetail();
    void finishRasterDetail(qint64 key, quint64 serial, const QImage &image);
    void drawRasterDetail(int &compileBudget);
    void releaseRasterDetail(const RasterDetail &tile);
    ProjectedVertex projectVertex(const float *p, double cs, double sn) const;
    //! компиляция блока сетки [i0;i1] x [j0;j1]
    GLuint compileRegion(const TTile &tile, const QVector<ProjectedVertex> &projected,
                         int i0, int i1, int j0, int j1, bool textured, bool detail = false);
    void compileTile(TTile &tile, bool textured);
    //! освобождение ресурсов OpenGL (откладывается до отрисовки)
    void releaseTile(TTile &tile);
    void releaseGeometry(TTile &tile);
    void uploadTileTexture(TTile &tile, int &compileBudget);
    //! отрисовка тайла (блоки, закрытые тайлами ближнего уровня, пропускаются)
    void drawTile(TTile &tile, const QSet<qint64> *covered, int &compileBudget);

    QNetworkAccessManager *manager;
    QVector<TLevel> levels;
    QList<TRequest> heightQueue;
    QList<TRequest> imageQueue;
    QMap<qint64, RasterDetail> rasterDetails;
    QList<qint64> detailQueue;
    int detailX = -1, detailY = -1, detailZoom = -1, detailRadius = 1, detailInFlight = 0;
    QVector<GLuint> deadLists;
    QVector<GLuint> deadTextures;
    int inFlight;
    bool preferImagery = false;
    double lat0, lon0;
    bool imageryEnabled;
    bool offlineTiles = false;
    QString elevationDirectory;
    QString lastStatus;
    QString heightError;
    VisualVarTiles visualVarTiles;
    FullereneGrid::Projection projection;
    double mapAngle = 0.0, mapNorth = 0.0, mapEast = 0.0;
    quint64 nextTileSerial = 0;
};

#endif // TERRAINSTREAMER_H
