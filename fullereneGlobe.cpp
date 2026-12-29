#include "fullereneGlobe.h"

#include "fullereneGrid.h"
#include "terrainColor.h"
#include "terrainStreamer.h"
#include "view3DSky.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMatrix4x4>
#include <QMouseEvent>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QOpenGLBuffer>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QSet>
#include <QShortcut>
#include <QStandardPaths>
#include <QTimer>
#include <QVBoxLayout>
#include <QtMath>
#include <array>
#include <cstddef>
#include <functional>
#include <memory>

namespace {

constexpr int tileZoom = 2;
constexpr int tileCount = 1 << tileZoom;
constexpr int tileSize = 256;
constexpr int atlasSize = tileCount * tileSize;
constexpr double earthRadius = 6371000.0;
constexpr double reliefScale = 35.0;
constexpr float returnZoom = 2.0f;
constexpr char overviewMap[] = ":/globe/earth.jpg";
constexpr char overviewCredit[] = "Sentinel-2 cloudless 2016 · EOX IT Services GmbH · "
                                  "Modified Copernicus Sentinel data 2016 · CC BY 4.0";

constexpr char vertexShader[] = R"GLSL(
    attribute vec3 position;
    attribute vec3 surfaceColor;
    uniform mat4 transform;
    varying vec3 direction;
    varying vec3 baseColor;
    void main() {
        direction = position;
        baseColor = surfaceColor;
        gl_Position = transform * vec4(position, 1.0);
    }
)GLSL";

constexpr char fragmentShader[] = R"GLSL(
    uniform sampler2D atlas;
    uniform vec3 lightDirection;
    uniform float ambient;
    uniform bool drawGrid;
    uniform bool geographicMap;
    varying vec3 direction;
    varying vec3 baseColor;
    void main() {
        if (drawGrid) {
            gl_FragColor = vec4(0.69, 0.86, 0.94, 0.31);
            return;
        }
        vec3 normal = normalize(direction);
        const float tau = 6.28318530718;
        vec3 color = baseColor;
        float longitude = 0.5 + atan(normal.y, normal.x) / tau;
        if (geographicMap) {
            float latitude = 0.5 - asin(clamp(normal.z, -1.0, 1.0)) / (tau * 0.5);
            color = texture2D(atlas, vec2(longitude, latitude)).rgb;
        } else if (abs(normal.z) < 0.99627208) {
            // Web Mercator has no tiles beyond about 85 degrees latitude.
            float latitude = 0.5 - log((1.0 + normal.z) / (1.0 - normal.z)) / (2.0 * tau);
            vec2 uv = vec2(longitude, latitude);
            vec4 image = texture2D(atlas, uv);
            float coverage = 1.0 - smoothstep(0.994, 0.99627208, abs(normal.z));
            color = mix(color, image.rgb, image.a * coverage);
        }
        float light = ambient + (1.0 - ambient) * max(0.0, dot(normal, lightDirection));
        gl_FragColor = vec4(color * light, 1.0);
    }
)GLSL";

struct Vertex {
    QVector3D position;
    QVector3D color;
};

} // namespace

class GlobeSurface : public QOpenGLWidget, protected QOpenGLFunctions {
public:
    explicit GlobeSurface(QWidget *parent) : QOpenGLWidget(parent)
    {
        QSurfaceFormat format;
        format.setVersion(2, 1);
        format.setDepthBufferSize(24);
        setFormat(format);
        setMinimumHeight(240);
        setFocusPolicy(Qt::StrongFocus);
        rebuild_.setSingleShot(true);
        rebuild_.setInterval(80);
        connect(&rebuild_, &QTimer::timeout, this, &GlobeSurface::rebuildGeometry);
        setLevel(4);
    }

    ~GlobeSurface() override
    {
        if (isValid())
            releaseGL();
    }

    void centerOn(double latitude, double longitude)
    {
        latitude_ = qBound(-89.5, latitude, 89.5);
        longitude_ = longitude;
        zoom_ = 1.0f;
        update();
    }

    void setObject(bool valid, double latitude, double longitude)
    {
        const QVector3D next = valid ? FullereneGrid::direction(latitude, longitude) : QVector3D();
        if (next != object_) {
            object_ = next;
            update();
        }
    }

    void clearTiles(bool satellite)
    {
        heightTiles_.fill({});
        atlas_ = QImage(atlasSize, atlasSize, QImage::Format_RGBA8888);
        atlas_.fill(Qt::transparent);
        if (satellite) {
            QPainter painter(&atlas_);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(atlas_.rect(), QImage(QString::fromLatin1(overviewMap)));
        }
        atlasDirty_ = true;
        rebuild_.start();
    }

    void setBodyTexture(const QString &resource)
    {
        bodyImage_ = resource.isEmpty() ? QImage() : QImage(resource).convertToFormat(QImage::Format_RGBA8888);
        atlasDirty_ = true;
        rebuildGeometry();
    }

    void setTile(int x, int y, bool satellite, const QImage &image)
    {
        if (satellite) {
            QPainter painter(&atlas_);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(QRect(x * tileSize, y * tileSize, tileSize, tileSize), image);
            if (bodyImage_.isNull())
                atlasDirty_ = true;
        } else {
            heightTiles_[y * tileCount + x] = image;
            rebuild_.start();
        }
        update();
    }

    void setLevel(int level)
    {
        mesh_ = FullereneGrid::build(level);
        rebuildGeometry();
    }

    void setGridVisible(bool enabled)
    {
        grid_ = enabled;
        update();
    }

    void setOrbits(SatelliteOrbits::Layer gps, SatelliteOrbits::Layer starlink)
    {
        const bool hadOrbits = orbitalOverview();
        orbits_[0] = std::move(gps);
        orbits_[1] = std::move(starlink);
        if (hadOrbits != orbitalOverview())
            zoom_ = 1.0f;
        update();
    }

    void setSun(const QVector3D &sun)
    {
        if (sun != sun_) {
            sun_ = sun;
            update();
        }
    }

    std::function<void()> returnToLocal;
    std::function<void(int)> changeTime;

protected:
    void initializeGL() override
    {
        initializeOpenGLFunctions();
        connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &GlobeSurface::releaseGL,
                Qt::DirectConnection);
        shader_ = std::make_unique<QOpenGLShaderProgram>();
        if (!shader_->addShaderFromSourceCode(QOpenGLShader::Vertex, vertexShader) ||
            !shader_->addShaderFromSourceCode(QOpenGLShader::Fragment, fragmentShader) ||
            !shader_->link()) {
            shader_.reset();
            return;
        }
        triangleBuffer_.create();
        edgeBuffer_.create();
        glGenTextures(1, &texture_);
        geometryDirty_ = atlasDirty_ = true;
    }

    void paintGL() override
    {
        glClearColor(0.035f, 0.060f, 0.092f, 1.0f);
        glDepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (!shader_) {
            QPainter painter(this);
            painter.setPen(Qt::white);
            painter.drawText(rect(), Qt::AlignCenter, tr("OpenGL не смог отрисовать глобус"));
            return;
        }

        const QVector3D eye = FullereneGrid::direction(latitude_, longitude_);
        const double aspect = width() / qMax(1.0, double(height()));
        const float orbitRadius = orbitalOverview() ? qMax(orbits_[0].radius, orbits_[1].radius) : 1.0f;
        const float extent = 1.16f * orbitRadius / zoom_;
        const float w = extent * qMax(1.0, aspect), h = extent * qMax(1.0, 1.0 / aspect);
        QMatrix4x4 transform;
        transform.ortho(-w, w, -h, h, 0.1f, orbitRadius * 7.0f);
        transform.lookAt(eye * orbitRadius * 3.0f, QVector3D(), QVector3D(0, 0, 1));

        if (geometryDirty_) {
            triangleBuffer_.bind();
            triangleBuffer_.allocate(triangles_.constData(), triangles_.size() * sizeof(Vertex));
            edgeBuffer_.bind();
            edgeBuffer_.allocate(edges_.constData(), edges_.size() * sizeof(Vertex));
            geometryDirty_ = false;
        }

        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, texture_);
        const bool earth = bodyImage_.isNull();
        const QImage &map = earth ? atlas_ : bodyImage_;
        if (atlasDirty_ && !map.isNull()) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, map.width(), map.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                         map.constBits());
            atlasDirty_ = false;
        }

        glEnable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        shader_->bind();
        shader_->setUniformValue("transform", transform);
        shader_->setUniformValue("atlas", 0);
        const bool previewLighting = !earth || sun_.isNull();
        shader_->setUniformValue("lightDirection", previewLighting ? (eye + QVector3D(0, 0, 0.6f)).normalized() : sun_);
        shader_->setUniformValue("ambient", previewLighting ? 0.66f : 0.14f);
        shader_->setUniformValue("geographicMap", !earth);
        shader_->setUniformValue("drawGrid", false);
        drawBuffer(triangleBuffer_, GL_TRIANGLES, triangles_.size());
        if (grid_) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            shader_->setUniformValue("drawGrid", true);
            drawBuffer(edgeBuffer_, GL_LINES, edges_.size());
            glDisable(GL_BLEND);
        }
        shader_->release();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_DEPTH_TEST);

        if (!earth)
            return;
        const auto projected = [this, &transform](const QVector3D &point) {
            const QVector3D p = transform.map(point);
            return QPointF((p.x() + 1) * width() / 2.0, (1 - p.y()) * height() / 2.0);
        };
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (orbitalOverview())
            paintOrbits(painter, eye, projected);
        if (QVector3D::dotProduct(object_, eye) > 0.025f) {
            painter.setPen(QPen(QColor(20, 33, 46), 2));
            painter.setBrush(QColor(255, 204, 80));
            painter.drawEllipse(projected(reliefVertex(object_).position), 5.0, 5.0);
        }
    }

    void mousePressEvent(QMouseEvent *event) override { lastMouse_ = event->pos(); }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        const Qt::MouseButtons buttons = event->buttons();
        if (!(buttons & (Qt::LeftButton | Qt::MiddleButton)))
            return;
        const QPoint delta = event->pos() - lastMouse_;
        lastMouse_ = event->pos();
        if (buttons & Qt::MiddleButton) {
            changeTime(delta.x());
            return;
        }
        const double angularStep = 110.0 / (qMax(1, qMin(width(), height())) * zoom_);
        longitude_ = std::remainder(longitude_ - delta.x() * angularStep, 360.0);
        latitude_ = qBound(-89.5, latitude_ + delta.y() * angularStep, 89.5);
        update();
    }

    void wheelEvent(QWheelEvent *event) override
    {
        const float delta = event->angleDelta().y();
        const bool autoReturn = bodyImage_.isNull() && !orbitalOverview();
        zoom_ = qBound(0.7f, zoom_ * std::pow(1.22f, delta / 120.0f), autoReturn ? returnZoom : 4.0f);
        event->accept();
        if (autoReturn && zoom_ >= returnZoom)
            returnToLocal();
        else
            update();
    }

private:
    bool orbitalOverview() const
    {
        return bodyImage_.isNull() && (!orbits_[0].positions.isEmpty() || !orbits_[1].positions.isEmpty());
    }

    void paintOrbits(QPainter &painter, const QVector3D &eye,
                     const std::function<QPointF(const QVector3D &)> &projected) const
    {
        const auto visible = [&eye](const QVector3D &p) {
            const float depth = QVector3D::dotProduct(p, eye);
            return depth >= 0.0f || p.lengthSquared() - depth * depth >= 1.0f;
        };
        const QColor colors[] = {QColor(117, 218, 255), QColor(136, 242, 181)};
        for (int i = 0; i < int(orbits_.size()); ++i) {
            const QColor color = colors[i];
            QColor trail = color;
            trail.setAlpha(90);
            painter.setPen(QPen(trail, 1.0));
            for (const auto &path : orbits_[i].paths)
                for (int j = 1; j < path.size(); ++j)
                    if (visible(path[j - 1]) && visible(path[j]))
                        painter.drawLine(projected(path[j - 1]), projected(path[j]));
            painter.setPen(Qt::NoPen);
            painter.setBrush(color);
            const qreal radius = i == 0 ? 3.0 : 2.0;
            for (const auto &p : orbits_[i].positions)
                if (visible(p))
                    painter.drawEllipse(projected(p), radius, radius);
        }
    }

    void releaseGL()
    {
        makeCurrent();
        if (texture_)
            glDeleteTextures(1, &texture_);
        texture_ = 0;
        triangleBuffer_.destroy();
        edgeBuffer_.destroy();
        shader_.reset();
        disconnect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &GlobeSurface::releaseGL);
        doneCurrent();
    }

    void drawBuffer(QOpenGLBuffer &buffer, GLenum mode, int count)
    {
        const int position = shader_->attributeLocation("position");
        const int color = shader_->attributeLocation("surfaceColor");
        buffer.bind();
        shader_->setAttributeBuffer(position, GL_FLOAT, offsetof(Vertex, position), 3, sizeof(Vertex));
        shader_->setAttributeBuffer(color, GL_FLOAT, offsetof(Vertex, color), 3, sizeof(Vertex));
        shader_->enableAttributeArray(position);
        shader_->enableAttributeArray(color);
        glDrawArrays(mode, 0, count);
        shader_->disableAttributeArray(position);
        shader_->disableAttributeArray(color);
        buffer.release();
    }

    Vertex reliefVertex(const QVector3D &direction) const
    {
        const double latitudeSin = direction.z();
        float height = 0;
        if (bodyImage_.isNull() && std::abs(latitudeSin) < 0.99627208) {
            const double u = 0.5 + std::atan2(direction.y(), direction.x()) / (2.0 * M_PI);
            const double v = 0.5 - std::atanh(latitudeSin) / (2.0 * M_PI);
            const int x = int(u * atlasSize) % atlasSize;
            const int y = qBound(0, int(v * atlasSize), atlasSize - 1);
            const QImage &image = heightTiles_[(y / tileSize) * tileCount + x / tileSize];
            if (!image.isNull()) {
                const QRgb p = image.pixel(x % tileSize, y % tileSize);
                height = qRed(p) * 256 + qGreen(p) + qBlue(p) / 256.0f - 32768;
            }
        }
        float rgb[3];
        terrainColor(height, 1.0f, rgb);
        const float radius = 1.0 + qBound(0.0f, height, 9000.0f) * reliefScale / earthRadius;
        return {direction * radius, {rgb[0], rgb[1], rgb[2]}};
    }

    void rebuildGeometry()
    {
        QVector<Vertex> points;
        points.reserve(mesh_.directions.size());
        for (const auto &direction : mesh_.directions)
            points.append(reliefVertex(direction));
        triangles_.clear();
        edges_.clear();
        triangles_.reserve(mesh_.faces.size() * 18);
        edges_.reserve(mesh_.faces.size() * 6);
        QSet<quint64> drawn;
        for (const auto &face : mesh_.faces) {
            QVector3D direction;
            for (int index : face)
                direction += mesh_.directions[index];
            const Vertex center = reliefVertex(direction.normalized());
            for (int i = 0; i < face.size(); ++i) {
                const int a = face[i], b = face[(i + 1) % face.size()];
                triangles_ << points[a] << center << points[b];
                const quint64 edge = (quint64(qMin(a, b)) << 32) | quint32(qMax(a, b));
                if (!drawn.contains(edge)) {
                    edges_ << Vertex{points[a].position * 1.0005f, {}} << Vertex{points[b].position * 1.0005f, {}};
                    drawn.insert(edge);
                }
            }
        }
        geometryDirty_ = true;
        update();
    }

    FullereneGrid::Mesh mesh_;
    QVector<Vertex> triangles_, edges_;
    std::array<QImage, tileCount * tileCount> heightTiles_;
    QImage atlas_;
    QImage bodyImage_;
    QTimer rebuild_;
    QPoint lastMouse_;
    QVector3D object_;
    QVector3D sun_;
    std::array<SatelliteOrbits::Layer, 2> orbits_;
    double latitude_ = 35.0, longitude_ = 35.0;
    float zoom_ = 1.0f;
    bool grid_ = true;
    bool geometryDirty_ = false;
    bool atlasDirty_ = true;
    GLuint texture_ = 0;
    std::unique_ptr<QOpenGLShaderProgram> shader_;
    QOpenGLBuffer triangleBuffer_, edgeBuffer_;
};

FullereneGlobe::FullereneGlobe(TerrainStreamer *terrain, QWidget *parent)
    : QWidget(parent), terrain_(terrain), surface_(new GlobeSurface(this)),
      body_(new QComboBox(this)), status_(new QLabel(this)), attribution_(new QLabel(this)),
      gps_(new QCheckBox(tr("GPS"), this)), starlink_(new QCheckBox(tr("Starlink"), this))
{
    setAutoFillBackground(true);
    setFocusProxy(surface_);
    auto *local = new QPushButton(tr("Вернуться к полёту"), this);
    body_->addItem(tr("Земля"), QString());
    body_->addItem(tr("Венера"), QStringLiteral(":/globe/venus.jpg"));
    body_->addItem(tr("Марс"), QStringLiteral(":/globe/mars.jpg"));
    body_->addItem(tr("Луна"), QStringLiteral(":/globe/moon.jpg"));
    body_->setItemData(1, tr("Средний радиус 6052 км"), Qt::UserRole + 1);
    body_->setItemData(2, tr("Средний радиус 3390 км"), Qt::UserRole + 1);
    body_->setItemData(3, tr("Средний радиус 1737 км"), Qt::UserRole + 1);
    auto *level = new QComboBox(this);
    for (int i = 2; i <= 5; ++i)
        level->addItem(QStringLiteral("C%1").arg(20 << (2 * i)), i);
    level->setCurrentIndex(2);
    auto *grid = new QCheckBox(tr("Сетка фуллерена"), this);
    grid->setChecked(true);
    auto *controls = new QHBoxLayout;
    controls->addWidget(local);
    controls->addSpacing(8);
    controls->addWidget(body_);
    controls->addWidget(new QLabel(tr("Уровень"), this));
    controls->addWidget(level);
    controls->addWidget(grid);
    controls->addWidget(gps_);
    controls->addWidget(starlink_);
    controls->addStretch();
    auto *layout = new QVBoxLayout(this);
    layout->addLayout(controls);
    layout->addWidget(surface_, 1);
    status_->setWordWrap(true);
    attribution_->setWordWrap(true);
    layout->addWidget(status_);
    layout->addWidget(attribution_);
    connect(local, &QPushButton::clicked, this, &FullereneGlobe::localViewRequested);
    connect(body_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        surface_->setBodyTexture(body_->currentData().toString());
        surface_->centerOn(index == 0 ? terrain_->originLat() : 10.0,
                           index == 0 ? terrain_->originLon() : 0.0);
        gps_->setVisible(index == 0);
        starlink_->setVisible(index == 0);
        updateSkyAndOrbits();
    });
    connect(grid, &QCheckBox::toggled, surface_, &GlobeSurface::setGridVisible);
    connect(level, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, level] {
        surface_->setLevel(level->currentData().toInt());
    });
    for (const int key : {Qt::Key_Escape, Qt::Key_F7}) {
        auto *shortcut = new QShortcut(QKeySequence(key), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, this, &FullereneGlobe::localViewRequested);
    }
    surface_->returnToLocal = [this] { emit localViewRequested(); };
    surface_->changeTime = [this](int pixels) { emit skyTimeShiftRequested(pixels); };
    for (auto *layer : {gps_, starlink_}) {
        connect(layer, &QCheckBox::toggled, this, [this] {
            loadOrbitCatalogs();
            updateSkyAndOrbits();
        });
    }
    auto *clock = new QTimer(this);
    clock->setInterval(1000);
    connect(clock, &QTimer::timeout, this, [this] {
        if (isVisible())
            updateSkyAndOrbits();
    });
    clock->start();
}

void FullereneGlobe::selectEarth()
{
    body_->setCurrentIndex(0);
}

void FullereneGlobe::centerOn(double latitude, double longitude)
{
    surface_->centerOn(latitude, longitude);
}

void FullereneGlobe::setObjectPosition(bool valid, double latitude, double longitude)
{
    surface_->setObject(valid, latitude, longitude);
}

void FullereneGlobe::setSkyTime(bool astronomical, const QDateTime &utc)
{
    astronomical_ = astronomical;
    fixedTime_ = utc;
    updateSkyAndOrbits();
}

void FullereneGlobe::reloadTiles()
{
    delete network_;
    network_ = new QNetworkAccessManager(this);
    pending_ = heightsReady_ = imageryReady_ = 0;
    surface_->clearTiles(terrain_->imagery());
    if (terrain_->isOffline()) {
        delete orbitNetwork_;
        orbitNetwork_ = nullptr;
        requestedOrbits_.fill(false);
    }
    loadOrbitCatalogs();
    for (int y = 0; y < tileCount; ++y) {
        for (int x = 0; x < tileCount; ++x) {
            for (const bool satellite : {false, true}) {
                const auto tile = terrain_->overviewTile(tileZoom, x, y, satellite);
                if (!tile.image.isNull()) {
                    placeTile(x, y, satellite, tile.image);
                } else if (!tile.url.isEmpty()) {
                    QNetworkRequest request{QUrl(tile.url)};
                    request.setTransferTimeout(8000);
                    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                                         QNetworkRequest::NoLessSafeRedirectPolicy);
                    request.setRawHeader("User-Agent", "3DWorld fullerene globe");
                    auto *reply = network_->get(request);
                    ++pending_;
                    connect(reply, &QNetworkReply::finished, this, [this, reply, x, y, satellite, path = tile.cachePath] {
                        --pending_;
                        if (reply->error() == QNetworkReply::NoError) {
                            const QByteArray data = reply->readAll();
                            const QImage image = QImage::fromData(data);
                            if (!image.isNull() && (satellite || image.size() == QSize(tileSize, tileSize))) {
                                QDir().mkpath(QFileInfo(path).path());
                                QSaveFile file(path);
                                if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size())
                                    file.commit();
                                placeTile(x, y, satellite, image);
                            }
                        }
                        reply->deleteLater();
                        updateStatus();
                    });
                }
            }
        }
    }
    updateStatus();
}

void FullereneGlobe::placeTile(int x, int y, bool satellite, const QImage &image)
{
    surface_->setTile(x, y, satellite, image);
    if (satellite)
        ++imageryReady_;
    else
        ++heightsReady_;
}

void FullereneGlobe::updateStatus()
{
    if (body_->currentIndex() != 0) {
        status_->setText(body_->currentData(Qt::UserRole + 1).toString());
        attribution_->setText(QStringLiteral("Solar System Scope · CC BY 4.0"));
        attribution_->show();
        return;
    }
    QString message = terrain_->isOffline() ? tr("Предзагруженная карта") : tr("Через интернет");
    message += tr(" · Высоты %1/%2").arg(heightsReady_).arg(tileCount * tileCount);
    if (terrain_->imagery())
        message += tr(" · Снимки %1/%2").arg(imageryReady_).arg(tileCount * tileCount);
    if (pending_)
        message += tr(" · Загрузка (%1)").arg(pending_);
    if (gps_->isChecked())
        message += tr(" · GPS %1").arg(orbits_[0].size());
    if (starlink_->isChecked())
        message += tr(" · Starlink %1").arg(orbits_[1].size());
    if (astronomical_ || gps_->isChecked() || starlink_->isChecked()) {
        const QDateTime utc = fixedTime_.isValid() ? fixedTime_ : QDateTime::currentDateTimeUtc();
        message += tr(" · %1 UTC").arg(utc.toString(QStringLiteral("dd.MM.yyyy HH:mm")));
    }
    status_->setText(message);
    QString credit;
    if (terrain_->imagery()) {
        credit = QString::fromUtf8(overviewCredit);
        const QString source = terrain_->imagerySource();
        if (imageryReady_ > 0 && !source.isEmpty() && !source.startsWith(QLatin1String("Sentinel-2 cloudless - https://s2maps.eu")))
            credit += QStringLiteral(" · ") + source;
    }
    if (gps_->isChecked() || starlink_->isChecked()) {
        if (!credit.isEmpty())
            credit += QStringLiteral(" · ");
        credit += tr("Орбитальные элементы CelesTrak · Расчётные положения");
    }
    attribution_->setText(credit);
    attribution_->setVisible(!credit.isEmpty());
}

void FullereneGlobe::loadOrbitCatalogs()
{
    const QCheckBox *layers[] = {gps_, starlink_};
    const QString groups[] = {QStringLiteral("gps-ops"), QStringLiteral("starlink")};
    const QString bundled[] = {QStringLiteral(":/globe/gps.csv"), QStringLiteral(":/globe/starlink.csv")};
    const int limit[] = {64, 96};
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/orbits");
    for (int i = 0; i < 2; ++i) {
        if (!layers[i]->isChecked())
            continue;
        const auto path = cache + QLatin1Char('/') + groups[i] + QStringLiteral(".csv");
        if (orbits_[i].isEmpty()) {
            QFile saved(path);
            if (saved.open(QIODevice::ReadOnly))
                orbits_[i] = SatelliteOrbits::readGpCsv(saved.readAll(), limit[i]);
            if (orbits_[i].isEmpty()) {
                QFile file(bundled[i]);
                if (file.open(QIODevice::ReadOnly))
                    orbits_[i] = SatelliteOrbits::readGpCsv(file.readAll(), limit[i]);
            }
        }
        const QDateTime modified = QFileInfo(path).lastModified();
        if (terrain_->isOffline() || requestedOrbits_[i] ||
            (modified.isValid() && modified.secsTo(QDateTime::currentDateTimeUtc()) < 12 * 3600))
            continue;
        if (!orbitNetwork_)
            orbitNetwork_ = new QNetworkAccessManager(this);
        QNetworkRequest request(QUrl(QStringLiteral("https://celestrak.org/NORAD/elements/gp.php?GROUP=%1&FORMAT=csv").arg(groups[i])));
        request.setTransferTimeout(10000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        auto *reply = orbitNetwork_->get(request);
        requestedOrbits_[i] = true;
        connect(reply, &QNetworkReply::finished, this, [this, reply, cache, path, i, maxCount = limit[i]] {
            if (reply->error() == QNetworkReply::NoError) {
                const auto contents = reply->readAll();
                const auto elements = SatelliteOrbits::readGpCsv(contents, maxCount);
                if (!elements.isEmpty()) {
                    orbits_[i] = elements;
                    QDir().mkpath(cache);
                    QSaveFile file(path);
                    if (file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size())
                        file.commit();
                    if (isVisible())
                        updateSkyAndOrbits();
                }
            }
            reply->deleteLater();
        });
    }
}

void FullereneGlobe::updateSkyAndOrbits()
{
    const QDateTime utc = fixedTime_.isValid() ? fixedTime_ : QDateTime::currentDateTimeUtc();
    if (astronomical_) {
        View3DSky sky;
        sky.setObservation(true, 0.0, 0.0, utc.toMSecsSinceEpoch());
        const auto sun = sky.sunDirection();
        surface_->setSun(QVector3D(sun.y, sun.z, sun.x));
    } else {
        surface_->setSun({});
    }
    if (body_->currentIndex() == 0) {
        surface_->setOrbits(gps_->isChecked() ? SatelliteOrbits::project(orbits_[0], utc) : SatelliteOrbits::Layer{},
                            starlink_->isChecked() ? SatelliteOrbits::project(orbits_[1], utc) : SatelliteOrbits::Layer{});
    }
    updateStatus();
}
