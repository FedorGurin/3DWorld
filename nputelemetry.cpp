#include "nputelemetry.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkDatagram>
#include <QtMath>
#include <cmath>
#include <limits>

namespace {
constexpr quint16 localPort = 7031;
constexpr int maxPacketBytes = 512;
constexpr double earthRadius = 6371000.0; // Same tangent plane as TerrainStreamer.
constexpr double unavailable = std::numeric_limits<double>::quiet_NaN();
// Used only to animate the 3D propeller when no gearbox ratio is configured.
constexpr double previewGearRatio = 2.0;

bool inRange(double value, double minimum, double maximum)
{
    return value >= minimum && value <= maximum;
}

void readControl(const QJsonObject &position, const QString &key, float &state, float min, float max)
{
    const double value = position.value(key).toDouble(unavailable);
    if (std::isfinite(value))
        state = float(qBound(double(min), value, double(max)));
}
}

bool NpuTelemetry::start()
{
    return socket_.bind(QHostAddress::LocalHost, localPort, QUdpSocket::DontShareAddress);
}

float NpuTelemetry::propellerRpm(qint64 nowMs) const
{
    if (rpmMs_ >= 0 && nowMs - rpmMs_ < timeoutMs)
        return float(qMin(propellerRpm_, double(AircraftControls::maxPropellerRpm)));
    return hasEngineRpm(nowMs) ? float(qMin(engineRpm_ / previewGearRatio, double(AircraftControls::maxPropellerRpm))) : 0.0f;
}

bool NpuTelemetry::read(qint64 nowMs, TSendVehicleVisSimple &aircraft)
{
    bool updated = false;
    while (socket_.hasPendingDatagrams()) {
        const QByteArray data = socket_.receiveDatagram(maxPacketBytes + 1).data();
        if (data.size() > maxPacketBytes)
            continue;
        const auto position = QJsonDocument::fromJson(data).object();
        const auto latitude = position.value(QStringLiteral("lat")).toDouble(unavailable);
        const auto longitude = position.value(QStringLiteral("lon")).toDouble(unavailable);
        const auto altitude = position.value(QStringLiteral("alt")).toDouble(unavailable);
        if (!inRange(latitude, -90.0, 90.0) || !inRange(longitude, -180.0, 180.0) || !std::isfinite(altitude))
            continue;

        const double latRad = qDegreesToRadians(latitude);
        const double lonRad = qDegreesToRadians(longitude);
        if (!isCurrent(nowMs))
            rpmMs_ = engineRpmMs_ = -1;
        if (!hasPosition()) {
            last_.id = aircraftId;
            last_.code = aircraftModelCode;
            last_.fi0_geo = qDegreesToRadians(qBound(-84.0, latitude, 84.0));
            last_.lam0_geo = lonRad;
        }
        lastPositionMs_ = nowMs;
        last_.time = nowMs / 1000.0;
        last_.fi = latRad;
        last_.unt = lonRad;
        last_.cg_x = (latRad - last_.fi0_geo) * earthRadius;
        last_.cg_y = altitude;
        const auto longitudeOffset = std::remainder(longitude - qRadiansToDegrees(last_.lam0_geo), 360.0);
        last_.cg_z = qDegreesToRadians(longitudeOffset) * earthRadius * std::cos(last_.fi0_geo);

        const auto heading = position.value(QStringLiteral("heading")).toDouble(unavailable);
        const auto pitch = position.value(QStringLiteral("pitch")).toDouble(unavailable);
        const auto roll = position.value(QStringLiteral("roll")).toDouble(unavailable);
        if (inRange(heading, 0.0, 360.0)) {
            last_.psi = -qDegreesToRadians(heading); // The scene uses X north, Y up and Z east.
            headingMs_ = nowMs;
        }
        if (inRange(pitch, -90.0, 90.0)) {
            last_.tan = qDegreesToRadians(pitch);
            pitchMs_ = nowMs;
        }
        if (inRange(roll, -180.0, 180.0)) {
            last_.gamma = qDegreesToRadians(roll);
            rollMs_ = nowMs;
        }
        const auto readMeasurement = [&](const QString &key, double &value, qint64 &stamp, bool nonnegative) {
            const QJsonValue field = position.value(key);
            const double sample = field.toDouble(unavailable);
            if (std::isfinite(sample) && (!nonnegative || sample >= 0.0)) {
                value = sample;
                stamp = nowMs;
            } else if (field.isNull()) {
                stamp = -1;
            }
        };
        readMeasurement(QStringLiteral("speed"), last_.vc, speedMs_, true);
        readMeasurement(QStringLiteral("groundSpeed"), groundSpeed_, groundSpeedMs_, true);
        readMeasurement(QStringLiteral("ny"), last_.ny, loadFactorMs_, false);
        const QJsonValue gear = position.value(QStringLiteral("gear"));
        if (gear.isBool())
            controls_.gear = gear.toBool() ? 1.0f : 0.0f;
        else
            readControl(position, QStringLiteral("gear"), controls_.gear, 0.0f, 1.0f);
        readControl(position, QStringLiteral("flaps"), controls_.flaps, 0.0f, 40.0f);
        readControl(position, QStringLiteral("aileron"), controls_.aileron, -25.0f, 25.0f);
        readControl(position, QStringLiteral("elevator"), controls_.elevator, -25.0f, 25.0f);
        readControl(position, QStringLiteral("rudder"), controls_.rudder, -30.0f, 30.0f);
        readMeasurement(QStringLiteral("engineRpm"), engineRpm_, engineRpmMs_, true);
        readMeasurement(QStringLiteral("rpm"), propellerRpm_, rpmMs_, true);
        updated = true;
    }
    if (updated)
        aircraft = last_;
    return updated;
}
