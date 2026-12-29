#include "view3DSky.h"
#include "QGLViewer/quaternion.h"

#include <math.h>
#include <vector>
#include <stdint.h>

#ifndef GL_GENERATE_MIPMAP
#define GL_GENERATE_MIPMAP 0x8191
#endif

//! размер текстуры облаков, пиксели
#define CLOUD_TEX_SIZE 256
//! размер одного повторения текстуры облаков, м
#define CLOUD_TILE 12000.0f
//! скорость ветра для облаков, м/с
#define CLOUD_WIND_X 15.0f
#define CLOUD_WIND_Z 6.0f

static float clamp01(float v)
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}
static float smooth(float t)
{
    return t * t * (3.0f - 2.0f * t);
}
static glm::vec3 mixColor(const glm::vec3 &a, const glm::vec3 &b, float t)
{
    return a + (b - a) * t;
}

namespace {
constexpr double radians = M_PI / 180.0;
constexpr qint64 j2000UtcMillis = 946728000000LL; // 2000-01-01 12:00 UTC

struct CatalogStar {
    float x, y, z, magnitude, colorIndex;
};

constexpr CatalogStar brightStars[] = {
#include "brightstarcatalog.inc"
};

glm::dmat3 rotateEquatorialZ(double angle)
{
    const double c = cos(angle), s = sin(angle);
    return glm::dmat3(c, s, 0, -s, c, 0, 0, 0, 1);
}

glm::dmat3 precessionFromJ2000(double centuries)
{
    // IAU 1976: координаты каталога переводим к средней дате наблюдения.
    const double t = centuries, t2 = t * t, t3 = t2 * t;
    const double arcseconds = radians / 3600.0;
    const double zeta = (2306.2181 * t + 0.30188 * t2 + 0.017998 * t3) * arcseconds;
    const double z = (2306.2181 * t + 1.09468 * t2 + 0.018203 * t3) * arcseconds;
    const double theta = (2004.3109 * t - 0.42665 * t2 - 0.041833 * t3) * arcseconds;
    const double c = cos(theta), s = sin(theta);
    return rotateEquatorialZ(z) * glm::dmat3(c, 0, s, 0, 1, 0, -s, 0, c) * rotateEquatorialZ(zeta);
}
}

//! целочисленный хеш для узлов решетки шума
static float latticeValue(int x, int y, int seed)
{
    uint32_t h = static_cast<uint32_t>(x) * 374761393u +
                 static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(seed) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return (h & 0xffffff) / float(0xffffff);
}
//! бесшовный (периодический) value noise с периодом period узлов
static float tileNoise(float x, float y, int period, int seed)
{
    int x0 = static_cast<int>(floorf(x));
    int y0 = static_cast<int>(floorf(y));
    float fx = smooth(x - x0);
    float fy = smooth(y - y0);
    int xa = ((x0 % period) + period) % period;
    int ya = ((y0 % period) + period) % period;
    int xb = (xa + 1) % period;
    int yb = (ya + 1) % period;
    float v00 = latticeValue(xa, ya, seed);
    float v10 = latticeValue(xb, ya, seed);
    float v01 = latticeValue(xa, yb, seed);
    float v11 = latticeValue(xb, yb, seed);
    float a = v00 + (v10 - v00) * fx;
    float b = v01 + (v11 - v01) * fx;
    return a + (b - a) * fy;
}

View3DSky::View3DSky()
{
    cloudHeight  = 9000.0f;
    clouds       = true;
    cloudTexture = 0;
    // солнце: азимут 315 град, угол места 20 град (видно из начального положения камеры)
    const float az = 315.0f * float(M_PI) / 180.0f;
    const float el = 20.0f  * float(M_PI) / 180.0f;
    fixedSunDir = glm::normalize(glm::vec3(cosf(el) * cosf(az), sinf(el), cosf(el) * sinf(az)));
    sunDir = fixedSunDir;
}

void View3DSky::setObservation(bool astronomical, double lat, double lon, qint64 utcMillis)
{
    if (!astronomical) {
        sunDir = fixedSunDir;
        daylightFactor = 1.0f;
        starVisibility = 0.0f;
        twilight = 0.0f;
        return;
    }

    const double days = (utcMillis - j2000UtcMillis) / 86400000.0;
    const double centuries = days / 36525.0;
    const double sidereal = remainder(280.46061837 + 360.98564736629 * days
        + 0.000387933 * centuries * centuries - centuries * centuries * centuries / 38710000.0
        + lon, 360.0) * radians;
    const double sl = sin(lat * radians), cl = cos(lat * radians);
    const double sh = sin(sidereal), ch = cos(sidereal);
    // Оси сцены совпадают с локальными направлениями: север, зенит, восток.
    const glm::dmat3 horizon(-sl * ch, cl * ch, -sh,
                              -sl * sh, cl * sh, ch,
                              cl, sl, 0);
    starsToHorizon = horizon * precessionFromJ2000(centuries);

    // Видимое положение Солнца для освещения и сумерек.
    const double anomaly = remainder(357.528 + 0.9856003 * days, 360.0) * radians;
    const double ecliptic = (remainder(280.460 + 0.9856474 * days, 360.0)
                            + 1.915 * sin(anomaly) + 0.020 * sin(2.0 * anomaly)) * radians;
    const double obliquity = (23.439 - 0.0000004 * days) * radians;
    sunDir = glm::vec3(horizon * glm::dvec3(cos(ecliptic),
                                          sin(ecliptic) * cos(obliquity),
                                          sin(ecliptic) * sin(obliquity)));
    daylightFactor = smooth(clamp01((sunDir.y + 0.21f) / 0.30f));
    starVisibility = smooth(clamp01((-sunDir.y - 0.08f) / 0.20f));
    twilight = smooth(clamp01((0.26f - sunDir.y) / 0.23f))
             * smooth(clamp01((sunDir.y + 0.22f) / 0.22f));
}

void View3DSky::init()
{
    if(cloudTexture != 0)
        return;

    // фрактальный шум из нескольких октав, плотность облаков задается порогом
    std::vector<uint8_t> pixels(CLOUD_TEX_SIZE * CLOUD_TEX_SIZE * 4);
    for(int y = 0; y < CLOUD_TEX_SIZE; y++)
    {
        for(int x = 0; x < CLOUD_TEX_SIZE; x++)
        {
            float n = 0.0f, amp = 0.5f, sum = 0.0f;
            for(int oct = 0, period = 4; oct < 5; oct++, period *= 2)
            {
                float k = float(period) / CLOUD_TEX_SIZE;
                n   += amp * tileNoise(x * k, y * k, period, oct + 1);
                sum += amp;
                amp *= 0.5f;
            }
            n /= sum;
            float density = clamp01((n - 0.48f) / 0.25f);
            density = smooth(density);
            // плотные облака немного темнее снизу
            uint8_t shade = static_cast<uint8_t>(255.0f - 45.0f * density);
            uint8_t *p = &pixels[(y * CLOUD_TEX_SIZE + x) * 4];
            p[0] = shade;
            p[1] = shade;
            p[2] = static_cast<uint8_t>(shade + (255 - shade) / 3);
            p[3] = static_cast<uint8_t>(230.0f * density);
        }
    }
    glGenTextures(1, &cloudTexture);
    glBindTexture(GL_TEXTURE_2D, cloudTexture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, CLOUD_TEX_SIZE, CLOUD_TEX_SIZE, 0,
                 GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
}

glm::vec3 View3DSky::sunTint() const
{
    return mixColor(glm::vec3(1.0f), glm::vec3(1.0f, 0.64f, 0.41f), twilight);
}

float View3DSky::directSunlight() const
{
    return smooth(clamp01((sunDir.y + 0.008f) / 0.10f));
}

glm::vec3 View3DSky::skyColor(float sinElevation, float altitude, float sunward) const
{
    // с ростом высоты небо темнеет
    float k = clamp01(altitude / 25000.0f);
    const glm::vec3 zenith  = mixColor(glm::vec3(0.16f, 0.38f, 0.78f),
                                       glm::vec3(0.03f, 0.08f, 0.30f), k);
    const glm::vec3 horizon = mixColor(glm::vec3(0.72f, 0.84f, 0.96f),
                                       glm::vec3(0.45f, 0.62f, 0.90f), k);
    const glm::vec3 haze(0.55f, 0.64f, 0.74f);

    const float elevation = powf(qMax(0.0f, sinElevation), 0.45f);
    const glm::vec3 daytime = sinElevation >= 0.0f ? mixColor(horizon, zenith, elevation)
                                                   : mixColor(horizon, haze, clamp01(-sinElevation * 4.0f));
    const glm::vec3 night = mixColor(glm::vec3(0.022f, 0.036f, 0.062f),
                                    glm::vec3(0.005f, 0.009f, 0.025f), elevation);
    const glm::vec3 base = mixColor(night, daytime, daylightFactor);
    if (twilight <= 0.0f)
        return base;
    const float band = 1.0f - smooth(clamp01(fabsf(sinElevation) / 0.57f));
    const float glow = twilight * band * (0.20f + 0.52f * powf(clamp01(sunward), 3.0f));
    const glm::vec3 sunset = mixColor(glm::vec3(0.41f, 0.22f, 0.33f), glm::vec3(0.98f, 0.40f, 0.14f),
                                     clamp01(sunward));
    return mixColor(base, sunset, glow);
}

void View3DSky::drawDome(const qglviewer::Vec &cameraPos, float radius, const FullereneGrid::Projection &projection)
{
    const int slices = 48;
    const int stacks = 24;
    // от -20 град до зенита
    const float elMin = -20.0f * float(M_PI) / 180.0f;
    const float elMax = float(M_PI) / 2.0f;

    glPushAttrib(GL_ENABLE_BIT | GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT | GL_CURRENT_BIT | GL_POINT_BIT);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_LIGHTING);
    glDisable(GL_FOG);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_CULL_FACE);
    glShadeModel(GL_SMOOTH);

    glPushMatrix();
    const auto chart = projection.unproject(cameraPos);
    const float altitude = chart.y;
    qglviewer::Quaternion basis;
    basis.setFromRotatedBasis(projection.rotate(chart.x, chart.z, {1, 0, 0}),
                              projection.rotate(chart.x, chart.z, {0, 1, 0}),
                              projection.rotate(chart.x, chart.z, {0, 0, 1}));
    glTranslated(cameraPos.x, cameraPos.y, cameraPos.z);
    glMultMatrixd(basis.matrix());

    for(int i = 0; i < stacks; i++)
    {
        float el0 = elMin + (elMax - elMin) * i / stacks;
        float el1 = elMin + (elMax - elMin) * (i + 1) / stacks;
        const float sin0 = sinf(el0), sin1 = sinf(el1);
        const float cos0 = cosf(el0), cos1 = cosf(el1);
        glBegin(GL_QUAD_STRIP);
        for(int j = 0; j <= slices; j++)
        {
            float az = 2.0f * float(M_PI) * j / slices;
            const float ca = cosf(az), sa = sinf(az);
            const float sunward = ca * sunDir.x + sa * sunDir.z;
            const glm::vec3 c0 = skyColor(sin0, altitude, sunward);
            const glm::vec3 c1 = skyColor(sin1, altitude, sunward);
            glColor3f(c1.r, c1.g, c1.b);
            glVertex3f(radius * cos1 * ca, radius * sin1, radius * cos1 * sa);
            glColor3f(c0.r, c0.g, c0.b);
            glVertex3f(radius * cos0 * ca, radius * sin0, radius * cos0 * sa);
        }
        glEnd();
    }
    // закрываем низ купола цветом дымки
    glm::vec3 cb = skyColor(-1.0f, altitude);
    glBegin(GL_TRIANGLE_FAN);
    glColor3f(cb.r, cb.g, cb.b);
    glVertex3f(0.0f, -radius, 0.0f);
    for(int j = 0; j <= slices; j++)
    {
        float az = 2.0f * float(M_PI) * j / slices;
        glVertex3f(radius * cosf(elMin) * cosf(az), radius * sinf(elMin), radius * cosf(elMin) * sinf(az));
    }
    glEnd();

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (starVisibility > 0.0f)
        drawStars(radius * 0.98f);
    if (sunDir.y > -0.02f)
        drawSun(radius);

    glPopMatrix();
    glPopAttrib();
}

void View3DSky::drawStars(float radius) const
{
    glEnable(GL_POINT_SMOOTH);
    const float sizes[] = {3.2f, 2.4f, 1.75f, 1.25f};
    const float magnitudeLimits[] = {1.5f, 3.0f, 4.4f, 6.0f};
    const CatalogStar *star = brightStars;
    const CatalogStar *end = brightStars + sizeof(brightStars) / sizeof(*brightStars);
    for (int group = 0; group < 4; ++group) {
        glPointSize(sizes[group]);
        glBegin(GL_POINTS);
        while (star != end && star->magnitude <= magnitudeLimits[group]) {
            const glm::vec3 direction(starsToHorizon * glm::dvec3(star->x, star->y, star->z));
            if (direction.y > 0.0f) {
                const float extinction = smooth(clamp01(direction.y / 0.18f));
                const float brightness = clamp01((6.6f - star->magnitude) / 5.0f);
                const float tint = clamp01((star->colorIndex + 0.25f) / 1.8f);
                glColor4f(0.76f + 0.24f * tint, 0.86f - 0.12f * tint,
                          1.0f - 0.40f * tint, starVisibility * brightness * extinction);
                glVertex3f(radius * direction.x, radius * direction.y, radius * direction.z);
            }
            ++star;
        }
        glEnd();
    }
}

void View3DSky::drawSun(float radius) const
{
    // Ореол и диск в плоскости, перпендикулярной направлению на Солнце.
    glm::vec3 up = fabsf(sunDir.y) < 0.99f ? glm::vec3(0, 1, 0) : glm::vec3(1, 0, 0);
    glm::vec3 u = glm::normalize(glm::cross(sunDir, up));
    glm::vec3 v = glm::cross(u, sunDir);
    glm::vec3 c = sunDir * (radius * 0.95f);
    const float sizes[2]  = {0.18f, 0.00465f};   // тангенс углового радиуса ореола, диск около 0,53°
    const float alphas[2] = {0.45f, 1.0f};
    const glm::vec3 tint = sunTint();
    for(int layer = 0; layer < 2; layer++)
    {
        float r = radius * sizes[layer];
        glBegin(GL_TRIANGLE_FAN);
        glColor4f(tint.r, 0.98f * tint.g, 0.88f * tint.b, alphas[layer]);
        glVertex3f(c.x, c.y, c.z);
        glColor4f(tint.r, 0.95f * tint.g, 0.80f * tint.b, layer == 0 ? 0.0f : 0.9f);
        for(int j = 0; j <= 32; j++)
        {
            float a = 2.0f * float(M_PI) * j / 32;
            glm::vec3 p = c + (u * cosf(a) + v * sinf(a)) * r;
            glVertex3f(p.x, p.y, p.z);
        }
        glEnd();
    }

}

void View3DSky::drawClouds(const qglviewer::Vec &sceneCamera, float radius, double time,
                          const FullereneGrid::Projection &projection)
{
    if(clouds == false || cloudTexture == 0)
        return;

    const int rings  = 20;
    const int slices = 48;
    const auto cameraPos = projection.unproject(sceneCamera);
    // смещение текстуры ветром (по модулю размера плитки, чтобы не терять точность)
    const float windX = fmodf(float(time) * CLOUD_WIND_X, CLOUD_TILE);
    const float windZ = fmodf(float(time) * CLOUD_WIND_Z, CLOUD_TILE);
    // начало координат текстуры привязано к плитке под камерой
    const float baseX = floorf(cameraPos.x / CLOUD_TILE) * CLOUD_TILE;
    const float baseZ = floorf(cameraPos.z / CLOUD_TILE) * CLOUD_TILE;

    glPushAttrib(GL_ENABLE_BIT | GL_DEPTH_BUFFER_BIT | GL_COLOR_BUFFER_BIT |
                 GL_CURRENT_BIT | GL_TEXTURE_BIT);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, cloudTexture);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    // облака - кольца вокруг камеры, прозрачность растет к краю
    for(int i = 0; i < rings; i++)
    {
        float r0 = radius * i / rings;
        float r1 = radius * (i + 1) / rings;
        float a0 = 1.0f - smooth(float(i) / rings);
        float a1 = 1.0f - smooth(float(i + 1) / rings);
        glBegin(GL_QUAD_STRIP);
        for(int j = 0; j <= slices; j++)
        {
            float az = 2.0f * float(M_PI) * j / slices;
            float ca = cosf(az), sa = sinf(az);
            float x0 = cameraPos.x + r0 * ca, z0 = cameraPos.z + r0 * sa;
            float x1 = cameraPos.x + r1 * ca, z1 = cameraPos.z + r1 * sa;

            const float cloudLight = 0.12f + 0.88f * daylightFactor;
            glColor4f(cloudLight, cloudLight, cloudLight, a0);
            glTexCoord2f((x0 - baseX + windX) / CLOUD_TILE, (z0 - baseZ + windZ) / CLOUD_TILE);
            const auto inner = projection.project({x0, cloudHeight, z0});
            glVertex3d(inner.x, inner.y, inner.z);
            glColor4f(cloudLight, cloudLight, cloudLight, a1);
            glTexCoord2f((x1 - baseX + windX) / CLOUD_TILE, (z1 - baseZ + windZ) / CLOUD_TILE);
            const auto outer = projection.project({x1, cloudHeight, z1});
            glVertex3d(outer.x, outer.y, outer.z);
        }
        glEnd();
    }

    glBindTexture(GL_TEXTURE_2D, 0);
    glPopAttrib();
}
