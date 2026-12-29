#pragma once

#include <QUdpSocket>

#include "globalData.h"

struct AircraftControls
{
    static constexpr int maxPropellerRpm = 10000;

    float gear = 0.0f;
    float flaps = 0.0f;
    float aileron = 0.0f;
    float elevator = 0.0f;
    float rudder = 0.0f;
    float rpm = 0.0f;
};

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
    const AircraftControls &controls() const {return controls_;}
    bool hasHeading(qint64 nowMs) const {return headingMs_ >= 0 && nowMs - headingMs_ < timeoutMs;}
    bool hasPitch(qint64 nowMs) const {return pitchMs_ >= 0 && nowMs - pitchMs_ < timeoutMs;}
    bool hasRoll(qint64 nowMs) const {return rollMs_ >= 0 && nowMs - rollMs_ < timeoutMs;}
    bool hasSpeed(qint64 nowMs) const {return speedMs_ >= 0 && nowMs - speedMs_ < timeoutMs;}
    bool hasGroundSpeed(qint64 nowMs) const {return groundSpeedMs_ >= 0 && nowMs - groundSpeedMs_ < timeoutMs;}
    bool hasLoadFactor(qint64 nowMs) const {return loadFactorMs_ >= 0 && nowMs - loadFactorMs_ < timeoutMs;}
    double groundSpeed() const {return groundSpeed_;}
    bool hasEngineRpm(qint64 nowMs) const {return engineRpmMs_ >= 0 && nowMs - engineRpmMs_ < timeoutMs;}
    double engineRpm() const {return engineRpm_;}
    float propellerRpm(qint64 nowMs) const;

private:
    QUdpSocket socket_;
    qint64 lastPositionMs_ = -1;
    qint64 headingMs_ = -1, pitchMs_ = -1, rollMs_ = -1, speedMs_ = -1, rpmMs_ = -1;
    qint64 groundSpeedMs_ = -1, loadFactorMs_ = -1;
    qint64 engineRpmMs_ = -1;
    double groundSpeed_ = 0.0, engineRpm_ = 0.0, propellerRpm_ = 0.0;
    TSendVehicleVisSimple last_{};
    AircraftControls controls_;
};
