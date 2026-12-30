#include "MacHdrImage.h"

namespace ZoinGallery {
#ifndef Q_OS_MACOS
MacHdrImage::MacHdrImage(QQuickItem *parent) : QQuickItem(parent) {}
MacHdrImage::~MacHdrImage() = default;
QQuickItem *MacHdrImage::detailSource() const { return nullptr; }
void MacHdrImage::setPath(const QString &) {}
void MacHdrImage::setGalleryEntry(QObject *, int, const QString &) {}
void MacHdrImage::setFitPrefetch(QObject *, const QList<int> &, const QString &) {}
bool MacHdrImage::isTextureProvider() const { return false; }
QSGTextureProvider *MacHdrImage::textureProvider() const { return nullptr; }
QSGNode *MacHdrImage::updatePaintNode(QSGNode *, UpdatePaintNodeData *) { return nullptr; }
const MacHdrImage::TransferCurve *MacHdrImage::transferCurve(QQuickWindow *) { return nullptr; }
#endif

void MacHdrImage::setViewingViewport(QQuickItem *viewport)
{
    if (m_viewport == viewport)
        return;
    m_viewport = viewport;
    emit viewingViewportChanged();
}

void MacHdrImage::setViewing(bool viewing)
{
    if (m_viewing == viewing)
        return;
    m_viewing = viewing;
    emit viewingChanged();
}

void MacHdrImage::setDetailEnabled(bool enabled)
{
    if (m_detailEnabled == enabled)
        return;
    m_detailEnabled = enabled;
    emit detailEnabledChanged();
}

void MacHdrImage::setPresentationState(bool active, bool pending)
{
    const bool updateActive = m_active != active;
    const bool updatePending = m_presentationPending != pending;
    m_active = active;
    m_presentationPending = pending;
    if (updateActive) {
        update();
        emit activeChanged();
    }
    if (updatePending)
        emit presentationPendingChanged();
}
} // namespace ZoinGallery
