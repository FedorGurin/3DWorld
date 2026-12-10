#pragma once

#include <QUdpSocket>

#include "globalData.h"

class NpuTelemetry
{
public:
    static constexpr int aircraftId = 0x22000001;
    static constexpr int aircraftModelCode = 0x22000002;
    static constexpr qint64 timeoutMs = 3000;

    bool start();
    bool read(qint64 nowMs, TSendVehicleVisSimple &aircraft);
    QString errorString() const { return socket_.errorString(); }
    bool active() const { return socket_.state() == QAbstractSocket::BoundState; }
    bool hasPosition() const { return lastPositionMs_ >= 0; }
    bool isCurrent(qint64 nowMs) const { return hasPosition() && nowMs - lastPositionMs_ < timeoutMs; }

private:
    QUdpSocket socket_;
    qint64 lastPositionMs_ = -1;
    TSendVehicleVisSimple last_{};
};
