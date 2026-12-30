#pragma once

#include <QQuickItem>
#include <QtQmlIntegration/qqmlintegration.h>
#include <array>
#include <memory>

namespace ZoinGallery {

class ImageSourceCancellation;
class ImageSourceProvider;
struct ImageSourceDescriptor;

class MacHdrImage : public QQuickItem
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(qreal displayHeadroom READ displayHeadroom NOTIFY displayHeadroomChanged)
    Q_PROPERTY(qreal contentHeadroom READ contentHeadroom NOTIFY hdrFormatChanged)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(bool presentationPending READ presentationPending NOTIFY presentationPendingChanged)
    Q_PROPERTY(QString hdrFormat READ hdrFormat NOTIFY hdrFormatChanged)
    Q_PROPERTY(QSize pixelSize READ pixelSize NOTIFY hdrFormatChanged)
    Q_PROPERTY(QSize textureSize READ textureSize NOTIFY textureSizeChanged)
    Q_PROPERTY(QQuickItem *viewingViewport READ viewingViewport WRITE setViewingViewport NOTIFY viewingViewportChanged)
    Q_PROPERTY(QQuickItem *detailSource READ detailSource CONSTANT)
    Q_PROPERTY(bool detailEnabled READ detailEnabled WRITE setDetailEnabled NOTIFY detailEnabledChanged)
    Q_PROPERTY(QRectF detailRect READ detailRect NOTIFY detailChanged)
    Q_PROPERTY(QSize detailSize READ detailSize NOTIFY detailChanged)
    Q_PROPERTY(bool viewing READ viewing WRITE setViewing NOTIFY viewingChanged)
public:
    explicit MacHdrImage(QQuickItem *parent = nullptr);
    ~MacHdrImage() override;
    void setPath(const QString &path);
    Q_INVOKABLE void setGalleryEntry(QObject *session, int index, const QString &revision);
    Q_INVOKABLE void setFitPrefetch(QObject *session, const QList<int> &rows, const QString &revision);
    QSize textureSize() const { return m_textureSize; }
    bool viewing() const { return m_viewing; }
    void setViewing(bool);
    QQuickItem *viewingViewport() const { return m_viewport; }
    void setViewingViewport(QQuickItem *viewport);
    QQuickItem *detailSource() const;
    bool detailEnabled() const { return m_detailEnabled; }
    void setDetailEnabled(bool enabled);
    QRectF detailRect() const { return m_detailRect; }
    QSize detailSize() const { return m_detailSize; }
    bool isTextureProvider() const override;
    QSGTextureProvider *textureProvider() const override;
    static constexpr int CurveSamples = 257;
    using TransferCurve = std::array<std::array<float, 4>, CurveSamples>;
    static const TransferCurve *transferCurve(QQuickWindow *);
    qreal displayHeadroom() const { return m_displayHeadroom; }
    qreal contentHeadroom() const { return m_contentHeadroom; }
    bool active() const { return m_active; }
    bool presentationPending() const { return m_presentationPending; }
    QString hdrFormat() const { return m_hdrFormat; }
    QSize pixelSize() const { return m_pixelSize; }

signals:
    void activeChanged();
    void presentationPendingChanged();
    void displayHeadroomChanged();
    void hdrFormatChanged();
    void textureSizeChanged();
    void viewingChanged();
    void detailEnabledChanged();
    void viewingViewportChanged();
    void detailChanged();

protected:
    QSGNode *updatePaintNode(QSGNode *, UpdatePaintNodeData *) override;
#ifdef Q_OS_MACOS
    bool eventFilter(QObject *watched, QEvent *event) override;
#endif

private:
    void setPresentationState(bool active, bool pending);
    QPointer<QQuickItem> m_viewport;
    QSize m_textureSize;
    QRectF m_detailRect;
    QSize m_detailSize;
    qreal m_displayHeadroom = 1;
    qreal m_contentHeadroom = 1;
    bool m_viewing = true;
    bool m_detailEnabled = true;
    bool m_active = false;
    bool m_presentationPending = false;
    QString m_hdrFormat;
    QSize m_pixelSize;
#ifdef Q_OS_MACOS
    class Presentation;
    std::unique_ptr<Presentation> m_presentation;
    QMetaObject::Connection m_windowFrame;
    void prepareDetail(const QRect &region);
    QSharedPointer<ImageSourceCancellation> m_cancellation;
    QString m_sourceKey;
    void load(QString key, QString path, ImageSourceDescriptor descriptor,
              QSharedPointer<ImageSourceProvider> provider, QSize catalogSize = {});
    void synchronizeLayer();
#endif
};

} // namespace ZoinGallery
