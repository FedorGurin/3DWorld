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

bool inRange(double value, double minimum, double maximum)
{
    return value >= minimum && value <= maximum;
}
}

bool NpuTelemetry::start()
{
    return socket_.bind(QHostAddress::LocalHost, localPort, QUdpSocket::DontShareAddress);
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
        if (!hasPosition()) {
            last_.id = aircraftId;
            last_.code = aircraftModelCode;
            last_.fi0_geo = qDegreesToRadians(qBound(-84.0, latitude, 84.0));
            last_.lam0_geo = lonRad;
        }
        lastPositionMs_ = nowMs;
        last_.time = nowMs / 1000.0;
        last_.cg_x = (latRad - last_.fi0_geo) * earthRadius;
        last_.cg_y = altitude;
        const auto longitudeOffset = std::remainder(longitude - qRadiansToDegrees(last_.lam0_geo), 360.0);
        last_.cg_z = qDegreesToRadians(longitudeOffset) * earthRadius * std::cos(last_.fi0_geo);

        const auto heading = position.value(QStringLiteral("heading")).toDouble(unavailable);
        const auto pitch = position.value(QStringLiteral("pitch")).toDouble(unavailable);
        const auto roll = position.value(QStringLiteral("roll")).toDouble(unavailable);
        if (inRange(heading, 0.0, 360.0))
            last_.psi = -qDegreesToRadians(heading); // The scene uses X north, Y up and Z east.
        if (inRange(pitch, -90.0, 90.0))
            last_.tan = qDegreesToRadians(pitch);
        if (inRange(roll, -180.0, 180.0))
            last_.gamma = qDegreesToRadians(roll);
        updated = true;
    }
    if (updated)
        aircraft = last_;
    return updated;
}
