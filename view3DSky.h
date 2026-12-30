#ifndef VIEW3DSKY_H
#define VIEW3DSKY_H

#include <QtGui/qopengl.h>
#include <QtGlobal>
#include <glm/glm.hpp>
#include "fullereneGrid.h"

//! отрисовка неба: градиентный купол, солнце и слой облаков
class View3DSky
{
public:
    View3DSky();
    void setObservation(bool astronomical, double latitude, double longitude, qint64 utcMillis);
    //! создание текстуры облаков (вызывается при наличии контекста OpenGL)
    void init();
    //! отрисовка купола неба и солнца вокруг камеры (до остальной сцены)
    void drawDome(const qglviewer::Vec &cameraPos, float radius, const FullereneGrid::Projection &projection);
    //! отрисовка слоя облаков (после непрозрачных объектов сцены)
    void drawClouds(const qglviewer::Vec &cameraPos, float radius, double time,
                    const FullereneGrid::Projection &projection, float opacity);
    //! цвет неба в направлении с заданным синусом угла места
    glm::vec3 skyColor(float sinElevation, float altitude, float sunward = 0.0f) const;
    //! направление на солнце в земной СК (единичный вектор)
    glm::vec3 sunDirection() const {return sunDir;}
    glm::vec3 sunTint() const;
    float directSunlight() const;
    float daylight() const {return daylightFactor;}

    //! высота нижней границы облаков, м
    float cloudHeight;
    //! признак отрисовки облаков
    bool clouds;
private:
    void drawStars(float radius) const;
    void drawSun(float radius) const;
    glm::vec3 sunDir;
    glm::vec3 fixedSunDir;
    glm::dmat3 starsToHorizon;
    float daylightFactor = 1.0f;
    float starVisibility = 0.0f;
    float twilight = 0.0f;
    //! текстура облаков
    GLuint cloudTexture;
};

#endif // VIEW3DSKY_H
