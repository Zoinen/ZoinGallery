#ifndef VIEWERWHEELAREA_H
#define VIEWERWHEELAREA_H

#include <QQuickItem>
#include <QPointer>
#include <Qt>

class QWheelEvent;
class QMouseEvent;

// A non-painting input region. Mouse and trackpad events continue to the
// panel delegates; this signal is only emitted for a native direct double tap.
class PanelDoubleTapArea : public QQuickItem
{
    Q_OBJECT
public:
    explicit PanelDoubleTapArea(QQuickItem *parent = nullptr);
    ~PanelDoubleTapArea() override;

signals:
    void doubleTapped(QPointF position);

private:
    void updateRecognizer();
    void *m_recognizer = nullptr;
};

class ViewerWheelArea : public QQuickItem
{
    Q_OBJECT
    Q_PROPERTY(QQuickItem *directTouchTarget READ directTouchTarget WRITE setDirectTouchTarget NOTIFY directTouchTargetChanged)

public:
    enum ScrollPhase {
        NoScrollPhase = Qt::NoScrollPhase,
        ScrollBegin = Qt::ScrollBegin,
        ScrollUpdate = Qt::ScrollUpdate,
        ScrollEnd = Qt::ScrollEnd,
        ScrollMomentum = Qt::ScrollMomentum
    };
    Q_ENUM(ScrollPhase)

    explicit ViewerWheelArea(QQuickItem *parent = nullptr);

    ~ViewerWheelArea() override;
    QQuickItem *directTouchTarget() const { return m_directTouchTarget; }
    void setDirectTouchTarget(QQuickItem *target);

signals:
    void directTouchTargetChanged();
    void wheelForwarded();
    void zoomWheelReceived(qreal angleDeltaY,
                           int modifiers,
                           int buttons);
    void wheelReceived(qreal pixelDeltaX,
                       qreal pixelDeltaY,
                       qreal angleDeltaX,
                       qreal angleDeltaY,
                       int phase,
                       int modifiers,
                       int buttons,
                       bool hasPixelDelta,
                       bool inverted,
                       int source,
                       int deviceType,
                       bool nativeMomentum,
                       int nativePhase,
                       int nativeMomentumPhase);

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
private:
    void updateDirectTouchRecognizer();
    QPointer<QQuickItem> m_directTouchTarget;
    void *m_directTouchRecognizer = nullptr;
};

#endif // VIEWERWHEELAREA_H
