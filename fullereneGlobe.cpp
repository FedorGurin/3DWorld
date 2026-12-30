#include "fullereneGlobe.h"

#include "fullereneGrid.h"
#include "fractalHeight.h"
#include "globeImagery.h"
#include "solarSystem.h"
#include "starCatalog.h"
#include "terrainColor.h"
#include "terrainStreamer.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QLabel>
#include <QLineF>
#include <QLocale>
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
#include <QQuaternion>
#include <QSaveFile>
#include <QSet>
#include <QShortcut>
#include <QStandardPaths>
#include <QTimer>
#include <QToolTip>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QtMath>
#include <QtConcurrentRun>
#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>

namespace {

constexpr int tileZoom = 2;
constexpr int tileCount = 1 << tileZoom;
constexpr int tileSize = 256;
constexpr int atlasSize = tileCount * tileSize;
using FullereneGrid::earthRadius;
constexpr float overviewReliefScale = 35.0f;
constexpr float returnZoom = 56.0f;
constexpr float regionRequestStart = 9.0f;
constexpr float regionBlendStart = 24.0f;
constexpr float globeExtent = 1.16f;
constexpr float patchFadeMs = 170.0f;
constexpr char overviewMap[] = ":/globe/earth.jpg";
constexpr char overviewCredit[] = "Sentinel-2 cloudless 2016 · EOX IT Services GmbH · "
                                  "Modified Copernicus Sentinel data 2016 · CC BY 4.0";

struct Body {
    float radius;
    const char *map;
};

const std::array<Body, 4> bodies{{
    {1.0f, nullptr},
    {6051800.0 / earthRadius, ":/globe/venus.jpg"},
    {3389500.0 / earthRadius, ":/globe/mars.jpg"},
    {1737400.0 / earthRadius, ":/globe/moon.jpg"},
}};

float smoothStep(float from, float to, float value)
{
    const float t = qBound(0.0f, (value - from) / (to - from), 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

constexpr char vertexShader[] = R"GLSL(
    attribute vec3 position;
    attribute vec3 surfaceColor;
    uniform mat4 transform;
    uniform bool geographicMap;
    uniform bool drawGrid;
    uniform float reliefScale;
    varying vec3 direction;
    varying vec3 baseColor;
    void main() {
        direction = position;
        baseColor = surfaceColor;
        vec3 radial = normalize(position);
        vec3 surface = geographicMap ? radial : radial * (1.0 + (length(position) - 1.0) * reliefScale);
        if (drawGrid)
            surface *= 1.0006;
        gl_Position = transform * vec4(surface, 1.0);
    }
)GLSL";

constexpr char fragmentShader[] = R"GLSL(
    uniform sampler2D atlas;
    uniform sampler2D oldPatch;
    uniform sampler2D newPatch;
    uniform sampler2D retainedPatch;
    uniform vec4 oldBounds;
    uniform vec4 newBounds;
    uniform vec4 retainedBounds;
    uniform bool retainedAboveOld;
    uniform bool retainedAboveNew;
    uniform float patchFade;
    uniform float gridOpacity;
    uniform vec3 lightDirection;
    uniform float ambient;
    uniform bool drawGrid;
    uniform bool geographicMap;
    varying vec3 direction;
    varying vec3 baseColor;
    vec4 region(sampler2D patch, vec4 bounds, vec2 uv) {
        if (bounds.z <= 0.0)
            return vec4(0.0);
        vec2 p = vec2(mod(uv.x - bounds.x, 1.0), uv.y - bounds.y) / bounds.zw;
        if (any(lessThan(p, vec2(0.0))) || any(greaterThan(p, vec2(1.0))))
            return vec4(0.0);
        vec4 sampleColor = texture2D(patch, p);
        vec2 edge = smoothstep(vec2(0.0), vec2(0.035), min(p, 1.0 - p));
        float coverage = (bounds.z >= 1.0 ? 1.0 : edge.x) * (bounds.w >= 1.0 ? 1.0 : edge.y);
        return vec4(sampleColor.rgb, sampleColor.a * coverage);
    }
    vec3 over(vec3 base, vec4 patch) {
        return mix(base, patch.rgb, patch.a);
    }
    vec3 patchColor(vec2 uv, vec3 base) {
        vec4 retained = region(retainedPatch, retainedBounds, uv);
        vec4 previous = region(oldPatch, oldBounds, uv);
        vec4 next = region(newPatch, newBounds, uv);
        vec3 oldColor = retainedAboveOld ? over(over(base, previous), retained) : over(over(base, retained), previous);
        vec3 newColor = retainedAboveNew ? over(over(base, next), retained) : over(over(base, retained), next);
        return mix(oldColor, newColor, patchFade);
    }
    void main() {
        if (drawGrid) {
            gl_FragColor = vec4(0.69, 0.86, 0.94, gridOpacity);
            return;
        }
        vec3 normal = normalize(direction);
        const float tau = 6.28318530718;
        vec3 color = baseColor;
        float longitude = 0.5 + atan(normal.y, normal.x) / tau;
        if (geographicMap) {
            float latitude = 0.5 - asin(clamp(normal.z, -1.0, 1.0)) / (tau * 0.5);
            vec2 uv = vec2(longitude, latitude);
            color = texture2D(atlas, uv).rgb;
            color = patchColor(uv, color);
        } else if (abs(normal.z) < 0.99627208) {
            // Web Mercator has no tiles beyond about 85 degrees latitude.
            float latitude = 0.5 - log((1.0 + normal.z) / (1.0 - normal.z)) / (2.0 * tau);
            vec2 uv = vec2(longitude, latitude);
            vec4 image = texture2D(atlas, uv);
            float coverage = 1.0 - smoothstep(0.994, 0.99627208, abs(normal.z));
            vec3 mapped = patchColor(uv, mix(color, image.rgb, image.a));
            color = mix(color, mapped, coverage);
        }
        float light = ambient + (1.0 - ambient) * max(0.0, dot(normal, lightDirection));
        gl_FragColor = vec4(color * light, 1.0);
    }
)GLSL";

constexpr char starVertexShader[] = R"GLSL(
    attribute vec3 direction;
    attribute vec3 tint;
    uniform mat4 camera;
    uniform vec2 field;
    varying vec3 color;
    void main() {
        vec3 ray = (camera * vec4(direction, 0.0)).xyz;
        gl_Position = vec4(ray.xy / field, -0.999 * ray.z, -ray.z);
        gl_PointSize = 1.0 + 1.8 * tint.r;
        color = tint;
    }
)GLSL";

constexpr char starFragmentShader[] = R"GLSL(
    varying vec3 color;
    void main() { gl_FragColor = vec4(color, 1.0); }
)GLSL";

struct Vertex {
    QVector3D position;
    QVector3D color;
};

struct BodyMarker {
    QPointF center;
    qreal radius = 0.0;
    bool visible = false;
};

struct SatelliteMarker {
    QPointF center;
    QColor color;
    SatelliteOrbits::Identifier identifier;
};

QVector3D vector(const glm::dvec3 &p)
{
    return {float(p.x), float(p.y), float(p.z)};
}

bool patchesOverlap(const QVector4D &a, const QVector4D &b)
{
    const QRectF first(a.x(), a.y(), a.z(), a.w()), second(b.x(), b.y(), b.z(), b.w());
    return first.intersects(second) || first.intersects(second.translated(-1, 0)) ||
           first.intersects(second.translated(1, 0));
}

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
        setMouseTracking(true);
        rebuild_.setSingleShot(true);
        rebuild_.setInterval(80);
        connect(&rebuild_, &QTimer::timeout, this, &GlobeSurface::rebuildGeometry);
        hoverDelay_.setSingleShot(true);
        hoverDelay_.setInterval(130);
        connect(&hoverDelay_, &QTimer::timeout, this, [this] {
            tileCursor_ = lastMouse_;
            update();
        });
        animation_.setStartValue(0.0f);
        animation_.setEndValue(1.0f);
        connect(&animation_, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            const float t = value.toFloat();
            if (flying_) {
                const double travel = smoothStep(0.28f, 0.72f, t);
                center_ = startCenter_ + (frame_.positions[body_] - startCenter_) * travel;
                zoom_ = t < 0.5f
                    ? interpolateZoom(startZoom_, travelZoom_, smoothStep(0.0f, 0.42f, t))
                    : interpolateZoom(travelZoom_, 1.0f / bodies[body_].radius, smoothStep(0.58f, 1.0f, t));
                const float turn = smoothStep(0.06f, 0.32f, t) * (1.0f - smoothStep(0.68f, 0.96f, t));
                flightEye_ = QQuaternion::slerp(QQuaternion(), travelTurn_, turn).rotatedVector(travelStartEye_);
            } else if (approaching_) {
                const auto target = object_.isNull() ? regionalDirection_ : object_;
                const auto turn = QQuaternion::rotationTo(approachStartEye_, target);
                approachEye_ = QQuaternion::slerp(QQuaternion(), turn, smoothStep(0.0f, 0.56f, t))
                                                    .rotatedVector(approachStartEye_);
                zoom_ = t < 0.34f
                    ? interpolateZoom(startZoom_, approachWide_, smoothStep(0.0f, 0.34f, t))
                    : interpolateZoom(approachWide_, returnZoom, smoothStep(0.34f, 1.0f, t));
            } else {
                zoom_ = interpolateZoom(startZoom_, targetZoom_, smoothStep(0.0f, 1.0f, t));
                if (!zoomAnchor_.isNull())
                    holdZoomAnchor();
            }
            if (regionalTransition && regionalBlend() > 0.0f)
                regionalTransition(returnZoom / zoom_);
            update();
        });
        connect(&animation_, &QVariantAnimation::finished, this, [this] {
            if (flying_) {
                targetZoom_ = zoom_;
                flying_ = false;
                if (approachAfterFlight_) {
                    approachAfterFlight_ = false;
                    startApproach();
                }
            } else if (approaching_) {
                approaching_ = false;
                targetZoom_ = zoom_;
                objectApproachFinished();
            } else if (body_ == 0 && targetZoom_ >= returnZoom) {
                returnToLocal();
            }
        });
        setLevel(4);
    }

    ~GlobeSurface() override
    {
        if (isValid())
            releaseGL();
    }

    void centerOn(double latitude, double longitude)
    {
        animation_.stop();
        flying_ = false;
        approaching_ = approachAfterFlight_ = false;
        body_ = 0;
        center_ = frame_.positions.front();
        latitude_ = qBound(-89.5, latitude, 89.5);
        longitude_ = longitude;
        regionalDirection_ = FullereneGrid::direction(latitude_, longitude_);
        zoomAnchor_ = viewUp_ = {};
        viewPan_ = {};
        manualView_ = false;
        zoom_ = targetZoom_ = 1.0f;
        update();
    }

    void setRegionalFrame(const QImage &frame, bool fromRegionalZoom, const QPointF &cursor)
    {
        regionalCursor_ = cursor;
        if (fromRegionalZoom)
            viewPan_ = cursor - QPointF(0.5, 0.5);
        regionalFramePan_ = viewPan_;
        updateRegionalFrame(frame, 1.0f);
        if (fromRegionalZoom) {
            zoom_ = targetZoom_ = returnZoom;
            zoomTo(returnZoom / 1.20f);
        }
    }

    void updateRegionalFrame(const QImage &frame, float factor)
    {
        regionalFrame_ = frame;
        regionalFrameFactor_ = factor;
        update();
    }

    void setPatch(GlobeImagery::Patch patch)
    {
        if (patch.body != retainedPatch_.body)
            retainedPatch_ = {};
        if (patch_.body == patch.body && patch_.imageZoom > patch.imageZoom &&
            (patch_.imageZoom >= retainedPatch_.imageZoom || !patchesOverlap(patch_.bounds, retainedPatch_.bounds))) {
            retainedPatch_ = patch_;
            retainedPatchDirty_ = true;
        }
        std::swap(oldPatch_, patch_);
        std::swap(oldDetailTexture_, detailTexture_);
        patch_ = std::move(patch);
        patchDirty_ = true;
        patchClock_.restart();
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

    void flyTo(int body)
    {
        if (body == body_)
            return;
        travelStartEye_ = viewingDirection();
        animation_.stop();
        zoomAnchor_ = viewUp_ = {};
        viewPan_ = {};
        manualView_ = false;
        approaching_ = approachAfterFlight_ = false;
        flying_ = true;
        body_ = body;
        startCenter_ = center_;
        startZoom_ = zoom_;
        const auto distance = glm::length(frame_.positions[body] - center_);
        travelZoom_ = qMin(zoom_, float(1.65 / qMax(1.0, distance)));
        travelTurn_ = QQuaternion::rotationTo(travelStartEye_, vector(frame_.eclipticNorth));
        flightEye_ = travelStartEye_;
        animation_.setDuration(2100);
        animation_.start();
    }

    void approachObject(double latitude, double longitude)
    {
        regionalDirection_ = FullereneGrid::direction(latitude, longitude);
        if (flying_)
            approachAfterFlight_ = true;
        else
            startApproach();
    }

    void setTile(int x, int y, bool satellite, const QImage &image)
    {
        if (satellite) {
            QPainter painter(&atlas_);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(QRect(x * tileSize, y * tileSize, tileSize, tileSize), image);
            atlasDirty_ = true;
        } else {
            heightTiles_[y * tileCount + x] = image;
            if (!rebuild_.isActive())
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

    void setOrbits(std::array<SatelliteOrbits::Layer, 3> layers)
    {
        const bool hadOrbits = orbitalOverview();
        orbits_ = std::move(layers);
        if (!hadOrbits && orbitalOverview() && !flying_) {
            float range = 1.0f;
            for (const auto &layer : orbits_)
                range = qMax(range, layer.radius);
            zoomTo(qMin(zoom_, 1.0f / range));
        }
        update();
    }

    void setSun(const QVector3D &sun)
    {
        if (sun != sun_) {
            sun_ = sun;
            update();
        }
    }

    void setFrame(SolarSystem::Frame frame)
    {
        frame_ = std::move(frame);
        if (!flying_)
            center_ = frame_.positions[body_];
        update();
    }

    double distanceFromEarthKm(int body) const
    {
        return glm::length(frame_.positions[body]) * (earthRadius / 1000.0);
    }

    float regionalBlend() const
    {
        return body_ == 0 && !flying_ && !regionalFrame_.isNull()
            ? smoothStep(regionBlendStart, returnZoom, zoom_) : 0.0f;
    }

    void showSystem()
    {
        animation_.stop();
        flying_ = false;
        approaching_ = approachAfterFlight_ = false;
        center_ = frame_.positions[body_];
        viewPan_ = {};
        viewUp_ = {};
        const QVector3D eye = vector(frame_.eclipticNorth);
        latitude_ = qRadiansToDegrees(std::asin(eye.z()));
        longitude_ = qRadiansToDegrees(std::atan2(eye.y(), eye.x()));
        zoomTo(overviewZoom());
    }

    std::function<void()> returnToLocal;
    std::function<void(int)> changeTime;
    std::function<void(int)> chooseBody;
    std::function<void()> objectApproachFinished;
    std::function<void(int, const QVector3D &, float)> imageryView;
    std::function<void(float)> regionalTransition;
    std::function<void(double, double, const QPointF &, float, double)> regionalTarget;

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
        glGenTextures(int(textures_.size()), textures_.data());
        for (std::size_t i = 1; i < bodies.size(); ++i)
            uploadTexture(textures_[i], QImage(QString::fromLatin1(bodies[i].map)).convertToFormat(QImage::Format_RGBA8888));
        oldDetailTexture_ = textures_[bodies.size()];
        detailTexture_ = textures_[bodies.size() + 1];
        retainedDetailTexture_ = textures_[bodies.size() + 2];
        if (!oldPatch_.image.isNull())
            uploadTexture(oldDetailTexture_, oldPatch_.image, false);
        initializeStars();
        geometryDirty_ = atlasDirty_ = patchDirty_ = retainedPatchDirty_ = true;
    }

    void paintGL() override
    {
        glClearColor(0.009f, 0.015f, 0.030f, 1.0f);
        glDepthMask(GL_TRUE);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        if (!shader_) {
            QPainter painter(this);
            painter.setPen(Qt::white);
            painter.drawText(rect(), Qt::AlignCenter, tr("OpenGL не смог отрисовать глобус"));
            return;
        }

        const QVector3D eye = viewingDirection();
        const float blend = regionalBlend();
        const float aspect = float(width()) / qMax(1, height());
        const float extent = globeExtent / zoom_;
        const float w = extent * qMax(1.0f, aspect), h = extent * qMax(1.0f, 1.0f / aspect);
        const float reliefScale = 1.0f + (overviewReliefScale - 1.0f) * (1.0f - smoothStep(1.0f, regionRequestStart, zoom_));
        const float patchFade = patchClock_.isValid() ? smoothStep(0.0f, patchFadeMs, patchClock_.elapsed()) : 1.0f;
        const QMatrix4x4 orientation = viewRotation(eye);
        if (imageryView && (!flying_ || zoom_ * bodies[body_].radius > 0.80f)) {
            const float relativeZoom = zoom_ * bodies[body_].radius;
            const bool hover = rect().contains(tileCursor_);
            const QPoint pixel = hover ? tileCursor_ : rect().center();
            const QPointF cursor(double(pixel.x()) / qMax(1, width()), double(pixel.y()) / qMax(1, height()));
            const QVector3D point = diskPoint(cursor, zoom_);
            const bool visiblePoint = !flying_ && !approaching_ && !point.isNull();
            const auto focus = visiblePoint ? orientation.transposed().mapVector(point) : eye;
            const float detail = visiblePoint && hover ? qMax(1.25f, relativeZoom) : relativeZoom;
            imageryView(body_, focus, detail);
        }
        paintStars(orientation, aspect);

        QMatrix4x4 transform;
        transform.ortho(-w, w, -h, h, -3.0f, 3.0f);
        const QVector3D pan(2.0 * w * viewPan_.x(), -2.0 * h * viewPan_.y(), 0.0f);
        const auto cameraPoint = [&](const glm::dvec3 &point) {
            return orientation.mapVector(vector(point - center_)) + pan;
        };
        const auto screen = [&](const QVector3D &p) {
            return QPointF((1 + p.x() / w) * width() / 2.0, (1 - p.y() / h) * height() / 2.0);
        };
        const auto projectEarth = [&](const QVector3D &point) {
            return screen(cameraPoint(glm::dvec3(point.x(), point.y(), point.z())));
        };
        if (geometryDirty_) {
            triangleBuffer_.bind();
            triangleBuffer_.allocate(triangles_.constData(), triangles_.size() * sizeof(Vertex));
            edgeBuffer_.bind();
            edgeBuffer_.allocate(edges_.constData(), edges_.size() * sizeof(Vertex));
            geometryDirty_ = false;
        }
        glActiveTexture(GL_TEXTURE0);
        if (atlasDirty_ && !atlas_.isNull()) {
            uploadTexture(textures_.front(), atlas_);
            atlasDirty_ = false;
        }
        if (patchDirty_) {
            uploadTexture(detailTexture_, patch_.image, false);
            patchDirty_ = false;
        }
        if (retainedPatchDirty_) {
            uploadTexture(retainedDetailTexture_, retainedPatch_.image, false, true);
            retainedPatchDirty_ = false;
        }
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, oldDetailTexture_);
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, detailTexture_);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, retainedDetailTexture_);
        glActiveTexture(GL_TEXTURE0);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LESS);
        glDisable(GL_BLEND);
        shader_->bind();
        shader_->setUniformValue("atlas", 0);
        shader_->setUniformValue("oldPatch", 1);
        shader_->setUniformValue("newPatch", 2);
        shader_->setUniformValue("retainedPatch", 3);
        shader_->setUniformValue("patchFade", patchFade);
        shader_->setUniformValue("reliefScale", reliefScale);

        std::array<QVector3D, bodies.size()> positions;
        std::array<int, bodies.size()> paintOrder{0, 1, 2, 3};
        for (int i : paintOrder)
            positions[i] = cameraPoint(frame_.positions[i]);
        std::sort(paintOrder.begin(), paintOrder.end(), [&positions](int a, int b) {return positions[a].z() < positions[b].z();});
        for (int i : paintOrder) {
            const Body &body = bodies[i];
            const auto &center = positions[i];
            const float radius = body.radius * (i == 0 ? 1.05f : 1.0f);
            const bool visible = std::abs(center.x()) <= w + radius && std::abs(center.y()) <= h + radius;
            markers_[i] = {screen(center), body.radius * height() * 0.5 / h, visible};
            if (!visible || markers_[i].radius < 0.5)
                continue;
            // The bodies never intersect. Draw distant ones first and use a separate depth range
            // for each sphere so terrain detail retains precision even at interplanetary distances.
            glClear(GL_DEPTH_BUFFER_BIT);
            QMatrix4x4 model = transform;
            model.translate(center.x(), center.y(), 0.0f);
            model *= orientation;
            model.scale(body.radius);
            glBindTexture(GL_TEXTURE_2D, textures_[i]);
            const bool earth = i == 0;
            const bool previewLighting = earth && sun_.isNull();
            const auto bodySun = vector(frame_.sun - frame_.positions[i]).normalized();
            shader_->setUniformValue("transform", model);
            shader_->setUniformValue("lightDirection", previewLighting ? (eye + QVector3D(0, 0, 0.6f)).normalized()
                                                                       : earth ? sun_ : bodySun);
            shader_->setUniformValue("ambient", previewLighting ? 0.66f : earth ? 0.14f : 0.40f);
            shader_->setUniformValue("geographicMap", !earth);
            shader_->setUniformValue("oldBounds", oldPatch_.body == i ? oldPatch_.bounds : QVector4D());
            shader_->setUniformValue("newBounds", patch_.body == i ? patch_.bounds : QVector4D());
            shader_->setUniformValue("retainedBounds", retainedPatch_.body == i ? retainedPatch_.bounds : QVector4D());
            shader_->setUniformValue("retainedAboveOld", retainedPatch_.imageZoom > oldPatch_.imageZoom);
            shader_->setUniformValue("retainedAboveNew", retainedPatch_.imageZoom > patch_.imageZoom);
            shader_->setUniformValue("drawGrid", false);
            drawBuffer(triangleBuffer_, GL_TRIANGLES, triangles_.size());
            const float gridOpacity = 0.31f * (1.0f - smoothStep(2.0f, 6.0f, zoom_ * body.radius));
            if (grid_ && markers_[i].radius >= 54 && gridOpacity > 0.0f) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                shader_->setUniformValue("drawGrid", true);
                shader_->setUniformValue("gridOpacity", gridOpacity);
                drawBuffer(edgeBuffer_, GL_LINES, edges_.size());
                glDisable(GL_BLEND);
            }
        }
        shader_->release();
        glBindTexture(GL_TEXTURE_2D, 0);
        glDisable(GL_DEPTH_TEST);

        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        satelliteMarkers_.clear();
        if (orbitalOverview() && zoom_ > 0.02f)
            paintOrbits(painter, eye, projectEarth);
        if (body_ == 0 && zoom_ > 0.35f && QVector3D::dotProduct(object_, eye) > 0.025f) {
            painter.setPen(QPen(QColor(20, 33, 46), 2));
            painter.setBrush(QColor(255, 204, 80));
            const float radius = 1.0f + (reliefVertex(object_).position.length() - 1.0f) * reliefScale;
            painter.drawEllipse(projectEarth(object_ * radius), 5.0, 5.0);
        }
        if (zoom_ < 0.67f)
            paintMarkers(painter);
        if (blend > 0.0f) {
            painter.setOpacity(blend);
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            // The flight frame can arrive several ticks after the globe changes scale.
            // Align it around the geographic anchor at the scale actually being drawn.
            const double scale = regionalFrameFactor_ * zoom_ / returnZoom;
            const QPointF offset = viewPan_ - regionalFramePan_ + regionalCursor_ * (1.0 - scale);
            painter.drawImage(QRectF(offset.x() * width(), offset.y() * height(),
                                     scale * width(), scale * height()), regionalFrame_);
        }
        if (patchFade < 1.0f)
            QTimer::singleShot(16, this, [this] { update(); });
    }

    bool event(QEvent *event) override
    {
        if (event->type() == QEvent::ToolTip) {
            const auto *help = static_cast<QHelpEvent *>(event);
            const SatelliteOrbits::Identifier *identifier = nullptr;
            qreal nearest = 10.0;
            for (const auto &marker : satelliteMarkers_) {
                const qreal distance = QLineF(help->pos(), marker.center).length();
                if (distance < nearest) {
                    identifier = &marker.identifier;
                    nearest = distance;
                }
            }
            if (identifier) {
                QString tip = identifier->name.toHtmlEscaped();
                if (!identifier->norad.isEmpty())
                    tip += tr("<br>NORAD %1").arg(identifier->norad.toHtmlEscaped());
                if (!identifier->international.isEmpty())
                    tip += tr("<br>Международное обозначение %1").arg(identifier->international.toHtmlEscaped());
                QToolTip::showText(help->globalPos(), tip, this);
                return true;
            }
        }
        return QOpenGLWidget::event(event);
    }

    void mousePressEvent(QMouseEvent *event) override
    {
        pressPosition_ = lastMouse_ = event->pos();
        mouseDragged_ = false;
    }

    void mouseReleaseEvent(QMouseEvent *event) override
    {
        lastMouse_ = event->pos();
        hoverDelay_.start();
        if (event->button() != Qt::LeftButton || flying_ || approaching_ || mouseDragged_ ||
            (event->pos() - pressPosition_).manhattanLength() > 5 || zoom_ >= 0.67f)
            return;
        int picked = -1;
        qreal nearest = 12.0;
        for (int i = 0; i < int(markers_.size()); ++i) {
            const auto &marker = markers_[i];
            const auto distance = QLineF(event->pos(), marker.center).length();
            if (marker.visible && distance <= qMax(12.0, marker.radius) && (picked < 0 || distance < nearest)) {
                picked = i;
                nearest = distance;
            }
        }
        if (picked >= 0)
            chooseBody(picked);
    }

    void mouseMoveEvent(QMouseEvent *event) override
    {
        const Qt::MouseButtons buttons = event->buttons();
        const QPoint delta = event->pos() - lastMouse_;
        lastMouse_ = event->pos();
        if (!(buttons & (Qt::LeftButton | Qt::RightButton | Qt::MiddleButton))) {
            hoverDelay_.start();
            return;
        }
        mouseDragged_ |= (event->pos() - pressPosition_).manhattanLength() > 5;
        hoverDelay_.stop();
        tileCursor_ = {-1, -1};
        if (buttons & Qt::MiddleButton) {
            changeTime(delta.x());
            return;
        }
        if (flying_ || approaching_ || delta.isNull())
            return;
        if (animation_.state() == QAbstractAnimation::Running) {
            animation_.stop();
            targetZoom_ = zoom_;
        }

        const QVector3D eye = viewingDirection();
        manualView_ = true;
        if (buttons & Qt::LeftButton) {
            viewPan_ += QPointF(double(delta.x()) / qMax(1, width()), double(delta.y()) / qMax(1, height()));
            // Keep the displayed orientation if the drag interrupts a zoom.
            setViewingDirection(eye);
        } else {
            const auto screenToWorld = viewRotation(eye).transposed();
            const QVector3D up = screenToWorld.mapVector(QVector3D(0, 1, 0));
            const QVector3D right = screenToWorld.mapVector(QVector3D(1, 0, 0));
            const double degreesPerPixel = 110.0 / (qMax(1, qMin(width(), height())) * qMax(0.5f, zoom_));
            const auto turn = QQuaternion::fromAxisAndAngle(up, -delta.x() * degreesPerPixel) *
                              QQuaternion::fromAxisAndAngle(right, -delta.y() * degreesPerPixel);
            setViewingDirection(turn.rotatedVector(eye));
            viewUp_ = turn.rotatedVector(up);
            regionalFrame_ = {};
        }
        zoomAnchor_ = {};
        update();
    }

    void leaveEvent(QEvent *event) override
    {
        hoverDelay_.stop();
        tileCursor_ = {-1, -1};
        update();
        QOpenGLWidget::leaveEvent(event);
    }

    void wheelEvent(QWheelEvent *event) override
    {
        event->accept();
        const int delta = event->angleDelta().y();
        if (flying_ || approaching_ || delta == 0)
            return;
        const float limit = body_ == 0 ? returnZoom : 16.0f / bodies[body_].radius;
        const float wide = 1.0f + 0.7f * (1.0f - smoothStep(0.015f, 0.12f, targetZoom_));
        const float next = qBound(overviewZoom() * 0.70f, targetZoom_ * std::pow(1.22f, wide * delta / 120.0f), limit);
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
        const QPointF pixel = event->position();
#else
        const QPointF pixel = event->posF();
#endif
        const QPointF cursor(pixel.x() / qMax(1, width()), pixel.y() / qMax(1, height()));
        const QVector3D eye = viewingDirection();
        const QMatrix4x4 orientation = viewRotation(eye).transposed();
        const QVector3D point = diskPoint(cursor, zoom_);
        const QVector3D anchor = point.isNull() ? QVector3D() : orientation.mapVector(point);
        tileCursor_ = lastMouse_ = pixel.toPoint();
        hoverDelay_.stop();
        const QVector3D screenUp = orientation.mapVector(QVector3D(0, 1, 0));
        if (body_ == 0 && delta > 0 && next > regionRequestStart && regionalTarget) {
            // Match the regional view to the globe's scale and screen orientation at the hand-off.
            const QVector3D target = anchor.isNull() ? eye : anchor;
            const double latitude = std::asin(qBound(-1.0f, target.z(), 1.0f));
            const double longitude = std::atan2(target.y(), target.x());
            const QVector3D east(-std::sin(longitude), std::cos(longitude), 0.0f);
            const QVector3D north = QVector3D::crossProduct(target, east);
            const auto turn = anchor.isNull() ? QQuaternion() : anchorRotation(eye, screenUp, anchor, cursor, returnZoom);
            const QVector3D up = turn.rotatedVector(screenUp);
            const double bearing = std::atan2(QVector3D::dotProduct(up, east), QVector3D::dotProduct(up, north));
            regionalCursor_ = anchor.isNull() ? QPointF(0.5, 0.5) : cursor;
            setViewingDirection(eye);
            manualView_ = true;
            regionalFramePan_ = viewPan_;
            regionalTarget(qRadiansToDegrees(latitude), qRadiansToDegrees(longitude), regionalCursor_,
                           qMax(1.0f, returnZoom / qMax(regionRequestStart, zoom_)), bearing);
        }
        zoomTo(next, anchor, cursor, eye, screenUp);
    }

private:
    QMatrix4x4 viewRotation(const QVector3D &eye) const
    {
        const QVector3D north = std::abs(eye.z()) > 0.9999f ? QVector3D(0, 1, 0) : QVector3D(0, 0, 1);
        const QVector3D up = viewUp_.isNull() || flying_ || approaching_ ? north : viewUp_;
        QMatrix4x4 result;
        result.lookAt(eye, QVector3D(), up);
        result(2, 3) = 0.0f;
        return result;
    }

    QVector3D diskPoint(QPointF cursor, float zoom, bool clamp = false) const
    {
        const float aspect = float(width()) / qMax(1, height());
        const float extent = globeExtent / (zoom * bodies[body_].radius);
        cursor -= viewPan_;
        QVector2D xy((2.0 * cursor.x() - 1.0) * extent * qMax(1.0f, aspect),
                     (1.0 - 2.0 * cursor.y()) * extent * qMax(1.0f, 1.0f / aspect));
        if (xy.lengthSquared() >= 1.0f) {
            if (!clamp)
                return {};
            xy.normalize();
        }
        return QVector3D(xy.x(), xy.y(), std::sqrt(qMax(0.0f, 1.0f - xy.lengthSquared())));
    }

    QQuaternion anchorRotation(const QVector3D &eye, const QVector3D &up, const QVector3D &anchor,
                               const QPointF &cursor, float zoom) const
    {
        const QVector3D point = diskPoint(cursor, zoom, true);
        const QVector3D right = QVector3D::crossProduct(up, eye);
        const QVector3D before = point.x() * right + point.y() * up + point.z() * eye;
        return QQuaternion::rotationTo(before, anchor);
    }

    void holdZoomAnchor()
    {
        const auto turn = anchorRotation(zoomStartEye_, zoomStartUp_, zoomAnchor_, zoomCursor_, zoom_);
        setViewingDirection(turn.rotatedVector(zoomStartEye_));
        viewUp_ = turn.rotatedVector(zoomStartUp_);
    }

    void setViewingDirection(const QVector3D &eye)
    {
        latitude_ = qRadiansToDegrees(std::asin(qBound(-1.0f, eye.z(), 1.0f)));
        longitude_ = qRadiansToDegrees(std::atan2(eye.y(), eye.x()));
    }

    void startApproach()
    {
        approachStartEye_ = viewingDirection();
        animation_.stop();
        viewPan_ = regionalFramePan_ = {};
        regionalCursor_ = QPointF(0.5, 0.5);
        approaching_ = true;
        approachEye_ = approachStartEye_;
        startZoom_ = zoom_;
        approachWide_ = qMin(zoom_, 2.0f);
        animation_.setDuration(1750);
        animation_.start();
    }

    QVector3D viewingDirection() const
    {
        if (flying_)
            return flightEye_;
        if (approaching_)
            return approachEye_;
        const QVector3D eye = FullereneGrid::direction(latitude_, longitude_);
        const float blend = regionalBlend();
        if (blend == 0.0f || manualView_ || !zoomAnchor_.isNull())
            return eye;
        const auto turn = QQuaternion::rotationTo(eye, regionalDirection_);
        return QQuaternion::slerp(QQuaternion(), turn, blend).rotatedVector(eye);
    }

    float overviewZoom() const
    {
        double range = 1.0;
        for (const auto &position : frame_.positions)
            range = qMax(range, glm::length(position - frame_.positions[body_]));
        return float(0.94 / range);
    }

    void initializeStars()
    {
        starShader_ = std::make_unique<QOpenGLShaderProgram>();
        if (!starShader_->addShaderFromSourceCode(QOpenGLShader::Vertex, starVertexShader) ||
            !starShader_->addShaderFromSourceCode(QOpenGLShader::Fragment, starFragmentShader) || !starShader_->link()) {
            starShader_.reset();
            return;
        }
        QVector<Vertex> points;
        for (const CatalogStar &star : brightStars) {
            const float brightness = qBound(0.10f, (6.7f - star.magnitude) / 5.9f, 1.0f);
            const float tint = qBound(0.0f, (star.colorIndex + 0.25f) / 1.8f, 1.0f);
            points.append({{star.x, star.y, star.z}, {brightness * (0.80f + 0.20f * tint),
                           brightness * (0.89f - 0.10f * tint), brightness * (1.0f - 0.32f * tint)}});
        }
        starBuffer_.create();
        starBuffer_.bind();
        starBuffer_.allocate(points.constData(), points.size() * sizeof(Vertex));
        starBuffer_.release();
    }

    void paintStars(QMatrix4x4 orientation, float aspect)
    {
        if (!starShader_)
            return;
        orientation.rotate(-qRadiansToDegrees(frame_.sidereal), 0.0f, 0.0f, 1.0f);
        glDisable(GL_DEPTH_TEST);
        glDisable(GL_BLEND);
        glEnable(GL_VERTEX_PROGRAM_POINT_SIZE);
        starShader_->bind();
        starShader_->setUniformValue("camera", orientation);
        starShader_->setUniformValue("field", QVector2D(0.70f * qMax(1.0f, aspect), 0.70f * qMax(1.0f, 1.0f / aspect)));
        submitBuffer(*starShader_, starBuffer_, GL_POINTS, int(std::size(brightStars)), "direction", "tint");
        starShader_->release();
        glDisable(GL_VERTEX_PROGRAM_POINT_SIZE);
    }

    void paintMarkers(QPainter &painter) const
    {
        const QString names[] = {tr("Земля"), tr("Венера"), tr("Марс"), tr("Луна")};
        const QColor colors[] = {QColor(137, 200, 255), QColor(246, 211, 154), QColor(245, 157, 130), QColor(207, 217, 229)};
        for (int i = 0; i < int(markers_.size()); ++i) {
            const auto &marker = markers_[i];
            if (!marker.visible || !rect().contains(marker.center.toPoint()))
                continue;
            const qreal size = qMax(marker.radius, 4.0);
            const qreal offset = i == 3 ? -size - 20.0 : size + 5.0;
            painter.setPen(colors[i]);
            painter.setBrush(Qt::NoBrush);
            if (marker.radius < size)
                painter.drawEllipse(marker.center, size, size);
            painter.drawText(QRectF(marker.center.x() - 48.0, marker.center.y() + offset, 96.0, 18.0),
                             Qt::AlignCenter, names[i]);
        }
    }

    bool orbitalOverview() const
    {
        return body_ == 0 && !flying_ && std::any_of(orbits_.begin(), orbits_.end(),
            [](const auto &layer) { return !layer.satellites.isEmpty(); });
    }

    static float interpolateZoom(float from, float to, float amount)
    {
        return from * std::pow(to / from, amount);
    }

    void zoomTo(float zoom, const QVector3D &anchor = {}, const QPointF &cursor = {},
                const QVector3D &eye = {}, const QVector3D &up = {})
    {
        animation_.stop();
        zoomAnchor_ = anchor;
        zoomCursor_ = cursor;
        zoomStartEye_ = eye;
        zoomStartUp_ = up;
        startZoom_ = zoom_;
        targetZoom_ = zoom;
        animation_.setDuration(200);
        animation_.start();
    }

    void uploadTexture(GLuint texture, const QImage &map, bool repeat = true, bool mipmapped = false)
    {
        if (map.isNull())
            return;
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, repeat ? GL_REPEAT : GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, mipmapped ? GL_LINEAR_MIPMAP_LINEAR : GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, map.width(), map.height(), 0, GL_RGBA, GL_UNSIGNED_BYTE,
                     map.constBits());
        if (mipmapped)
            glGenerateMipmap(GL_TEXTURE_2D);
    }

    void paintOrbits(QPainter &painter, const QVector3D &eye,
                     const std::function<QPointF(const QVector3D &)> &projected)
    {
        const auto visible = [&eye](const QVector3D &p) {
            const float depth = QVector3D::dotProduct(p, eye);
            return depth >= 0.0f || p.lengthSquared() - depth * depth >= 1.0f;
        };
        const QColor colors[] = {QColor(117, 218, 255), QColor(136, 242, 181), QColor(255, 181, 104)};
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
            const qreal radius = i == 1 ? 2.0 : 3.0;
            for (const auto &satellite : orbits_[i].satellites) {
                if (!visible(satellite.position))
                    continue;
                const QPointF center = projected(satellite.position);
                if (rect().contains(center.toPoint())) {
                    painter.drawEllipse(center, radius, radius);
                    satelliteMarkers_.append({center, color, satellite.identifier});
                }
            }
        }
        if (zoom_ < 0.09f)
            return;
        QVector<QRectF> labels;
        painter.save();
        QFont font = painter.font();
        font.setPixelSize(11);
        painter.setFont(font);
        const QRectF labelArea = rect().adjusted(5, 38, -5, -60);
        for (const SatelliteMarker &marker : satelliteMarkers_) {
            const auto &id = marker.identifier;
            const QString text = id.norad.isEmpty() ? id.international : id.norad;
            if (text.isEmpty())
                continue;
            const auto size = painter.fontMetrics().size(Qt::TextSingleLine, text);
            for (const QPoint offset : {QPoint(6, -10), QPoint(6, 4), QPoint(-size.width() - 13, -10)}) {
                const QRectF label(marker.center + offset, QSize(size.width() + 6, size.height() + 2));
                if (!labelArea.contains(label) || std::any_of(labels.begin(), labels.end(),
                    [&](const QRectF &other) { return other.intersects(label); }))
                    continue;
                painter.fillRect(label, QColor(5, 14, 27, 205));
                painter.setPen(marker.color);
                painter.drawText(label, Qt::AlignCenter, text);
                labels.append(label.adjusted(-2, -1, 2, 1));
                break;
            }
        }
        painter.restore();
    }

    void releaseGL()
    {
        makeCurrent();
        glDeleteTextures(int(textures_.size()), textures_.data());
        textures_.fill(0);
        triangleBuffer_.destroy();
        edgeBuffer_.destroy();
        starBuffer_.destroy();
        shader_.reset();
        starShader_.reset();
        disconnect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &GlobeSurface::releaseGL);
        doneCurrent();
    }

    void drawBuffer(QOpenGLBuffer &buffer, GLenum mode, int count)
    {
        submitBuffer(*shader_, buffer, mode, count, "position", "surfaceColor");
    }

    void submitBuffer(QOpenGLShaderProgram &program, QOpenGLBuffer &buffer, GLenum mode, int count,
                      const char *positionName, const char *colorName)
    {
        const int position = program.attributeLocation(positionName);
        const int color = program.attributeLocation(colorName);
        buffer.bind();
        program.setAttributeBuffer(position, GL_FLOAT, offsetof(Vertex, position), 3, sizeof(Vertex));
        program.setAttributeBuffer(color, GL_FLOAT, offsetof(Vertex, color), 3, sizeof(Vertex));
        program.enableAttributeArray(position);
        program.enableAttributeArray(color);
        glDrawArrays(mode, 0, count);
        program.disableAttributeArray(position);
        program.disableAttributeArray(color);
        buffer.release();
    }

    Vertex reliefVertex(const QVector3D &direction) const
    {
        const double latitudeSin = direction.z();
        float height = 0;
        if (std::abs(latitudeSin) < 0.99627208) {
            const double u = 0.5 + std::atan2(direction.y(), direction.x()) / (2.0 * M_PI);
            const double v = 0.5 - std::atanh(latitudeSin) / (2.0 * M_PI);
            const double mapX = u * atlasSize - 0.5, mapY = v * atlasSize - 0.5;
            const int x = int(std::floor(mapX)), y = int(std::floor(mapY));
            const double spacing = 2.0 * M_PI * earthRadius * std::sqrt(1.0 - latitudeSin * latitudeSin) / atlasSize;
            std::array<double, 4> rows;
            for (int i = 0; i < 4; ++i) {
                std::array<double, 4> cells;
                for (int j = 0; j < 4; ++j)
                    cells[j] = elevationPixel(x + j - 1, y + i - 1);
                rows[i] = interpolateFractalHeight(cells, mapX - x, spacing);
            }
            const double sample = interpolateFractalHeight(rows, mapY - y, spacing);
            if (std::isfinite(sample))
                height = float(sample);
        }
        float rgb[3];
        terrainColor(height, 1.0f, rgb);
        const float radius = 1.0 + qBound(0.0f, height, 9000.0f) / earthRadius;
        return {direction * radius, {rgb[0], rgb[1], rgb[2]}};
    }

    double elevationPixel(int x, int y) const
    {
        x = (x + atlasSize) % atlasSize;
        y = qBound(0, y, atlasSize - 1);
        const QImage &image = heightTiles_[(y / tileSize) * tileCount + x / tileSize];
        if (image.isNull())
            return std::numeric_limits<double>::quiet_NaN();
        const QRgb p = image.pixel(x % tileSize, y % tileSize);
        return qRed(p) * 256 + qGreen(p) + qBlue(p) / 256.0 - 32768.0;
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
                    edges_ << points[a] << points[b];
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
    QImage regionalFrame_;
    QTimer rebuild_, hoverDelay_;
    QVariantAnimation animation_;
    QPoint pressPosition_, lastMouse_;
    bool mouseDragged_ = false;
    QPointF viewPan_, regionalFramePan_;
    QPointF regionalCursor_{0.5, 0.5};
    float regionalFrameFactor_ = 1.0f;
    QPoint tileCursor_{-1, -1};
    QPointF zoomCursor_;
    QVector3D zoomAnchor_, zoomStartEye_, zoomStartUp_, viewUp_;
    bool manualView_ = false;
    QVector3D regionalDirection_, flightEye_, travelStartEye_;
    QVector3D approachStartEye_, approachEye_;
    QQuaternion travelTurn_;
    glm::dvec3 center_{0.0}, startCenter_{0.0};
    SolarSystem::Frame frame_ = SolarSystem::at(QDateTime::currentMSecsSinceEpoch());
    std::array<BodyMarker, bodies.size()> markers_;
    QVector<SatelliteMarker> satelliteMarkers_;
    int body_ = 0;
    bool flying_ = false;
    bool approaching_ = false, approachAfterFlight_ = false;
    QVector3D object_;
    QVector3D sun_;
    std::array<SatelliteOrbits::Layer, 3> orbits_;
    double latitude_ = 35.0, longitude_ = 35.0;
    float zoom_ = 1.0f, targetZoom_ = 1.0f, startZoom_ = 1.0f, travelZoom_ = 1.0f;
    float approachWide_ = 1.0f;
    bool grid_ = true;
    bool geometryDirty_ = false;
    bool atlasDirty_ = true;
    std::array<GLuint, bodies.size() + 3> textures_{};
    GLuint oldDetailTexture_ = 0, detailTexture_ = 0, retainedDetailTexture_ = 0;
    GlobeImagery::Patch oldPatch_, patch_, retainedPatch_;
    bool patchDirty_ = true, retainedPatchDirty_ = true;
    QElapsedTimer patchClock_;
    std::unique_ptr<QOpenGLShaderProgram> shader_, starShader_;
    QOpenGLBuffer triangleBuffer_, edgeBuffer_, starBuffer_;
};

FullereneGlobe::FullereneGlobe(TerrainStreamer *terrain, QWidget *parent)
    : QWidget(parent), terrain_(terrain), surface_(new GlobeSurface(this)),
      imagery_(new GlobeImagery(terrain, this)), controls_(new QWidget(this)), footer_(new QWidget(this)),
      body_(new QComboBox(this)), status_(new QLabel(footer_)), attribution_(new QLabel(footer_)),
      orbitSwitches_{new QCheckBox(tr("GPS"), this), new QCheckBox(tr("Starlink"), this),
                     new QCheckBox(tr("ГЛОНАСС"), this)}
{
    setAutoFillBackground(true);
    setFocusProxy(surface_);
    surface_->setToolTip(tr("Левая кнопка сдвигает вид, правая поворачивает. "
                           "Колесо меняет масштаб вокруг курсора. Щелчок выбирает небесное тело."));
    auto *local = new QPushButton(tr("Вернуться к полёту"), this);
    auto *system = new QPushButton(tr("Обзор системы"), this);
    body_->addItems({tr("Земля"), tr("Венера"), tr("Марс"), tr("Луна")});
    body_->setItemData(1, tr("Средний радиус 6052 км"), Qt::UserRole + 1);
    body_->setItemData(2, tr("Средний радиус 3390 км"), Qt::UserRole + 1);
    body_->setItemData(3, tr("Средний радиус 1737 км"), Qt::UserRole + 1);
    auto *level = new QComboBox(this);
    for (int i = 2; i <= 5; ++i)
        level->addItem(QStringLiteral("C%1").arg(20 << (2 * i)), i);
    level->setCurrentIndex(2);
    auto *grid = new QCheckBox(tr("Сетка фуллерена"), this);
    grid->setChecked(true);
    auto *controls = new QHBoxLayout(controls_);
    controls->setContentsMargins(8, 6, 8, 6);
    controls->addWidget(local);
    controls->addSpacing(8);
    controls->addWidget(body_);
    controls->addWidget(system);
    for (auto *layer : orbitSwitches_)
        controls->addWidget(layer);
    controls->addSpacing(5);
    controls->addWidget(new QLabel(tr("Уровень"), this));
    controls->addWidget(level);
    controls->addWidget(grid);
    controls->addStretch();
    auto *footer = new QVBoxLayout(footer_);
    footer->setContentsMargins(8, 6, 8, 6);
    footer->setSpacing(3);
    footer->addWidget(status_);
    footer->addWidget(attribution_);
    status_->setWordWrap(true);
    attribution_->setWordWrap(true);
    footer_->setAttribute(Qt::WA_TransparentForMouseEvents);
    for (auto *overlay : {controls_, footer_})
        overlay->setStyleSheet(QStringLiteral("QWidget { background-color: rgba(11, 25, 44, 205); color: white; }"
                                               "QPushButton { background-color: #263b55; padding: 3px; }"
                                               "QComboBox { background-color: #263b55; color: white; padding: 3px;"
                                               "border: 1px solid #60758f; border-radius: 3px; }"
                                               "QComboBox QAbstractItemView { background-color: #263b55; color: white;"
                                               "selection-background-color: #466483; selection-color: white; }"
                                               "QCheckBox::indicator { width: 13px; height: 13px; background: #132238;"
                                               "border: 1px solid #8da3bc; border-radius: 3px; }"
                                               "QCheckBox::indicator:checked { background: #8bcbff; }"));
    controls_->raise();
    footer_->raise();
    connect(local, &QPushButton::clicked, this, &FullereneGlobe::localViewRequested);
    connect(system, &QPushButton::clicked, surface_, &GlobeSurface::showSystem);
    connect(body_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index) {
        surface_->flyTo(index);
        for (auto *layer : orbitSwitches_)
            layer->setVisible(index == 0);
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
    auto *follow = new QShortcut(QKeySequence(Qt::Key_1), this);
    follow->setContext(Qt::WidgetWithChildrenShortcut);
    connect(follow, &QShortcut::activated, this, &FullereneGlobe::followObjectRequested);
    surface_->returnToLocal = [this] { emit localViewRequested(); };
    surface_->objectApproachFinished = [this] { emit objectApproachFinished(); };
    surface_->changeTime = [this](int pixels) { emit skyTimeShiftRequested(pixels); };
    surface_->chooseBody = [this](int index) { body_->setCurrentIndex(index); };
    surface_->regionalTransition = [this](float factor) { emit regionalScaleChanged(factor); };
    surface_->regionalTarget = [this](double lat, double lon, const QPointF &cursor, float factor, double bearing) {
        emit regionalTargetRequested(lat, lon, cursor, factor, bearing);
    };
    surface_->imageryView = [this](int body, const QVector3D &eye, float zoom) { imagery_->updateView(body, eye, zoom); };
    imagery_->patchReady = [this](GlobeImagery::Patch patch) {
        surface_->setPatch(std::move(patch));
        updateStatus();
    };
    for (auto *layer : orbitSwitches_) {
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

void FullereneGlobe::resizeEvent(QResizeEvent *event)
{
    QWidget::resizeEvent(event);
    surface_->setGeometry(rect());
    layoutOverlays();
}

void FullereneGlobe::layoutOverlays()
{
    controls_->adjustSize();
    const int footerWidth = qMin(width(), footer_->sizeHint().width());
    const int footerHeight = footer_->layout()->heightForWidth(footerWidth);
    footer_->setGeometry(0, height() - footerHeight, footerWidth, footerHeight);
}

void FullereneGlobe::selectEarth()
{
    body_->setCurrentIndex(0);
}

void FullereneGlobe::centerOn(double latitude, double longitude)
{
    surface_->centerOn(latitude, longitude);
}

double FullereneGlobe::regionalHalfHeight(double aspect)
{
    return earthRadius * globeExtent / returnZoom * qMax(1.0, 1.0 / aspect);
}

void FullereneGlobe::setRegionalFrame(const QImage &frame, bool fromRegionalZoom, const QPointF &cursor)
{
    surface_->setRegionalFrame(frame, fromRegionalZoom, cursor);
}

void FullereneGlobe::updateRegionalFrame(const QImage &frame, float factor)
{
    surface_->updateRegionalFrame(frame, factor);
}

bool FullereneGlobe::regionalFrameVisible() const
{
    return surface_->regionalBlend() > 0.0f;
}

void FullereneGlobe::setObjectPosition(bool valid, double latitude, double longitude)
{
    surface_->setObject(valid, latitude, longitude);
}

void FullereneGlobe::approachObject(double latitude, double longitude)
{
    selectEarth();
    surface_->approachObject(latitude, longitude);
}

void FullereneGlobe::setSkyTime(bool astronomical, const QDateTime &utc)
{
    astronomical_ = astronomical;
    fixedTime_ = utc;
    updateSkyAndOrbits();
}

void FullereneGlobe::reloadTiles()
{
    ++tileGeneration_;
    delete network_;
    network_ = new QNetworkAccessManager(this);
    pending_ = heightsReady_ = imageryReady_ = 0;
    imagery_->reset();
    surface_->clearTiles(terrain_->imagery());
    if (terrain_->isOffline()) {
        delete orbitNetwork_;
        orbitNetwork_ = nullptr;
        requestedOrbits_.fill(false);
    }
    loadOrbitCatalogs();
    for (int y = 0; y < tileCount; ++y) {
        for (int x = 0; x < tileCount; ++x) {
            requestTile(x, y, false);
            if (terrain_->imagery())
                requestTile(x, y, true);
        }
    }
    updateStatus();
}

void FullereneGlobe::requestTile(int x, int y, bool satellite)
{
    const auto tile = terrain_->overviewTile(tileZoom, x, y, satellite);
    const auto generation = tileGeneration_;
    using Images = TerrainStreamer::OverviewTile::Images;
    auto *worker = new QFutureWatcher<Images>(this);
    ++pending_;
    connect(worker, &QFutureWatcher<Images>::finished, this, [this, worker, tile, x, y, satellite, generation] {
        const auto images = worker->result();
        worker->deleteLater();
        if (generation != tileGeneration_)
            return;
        if (!images.base.isNull() || tile.url.isEmpty()) {
            --pending_;
            const auto image = images.composite();
            if (!image.isNull())
                placeTile(x, y, satellite, image);
            updateStatus();
            return;
        }
        QNetworkRequest request{QUrl(tile.url)};
        request.setTransferTimeout(8000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        request.setRawHeader("User-Agent", "3DWorld fullerene globe");
        auto *reply = network_->get(request);
        connect(reply, &QNetworkReply::finished, this,
                [this, reply, x, y, satellite, generation, path = tile.cachePath, roads = images.roads] {
            reply->deleteLater();
            if (generation != tileGeneration_)
                return;
            --pending_;
            const QByteArray data = reply->error() == QNetworkReply::NoError ? reply->readAll() : QByteArray();
            const QImage image = QImage::fromData(data);
            const bool valid = !image.isNull() && (satellite || image.size() == QSize(tileSize, tileSize));
            if (valid) {
                QDir().mkpath(QFileInfo(path).path());
                QSaveFile file(path);
                if (file.open(QIODevice::WriteOnly) && file.write(data) == data.size())
                    file.commit();
            }
            const auto combined = Images{valid ? image : QImage(), roads}.composite();
            if (!combined.isNull())
                placeTile(x, y, satellite, combined);
            updateStatus();
        });
    });
    worker->setFuture(QtConcurrent::run([tile] { return tile.readImages(); }));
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
    const int body = body_->currentIndex();
    const auto sourceMode = terrain_->isOffline() ? tr("Предзагруженная карта") : tr("Через интернет");
    const int baseZoom = body == 0 ? tileZoom : 0;
    const int requested = imagery_->level(body);
    const int displayed = qMax(baseZoom, imagery_->displayedZoom(body));
    QString tileStatus = requested > displayed ? tr("Тайлы z%1 → z%2").arg(displayed).arg(requested)
                                               : tr("Тайлы z%1").arg(displayed);
    if (requested >= 0) {
        tileStatus += QStringLiteral(" · %1/%2").arg(imagery_->readyCount()).arg(imagery_->visibleCount());
        if (imagery_->loading())
            tileStatus += tr(" · Загрузка");
    }
    if (body != 0) {
        const qint64 unit = body == 3 ? 100 : 100000;
        const QString distance = QLocale().toString(qRound64(surface_->distanceFromEarthKm(body) / unit) * unit);
        QString message = tr("%1 · От Земли ≈ %2 км · %3").arg(body_->currentText(), distance, sourceMode);
        message += QStringLiteral(" · ") + tileStatus;
        status_->setText(message);
        attribution_->setText(tr("NASA/JPL Solar System Treks · обзорная карта Solar System Scope (CC BY 4.0)"));
        attribution_->show();
        layoutOverlays();
        return;
    }
    QString message = sourceMode;
    message += tr(" · Высоты %1/%2").arg(heightsReady_).arg(tileCount * tileCount);
    if (terrain_->imagery())
        message += tr(" · Снимки %1/%2").arg(imageryReady_).arg(tileCount * tileCount);
    message += QStringLiteral(" · ") + tileStatus;
    if (pending_)
        message += tr(" · Загрузка (%1)").arg(pending_);
    bool showOrbits = false;
    for (size_t i = 0; i < orbitSwitches_.size(); ++i) {
        if (orbitSwitches_[i]->isChecked()) {
            message += QStringLiteral(" · %1 %2").arg(orbitSwitches_[i]->text()).arg(orbits_[i].size());
            showOrbits = true;
        }
    }
    if (astronomical_ || showOrbits) {
        const QDateTime utc = fixedTime_.isValid() ? fixedTime_ : QDateTime::currentDateTimeUtc();
        message += tr(" · %1 UTC").arg(utc.toString(QStringLiteral("dd.MM.yyyy HH:mm")));
    }
    status_->setText(message);
    QString credit;
    if (terrain_->imagery()) {
        credit = QString::fromUtf8(overviewCredit);
        const QString source = terrain_->imagerySource();
        if ((imageryReady_ > 0 || imagery_->readyCount() > 0) && !source.isEmpty() &&
            !source.startsWith(QLatin1String("Sentinel-2 cloudless - https://s2maps.eu")))
            credit += QStringLiteral(" · ") + source;
    }
    if (showOrbits) {
        if (!credit.isEmpty())
            credit += QStringLiteral(" · ");
        credit += tr("Орбитальные элементы CelesTrak · Расчётные положения");
    }
    attribution_->setText(credit);
    attribution_->setVisible(!credit.isEmpty());
    layoutOverlays();
}

void FullereneGlobe::loadOrbitCatalogs()
{
    const QString groups[] = {QStringLiteral("gps-ops"), QStringLiteral("starlink"), QStringLiteral("glo-ops")};
    const QString bundled[] = {QStringLiteral(":/globe/gps.csv"), QStringLiteral(":/globe/starlink.csv"),
                               QStringLiteral(":/globe/glonass.csv")};
    const int limit[] = {64, 96, 64};
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/orbits");
    for (size_t i = 0; i < orbitSwitches_.size(); ++i) {
        if (!orbitSwitches_[i]->isChecked())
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
    auto frame = SolarSystem::at(utc.toMSecsSinceEpoch());
    surface_->setSun(astronomical_ ? vector(frame.sun).normalized() : QVector3D());
    surface_->setFrame(std::move(frame));
    if (body_->currentIndex() == 0) {
        std::array<SatelliteOrbits::Layer, 3> layers;
        for (size_t i = 0; i < orbitSwitches_.size(); ++i)
            if (orbitSwitches_[i]->isChecked())
                layers[i] = SatelliteOrbits::project(orbits_[i], utc);
        surface_->setOrbits(std::move(layers));
    }
    updateStatus();
}
