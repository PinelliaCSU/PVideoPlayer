#include "customslider.h"
#include "configutils.h"
#include <QPainter>
#include <QStyleOptionSlider>

CustomSlider::CustomSlider(QWidget *parent):
    QSlider(parent),
    _pressed(false)
{
    this->setMaximum(ConfigUtils::MAX_SLIDER_VALUE);
}


CustomSlider::~CustomSlider()
{

}


void CustomSlider::paintEvent(QPaintEvent *)
{
    QStyleOptionSlider option;
    initStyleOption(&option);
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.fillRect(rect(), QColor("#151922"));
    const int radius = 5;
    const int span = qMax(0, width() - 2 * radius);
    const int dx = QStyle::sliderPositionFromValue(minimum(), maximum(), sliderPosition(), span, option.upsideDown);
    const qreal y = height() / 2.0;
    const qreal x = radius + dx;
    painter.setPen(QPen(QColor("#383e4d"), 4, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(radius, y), QPointF(radius + span, y));
    painter.setPen(QPen(QColor("#b99edc"), 4, Qt::SolidLine, Qt::RoundCap));
    painter.drawLine(QPointF(option.upsideDown ? radius + span : radius, y), QPointF(x, y));
    painter.setPen(hasFocus() ? QPen(Qt::white, 2) : QPen(Qt::NoPen));
    painter.setBrush(QColor("#decbf6"));
    painter.drawEllipse(QPointF(x, y), radius, radius);
}

void CustomSlider::mousePressEvent(QMouseEvent *event){
    QSlider::mousePressEvent(event);

    _pressed = true;

    double pos = event->pos().x() / (double)width();
    setValue(pos * (maximum() - minimum()) + minimum());

    emit SigSliderValueChanged();
}

void CustomSlider::mouseReleaseEvent(QMouseEvent *event)
{

    QSlider::mouseReleaseEvent(event);
    _pressed = false;
    //    todo：如果是视频播放的话，那么按道理应该是在松开的时候进行视频的seek，故视频的seek信号应该在这里触发，拖动和按下的时候不需要发送信号才对
    //    emit SigSliderValueChanged();
}


void CustomSlider::mouseMoveEvent(QMouseEvent *event)
{

    QSlider::mouseMoveEvent(event);

    if(_pressed) {
        double pos = event->pos().x() / (double)width();
        setValue(pos * (maximum() - minimum()) + minimum());
        emit SigSliderValueChanged();
    }
}
