#ifndef FLIGHTDISPLAY_H
#define FLIGHTDISPLAY_H

#include <QWidget>

#include <limits>

struct FlightDisplayData
{
    bool valid = false;
    double pitch = std::numeric_limits<double>::quiet_NaN();     // degrees, nose up positive
    double roll = std::numeric_limits<double>::quiet_NaN();      // degrees, right bank positive
    double heading = std::numeric_limits<double>::quiet_NaN();   // degrees, clockwise from north
    double altitude = std::numeric_limits<double>::quiet_NaN();  // metres
    double speed = std::numeric_limits<double>::quiet_NaN();     // metres per second
    double latitude = std::numeric_limits<double>::quiet_NaN();
    double longitude = std::numeric_limits<double>::quiet_NaN();
    double loadFactor = std::numeric_limits<double>::quiet_NaN();
    bool groundSpeed = false;
};

class FlightDisplay final : public QWidget
{
public:
    explicit FlightDisplay(QWidget *parent = nullptr);
    void setData(const FlightDisplayData &data);

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    FlightDisplayData data_;
};

#endif // FLIGHTDISPLAY_H
