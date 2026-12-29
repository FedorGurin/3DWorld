#include "flightDisplay.h"

#include <QLinearGradient>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>
#include <QtMath>

#include <cmath>

namespace {
const QColor background(12, 20, 29);
const QColor panel(22, 35, 48);
const QColor frame(65, 88, 106);
const QColor foreground(236, 244, 248);
const QColor secondary(166, 188, 201);
const QColor accent(121, 224, 232);

double headingDegrees(double value)
{
    const double angle = std::fmod(value, 360.0);
    return angle < 0.0 ? angle + 360.0 : angle;
}

void setType(QPainter &painter, int pixels, bool bold = false)
{
    QFont font = painter.font();
    font.setPixelSize(pixels);
    font.setBold(bold);
    painter.setFont(font);
}

void drawFrame(QPainter &painter, const QRectF &rect)
{
    painter.setPen(QPen(frame));
    painter.setBrush(panel);
    painter.drawRoundedRect(rect, 8, 8);
}

void drawReadout(QPainter &painter, const QRectF &rect, const QString &value)
{
    painter.setPen(QPen(accent, 1.5));
    painter.setBrush(background);
    painter.drawRoundedRect(rect, 4, 4);
    setType(painter, 20, true);
    const int width = painter.fontMetrics().horizontalAdvance(value);
    if (width > rect.width() - 8)
        setType(painter, qMax(10, qFloor(20.0 * (rect.width() - 8.0) / width)), true);
    painter.drawText(rect, Qt::AlignCenter, value);
}

void drawHeading(QPainter &painter, const QRectF &rect, double value)
{
    const bool known = std::isfinite(value);
    drawFrame(painter, rect);
    setType(painter, 11, true);
    painter.setPen(secondary);
    painter.drawText(rect.adjusted(12, 5, -12, 0), Qt::AlignTop | Qt::AlignLeft, QObject::tr("КУРС"));

    const qreal center = rect.center().x();
    const qreal baseline = rect.top() + 40.0;
    if (known) {
        const double heading = headingDegrees(value);
        const qreal pixelsPerDegree = (rect.width() - 30.0) / 100.0;
        const int first = static_cast<int>(std::floor((heading - 50.0) / 5.0)) * 5;
        painter.save();
        const QRectF tape = rect.adjusted(12, 0, -12, 0);
        painter.setClipRect(tape);
        painter.setPen(foreground);
        setType(painter, 12);
        for (int tick = first; tick <= heading + 50.0; tick += 5) {
            const qreal x = center + (tick - heading) * pixelsPerDegree;
            const bool labeled = tick % 15 == 0;
            painter.drawLine(QPointF(x, baseline), QPointF(x, baseline + (labeled ? 8.0 : 4.0)));
            const QRectF label(x - 18.0, baseline - 18.0, 36.0, 16.0);
            if (labeled && tape.contains(label)) {
                const int wrapped = (tick % 360 + 360) % 360;
                painter.drawText(label, Qt::AlignCenter,
                                 QString::number(wrapped).rightJustified(3, QLatin1Char('0')));
            }
        }
        painter.restore();
    }

    const QRectF readout(center - 34.0, rect.bottom() - 33.0, 68.0, 28.0);
    const int course = known ? qRound(headingDegrees(value)) % 360 : 0;
    drawReadout(painter, readout, known ? QStringLiteral("%1°").arg(course, 3, 10, QLatin1Char('0'))
                                       : QStringLiteral("—"));
}

void drawTape(QPainter &painter, const QRectF &rect, double value, int step, bool allowNegative,
              const QString &title, const QString &units)
{
    drawFrame(painter, rect);
    setType(painter, 12, true);
    painter.setPen(secondary);
    painter.drawText(rect.adjusted(2, 8, -2, 0), Qt::AlignTop | Qt::AlignHCenter, title);
    setType(painter, 12);
    painter.drawText(rect.adjusted(2, 0, -2, -9), Qt::AlignBottom | Qt::AlignHCenter, units);

    const QRectF tape = rect.adjusted(10, 29, -10, -31);
    const qreal center = tape.center().y();
    const bool known = std::isfinite(value) && std::abs(value) <= 10000000.0;
    if (known) {
        const qreal tickGap = qBound(17.0, tape.height() / 11.0, 30.0);
        const int radius = qCeil(tape.height() / (2.0 * tickGap)) + 1;
        const int base = static_cast<int>(std::floor(value / step));
        setType(painter, 12);
        painter.save();
        painter.setClipRect(tape);
        painter.setPen(secondary);
        for (int i = -radius; i <= radius; ++i) {
            const int tick = (base + i) * step;
            if (!allowNegative && tick < 0)
                continue;
            const qreal y = center - (tick - value) / step * tickGap;
            const bool labeled = (base + i) % 2 == 0;
            painter.drawLine(QPointF(tape.right() - (labeled ? 10.0 : 5.0), y), QPointF(tape.right(), y));
            const QRectF label(tape.left(), y - 8.0, tape.width() - 15.0, 16.0);
            if (labeled && tape.contains(label) && std::abs(y - center) >= 24.0)
                painter.drawText(label, Qt::AlignRight | Qt::AlignVCenter, QString::number(tick));
        }
        painter.restore();
    }
    drawReadout(painter, QRectF(rect.left() + 5.0, center - 15.0, rect.width() - 10.0, 30.0),
                known ? QLocale().toString(qRound64(value)) : QStringLiteral("—"));
}

void drawFlightParameters(QPainter &painter, const QRectF &rect, const FlightDisplayData &data)
{
    drawFrame(painter, rect);
    const auto value = [&](double number, int decimals, const QString &unit) {
        return data.valid && std::isfinite(number) ? QLocale().toString(number, 'f', decimals) + unit
                                                   : QStringLiteral("—");
    };
    const QString labels[] = {QObject::tr("Широта"), QObject::tr("Долгота"), QObject::tr("Перегрузка")};
    const QString values[] = {value(data.latitude, 5, QStringLiteral("°")),
                              value(data.longitude, 5, QStringLiteral("°")),
                              value(data.loadFactor, 2, QStringLiteral(" g"))};
    qreal y = rect.top() + 7.0;
    for (int i = 0; i < 3; ++i) {
        setType(painter, 11);
        painter.setPen(secondary);
        painter.drawText(QRectF(rect.left() + 8, y, rect.width() - 16, 14), Qt::AlignLeft, labels[i]);
        setType(painter, 13, true);
        painter.setPen(foreground);
        painter.drawText(QRectF(rect.left() + 8, y + 13, rect.width() - 16, 15), Qt::AlignRight, values[i]);
        y += 29.0;
    }
}

void drawHorizon(QPainter &painter, const QRectF &rect, const FlightDisplayData &data)
{
    const bool orientationKnown = data.valid && std::isfinite(data.pitch) && std::isfinite(data.roll);
    const QPointF center = rect.center();

    QPainterPath shape;
    shape.addRoundedRect(rect, 8, 8);
    painter.save();
    painter.setClipPath(shape);
    painter.fillPath(shape, panel);
    if (orientationKnown) {
        const qreal pitchScale = qBound(3.0, rect.height() / 48.0, 11.0);
        const qreal extent = std::hypot(rect.width(), rect.height()) + 91.0 * pitchScale;
        const qreal roll = std::remainder(data.roll, 360.0);
        painter.save();
        painter.translate(center);
        painter.rotate(-roll);
        painter.translate(0.0, qBound(-90.0, data.pitch, 90.0) * pitchScale);

        QLinearGradient sky(0, -rect.height(), 0, 0);
        sky.setColorAt(0, QColor(27, 59, 87));
        sky.setColorAt(1, QColor(67, 124, 156));
        QLinearGradient earth(0, 0, 0, rect.height());
        earth.setColorAt(0, QColor(128, 96, 63));
        earth.setColorAt(1, QColor(62, 44, 31));
        painter.fillRect(QRectF(-extent, -extent, 2.0 * extent, extent), sky);
        painter.fillRect(QRectF(-extent, 0.0, 2.0 * extent, extent), earth);
        painter.setPen(QPen(foreground, 2));
        painter.drawLine(QPointF(-extent, 0.0), QPointF(extent, 0.0));

        setType(painter, 12);
        painter.setPen(QPen(foreground, 1.2));
        for (int degrees = -85; degrees <= 85; degrees += 5) {
            if (degrees == 0)
                continue;
            const qreal y = -degrees * pitchScale;
            const bool labeled = degrees % 10 == 0;
            const qreal half = labeled ? 31.0 : 14.0;
            painter.drawLine(QPointF(-half, y), QPointF(half, y));
            if (labeled) {
                const QString number = QString::number(qAbs(degrees));
                painter.drawText(QRectF(-half - 27, y - 8, 22, 16), Qt::AlignRight | Qt::AlignVCenter, number);
                painter.drawText(QRectF(half + 5, y - 8, 22, 16), Qt::AlignLeft | Qt::AlignVCenter, number);
            }
        }
        painter.restore();

        const qreal bankRadius = qMin(rect.width() * 0.39, rect.height() * 0.45);
        painter.save();
        painter.translate(center);
        painter.setPen(QPen(foreground, 1.4));
        for (int degrees : {-60, -45, -30, -20, -10, 0, 10, 20, 30, 45, 60}) {
            painter.save();
            painter.rotate(degrees);
            const qreal tickLength = degrees % 30 == 0 ? 10.0 : 5.0;
            painter.drawLine(QPointF(0.0, -bankRadius), QPointF(0.0, -bankRadius + tickLength));
            painter.restore();
        }
        painter.rotate(qBound(-60.0, roll, 60.0));
        painter.setPen(Qt::NoPen);
        painter.setBrush(accent);
        painter.drawPolygon(QPolygonF() << QPointF(0.0, -bankRadius + 10.0)
                                        << QPointF(-5.0, -bankRadius + 18.0)
                                        << QPointF(5.0, -bankRadius + 18.0));
        painter.restore();

        painter.setPen(QPen(background, 5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const qreal arm = qMin(rect.width() * 0.27, 83.0);
        const QPolygonF leftWing = QPolygonF() << center + QPointF(-arm, 0.0)
                                               << center + QPointF(-20.0, 0.0)
                                               << center + QPointF(-20.0, 9.0);
        const QPolygonF rightWing = QPolygonF() << center + QPointF(arm, 0.0)
                                                << center + QPointF(20.0, 0.0)
                                                << center + QPointF(20.0, 9.0);
        painter.drawPolyline(leftWing);
        painter.drawPolyline(rightWing);
        painter.setPen(QPen(QColor(255, 220, 124), 2.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(leftWing);
        painter.drawPolyline(rightWing);
        painter.setBrush(QColor(255, 220, 124));
        painter.drawEllipse(center, 2.2, 2.2);
    } else {
        setType(painter, 15);
        painter.setPen(secondary);
        painter.drawText(rect.adjusted(12, 0, -12, 0), Qt::AlignCenter | Qt::TextWordWrap,
                         data.valid ? QObject::tr("Нет данных об ориентации") : QObject::tr("Ожидание телеметрии"));
    }
    painter.restore();
    painter.setPen(QPen(frame));
    painter.setBrush(Qt::NoBrush);
    painter.drawPath(shape);
}
}

FlightDisplay::FlightDisplay(QWidget *parent)
    : QWidget(parent, Qt::Window)
{
    setWindowTitle(QObject::tr("Пилотажный кадр"));
    setMinimumSize(460, 350);
    resize(680, 490);
}

void FlightDisplay::setData(const FlightDisplayData &data)
{
    data_ = data;
    if (isVisible())
        update();
}

void FlightDisplay::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
    painter.fillRect(rect(), background);

    constexpr qreal margin = 12.0;
    constexpr qreal gap = 10.0;
    constexpr qreal headingHeight = 83.0;
    const QRectF body = QRectF(rect()).adjusted(margin, margin, -margin, -margin);
    drawHeading(painter, QRectF(body.topLeft(), QSizeF(body.width(), headingHeight)),
                data_.valid ? data_.heading : FlightDisplayData{}.heading);

    const qreal top = body.top() + headingHeight + gap;
    const qreal side = qBound(112.0, body.width() * 0.16, 155.0);
    const qreal lowerHeight = body.bottom() - top;
    constexpr qreal parametersHeight = 99.0;
    drawTape(painter, QRectF(body.left(), top, side, lowerHeight),
             data_.valid && data_.speed >= 0.0 ? data_.speed * 3.6 : FlightDisplayData{}.speed,
             10, false, data_.groundSpeed ? QObject::tr("ПУТЕВАЯ") : QObject::tr("СКОРОСТЬ"), QObject::tr("км/ч"));
    drawHorizon(painter, QRectF(body.left() + side + gap, top, body.width() - 2.0 * (side + gap), lowerHeight), data_);
    drawTape(painter, QRectF(body.right() - side, top, side, lowerHeight - parametersHeight - gap),
             data_.valid ? data_.altitude : FlightDisplayData{}.altitude, 50, true, QObject::tr("ВЫСОТА"), QObject::tr("м"));
    drawFlightParameters(painter, QRectF(body.right() - side, body.bottom() - parametersHeight,
                                        side, parametersHeight), data_);
}
