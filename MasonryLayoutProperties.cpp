#include "MasonryLayout.h"
#include "GalleryViewportMotion.h"
#include "GalleryPixelGrid.h"

#include <ZoinGallery/GalleryCatalogSource.h>
#include <ZoinGallery/GallerySession.h>

#include <QQuickWindow>
#include <QSettings>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

bool propertyModelRequestsViewStatePreservation(QAbstractItemModel *model) {
    const auto *requestModel =
        dynamic_cast<const ZoinGallery::GalleryCatalogSource *>(model);
    return requestModel && requestModel->preserveViewStateOnReset();
}

} // namespace

void MasonryLayout::zoom(bool in) {
    if (_presentationMode == Columns || _presentationMode == Details) {
        const qreal previousDensity = _density;
        setDensity(_density + (in ? 2.0 : -2.0));
        if (!qFuzzyCompare(previousDensity, _density)) {
            reReadAndDecodeThumbnails();
        }
        return;
    }
    if (_presentationMode == Grid || _presentationMode == Icons) {
        const qreal canvasWidth = qMax<qreal>(
            1.0, width() - _paddingLeft - _paddingRight);
        const int currentColumns = effectiveColumnCount();
        const int targetColumns = in ? currentColumns - 1
                                     : currentColumns + 1;
        if (targetColumns < 1) {
            return;
        }

        // The interval for exactly N cells is
        // (canvasWidth / (N + 1), canvasWidth / N].  Pick its midpoint so
        // tiny floating-point differences cannot land on a boundary and make
        // an action keep the same number of visible cells.
        const qreal targetDensity = normalizedDensity(
            _presentationMode, canvasWidth /
            (static_cast<qreal>(targetColumns) + 0.5));
        const int resultingColumns = qMax(1, static_cast<int>(std::floor(
            canvasWidth / qMax<qreal>(1.0, targetDensity))));
        if (resultingColumns != targetColumns) {
            // The min/max density range can make the next cell count
            // unreachable (for example one cell at the maximum grid size).
            // A zoom action must then be a true no-op rather than silently
            // changing the pixel density while retaining the same lattice.
            return;
        }
        const qreal previousDensity = _density;
        setDensity(targetDensity);
        if (!qFuzzyCompare(previousDensity, _density)) {
            reReadAndDecodeThumbnails();
        }
        return;
    }
    if (layoutMode() != CalcLayoutMasonry || width() <= _paddingLeft + _paddingRight) {
        return;
    }
    constexpr int minimumHeight = 30;
    constexpr int maximumHeight = 500;
    const int limit = in ? maximumHeight : minimumHeight;
    if (_targetHeight == limit) {
        return;
    }
    const int increment = in ? 1 : -1;
    auto request = layoutRequest();
    request.density = _targetHeight;
    QSizeF referenceSize = GridView_Folder;
    // Follow the current thumbnail's aspect ratio so a step adds one
    // portrait or landscape tile to a row at the corresponding density.
    if (thumbnailsEnabled()) {
        if (const auto *brick = brickAt(_currentIndex);
            brick && !brick->originalSize.isEmpty()) {
            referenceSize = brick->originalSize;
        } else if (sparseMasonryLayout() && _model && _knownImageSizeRole >= 0) {
            const QSize size = _model->index(_currentIndex, 0)
                .data(_knownImageSizeRole).toSize();
            if (!size.isEmpty()) {
                referenceSize = size;
            }
        }
    }
    const auto rowCapacity = [&] {
        return ZoinGallery::JustifiedMasonryStrategy::uniformRowCapacity(
            request, referenceSize);
    };
    const int currentCapacity = rowCapacity();
    int nextCapacity = currentCapacity;
    int rangeStart = _targetHeight;
    int targetHeight = limit;
    for (int height = _targetHeight; height != limit;) {
        height += increment;
        request.density = height;
        const int capacity = rowCapacity();
        if (capacity == nextCapacity) {
            continue;
        }
        if (nextCapacity != currentCapacity) {
            targetHeight = (rangeStart + height - increment) / 2;
            break;
        }
        nextCapacity = capacity;
        rangeStart = height;
    }
    setTargetHeight(targetHeight);
    reReadAndDecodeThumbnails();
}

void MasonryLayout::updateNeedScroll() {
    if (_containedPreview) {
        if (_needScroll) { _needScroll = false; emit needScrollChanged(); }
        return;
    }
    // Sparse fixed layouts intentionally leave _bricks empty: only the
    // viewport-sized facade window is materialized. Their overflow is defined
    // by the model's logical row count and analytic content extent.
    if (logicalBrickCount() <= 0) {
        if (_needScroll) {
            _needScroll = false;
            emit needScrollChanged();
        }
        return;
    }
    // Grouped geometry includes headers and independent rows per section.
    // Repacking those bricks as one ungrouped list can incorrectly hide the bar.
    if (groupingActive() || _presentationMode != Masonry || sparseMasonryLayout()) {
        const bool newNeedScroll = _contentHeight > viewportExtent();
        if (newNeedScroll != _needScroll && height() > 0) {
            _needScroll = newNeedScroll;
            emit needScrollChanged();
        }
        return;
    }
    // Variable-height Masonry cannot derive overflow from placeholder rows.
    // A sparse catalog may therefore have a logical count before it has any
    // concrete bricks; retain the old no-scroll state until geometry exists.
    if (_bricks.isEmpty()) {
        if (_needScroll) {
            _needScroll = false;
            emit needScrollChanged();
        }
        return;
    }
    // Legacy nested folder-preview Masonry layouts never own a scroll surface.
    // Fixed presentation strategies, however, are also used by the reusable
    // external panel and must expose their real viewport overflow.
    if (isEmbedded()) {
        return;
    }

    bool newNeedScroll = _contentHeight > height();
    if (newNeedScroll != _needScroll && height() > 0) {
        QList<MasonryBrick> bricks = _bricks;
        // TODO: Scrollbar height is hardcoded here
        calcLayout(bricks, width() - _paddingLeft - _paddingRight + (newNeedScroll ? 0 : 16), _targetHeight, _spacing,
                   !_listView, _paddingTop, layoutMode());

        const int newContentHeight = static_cast<int>(
            bricks.last().y + bricks.last().normalizedSize.height()
            + _paddingBottom);
        newNeedScroll = newContentHeight > height();
        if (newNeedScroll != _needScroll && newContentHeight > 0) {
            _needScroll = newNeedScroll;
            emit needScrollChanged();
        }
    }
}

void MasonryLayout::pushBrickItem(BrickItem *item) {
    _delegatePool.release(item);
}

bool MasonryLayout::keepsMasonryResetSpares() const {
    return _presentationMode == Masonry && !_containedPreview
        && _visualSnapshotRole >= 0 && !_presentationModeCommitInProgress;
}

void MasonryLayout::trimFreeDelegatePool() {
    // Adjacent columns enter before the old column leaves. Keep anonymous
    // spares across commits instead of rebuilding that entire column next time.
    // A small parent folder must not shrink Masonry's spare pool on return.
    // Only slots of the current component can remain in the bounded pool.
    constexpr int spareLimit = 64;
    const int retained = keepsMasonryResetSpares()
        ? spareLimit : qMin(spareLimit, _delegatePool.liveCount());
    _delegatePool.trimSurplus(_presentationModeCommitInProgress
        ? 0 : retained,
        reinterpret_cast<quintptr>(delegateComponent(_presentationMode)));
}

QSize MasonryLayout::dp(QSizeF value) {
    return QSize(dp(value.width()), dp(value.height()));
}

qreal MasonryLayout::dp(qreal value) {
    return qRound(value * dpValue());
}

qreal MasonryLayout::dpValue() {
    if (_devicePixelRatioOverride > 0) {
        _dp = _devicePixelRatioOverride;
    }
    else if (QWindow *window_ = window()) {
        _dp = window_->devicePixelRatio();
    }
    return _dp;
}

qreal MasonryLayout::devicePixelRatio() const {
    return _devicePixelRatioOverride > 0
        ? _devicePixelRatioOverride : window() ? window()->devicePixelRatio() : _dp;
}

void MasonryLayout::setDevicePixelRatio(qreal value) {
    const qreal normalized = value > 0 ? value : 0;
    if (qFuzzyCompare(_devicePixelRatioOverride, normalized)) {
        return;
    }
    _devicePixelRatioOverride = normalized;
    emit devicePixelRatioChanged();
    // Every painted brick and the common viewport use the actual pixel grid.
    updatePixelGridOrigin();
    rewrap(false);
    reReadAndDecodeThumbnails();
}

QFont MasonryLayout::iconLabelFont() const {
    return _iconLabelFont;
}

bool MasonryLayout::deferDelegateRefreshOnReset() const {
    return _deferDelegateRefreshOnReset;
}

void MasonryLayout::setDeferDelegateRefreshOnReset(bool defer) {
    if (_deferDelegateRefreshOnReset == defer) {
        return;
    }
    _deferDelegateRefreshOnReset = defer;
    emit deferDelegateRefreshOnResetChanged();
}

MasonryLayout::PresentationMode MasonryLayout::presentationMode() const {
    return _presentationMode;
}

void MasonryLayout::requestRewrap(bool animate) {
    _fixedLayoutPlanCached = false;
    if (_layoutUpdateDepth > 0) {
        _layoutUpdateNeedsRewrap = true;
        // One non-animated participant makes the whole atomic commit
        // non-animated. Presentation switches always take this path.
        _layoutUpdateAnimate = _layoutUpdateAnimate && animate;
        return;
    }
    rewrap(animate);
}

void MasonryLayout::capturePresentationViewportAnchor(
    qreal *viewportY, bool *wasVisible) const {
    if (!viewportY || !wasVisible) {
        return;
    }
    *viewportY = 0;
    *wasVisible = false;
    if (_currentIndex < 0 || _currentIndex >= logicalBrickCount()) {
        return;
    }
    const QRectF geometry = indexGeometry(_currentIndex);
    *wasVisible = geometry.isValid() && !geometry.isEmpty()
        && geometry.top() < _contentY + height()
        && geometry.bottom() > _contentY;
    if (*wasVisible) {
        *viewportY = geometry.top() - _contentY;
    }
}

void MasonryLayout::prepareViewportForModelReset(
    int cursorIndex, qreal savedOffset, bool restoreSavedOffset) {
    _preparedResetViewportPending = true;
    _preparedResetViewportRestoresOffset = restoreSavedOffset;
    _preparedResetCursorIndex = cursorIndex;
    _preparedResetScrollOffset = qMax<qreal>(0, savedOffset);
}

void MasonryLayout::beginLayoutUpdate() {
    if (_layoutUpdateDepth++ > 0) {
        return;
    }
    _layoutUpdateNeedsRewrap = false;
    _layoutUpdateAnimate = true;
    _layoutUpdateNeedsPositionViewport = false;
    _layoutUpdateNeedsScrollRefresh = false;
    _layoutUpdatePresentationModeChanged = false;
    _layoutUpdateModelResetSnapshotRefresh = false;
    capturePresentationViewportAnchor(
        &_layoutUpdateCurrentViewportY,
        &_layoutUpdateCurrentWasVisible);
}

void MasonryLayout::endLayoutUpdate() {
    if (_layoutUpdateDepth <= 0) {
        return;
    }
    if (--_layoutUpdateDepth > 0) {
        return;
    }

    const bool needsRewrap = _layoutUpdateNeedsRewrap;
    const bool animate = _layoutUpdateAnimate;
    const bool needsPositionViewport =
        _layoutUpdateNeedsPositionViewport;
    const bool needsScrollRefresh = _layoutUpdateNeedsScrollRefresh;
    const bool presentationModeChanged =
        _layoutUpdatePresentationModeChanged;
    const bool modelResetSnapshotRefresh =
        _layoutUpdateModelResetSnapshotRefresh;
    const qreal previousCurrentViewportY =
        _layoutUpdateCurrentViewportY;
    const bool previousCurrentWasVisible =
        _layoutUpdateCurrentWasVisible;

    _layoutUpdateNeedsRewrap = false;
    _layoutUpdateAnimate = true;
    _layoutUpdateNeedsPositionViewport = false;
    _layoutUpdateNeedsScrollRefresh = false;
    _layoutUpdatePresentationModeChanged = false;
    _layoutUpdateModelResetSnapshotRefresh = false;

    if (needsPositionViewport) {
        positionViewport();
    }
    if (presentationModeChanged) {
        // setDensity() may have requested a same-mode viewport anchor after
        // setPresentationMode(). A cross-mode switch owns the stronger
        // current-item viewport contract below.
        _preserveViewportAnchorForNextRewrap = false;
        completePresentationModeChange(previousCurrentViewportY,
                                       previousCurrentWasVisible);
    }
    else if (needsRewrap) {
        rewrap(animate);
    }
    if (modelResetSnapshotRefresh) {
        _visualSnapshotRefresh = false;
        scheduleDeferredDelegateMaterialization();
        update();
    }
    if (needsScrollRefresh) {
        updateNeedScroll();
    }
}

void MasonryLayout::completePresentationModeChange(
    qreal previousCurrentViewportY, bool previousCurrentWasVisible) {
    if (_model && (_presentationMode == Details
                   || (_presentationMode != Masonry && !isEmbedded()))) {
        dynamic_cast<ZoinGallery::GalleryCatalogSource *>(_model)
            ->cancelAllDecodeRunners();
    }
    const qreal previousContentY = _contentY;
    Q_ASSERT(!_deferDelegateWindowCommit);
    _deferDelegateWindowCommit = true;
    rewrap(false);

    // A raw pixel contentY has no semantic meaning across presentation modes:
    // Icons and Grid, for example, use different row pitches and column
    // counts. Preserve the current item's viewport-space Y when possible,
    // then clamp only as much as needed to keep the whole new cell visible.
    // This happens synchronously so the first rendered frame is valid.
    if (_currentIndex >= 0 && _currentIndex < logicalBrickCount()) {
        const QRectF currentGeometry = indexGeometry(_currentIndex);
        if (currentGeometry.isValid() && !currentGeometry.isEmpty()) {
            qreal targetY = _contentY;
            if (_presentationMode == Columns) {
                if (currentGeometry.left() < targetY) {
                    targetY = currentGeometry.left();
                }
                else if (currentGeometry.right() > targetY + width()) {
                    targetY = currentGeometry.right() - width();
                }
            }
            else if (previousCurrentWasVisible) {
                const qreal desired = currentGeometry.top()
                    - previousCurrentViewportY;
                const qreal minimumForVisibility =
                    currentGeometry.bottom() - height();
                targetY = qBound(
                    qMin(currentGeometry.top(), minimumForVisibility),
                    desired,
                    qMax(currentGeometry.top(), minimumForVisibility));
            }
            else {
                if (currentGeometry.top() < targetY) {
                    targetY = currentGeometry.top();
                }
                else if (currentGeometry.bottom() > targetY + height()) {
                    targetY = currentGeometry.bottom() - height();
                }
            }
            targetY = qBound<qreal>(
                0, targetY, maximumContentOffset());
            if (!qFuzzyCompare(targetY + 1, _contentY + 1)) {
                setContentY(targetY);
            }
        }
    }
    _deferDelegateWindowCommit = false;
    // rewrap() must first compute target-mode geometry before the semantic
    // cursor anchor can be converted into contentY. Populate delegates only
    // now, at that final offset, instead of painting and discarding a viewport
    // addressed by the outgoing mode's unrelated numeric scroll coordinate.
    _presentationModeCommitInProgress = true;
    updateProperties(false);
    _presentationModeCommitInProgress = false;
    updateNeedScroll();
    if (!qFuzzyCompare(previousContentY + 1, _contentY + 1)) {
        emit contentYChanged();
    }
    if (_presentationMode == Masonry) {
        reReadAndDecodeThumbnails();
    }
    else {
        emit layoutReset();
        planViewportThumbnails(_overscanIndexSet, true);
    }
}

void MasonryLayout::setPresentationMode(PresentationMode mode) {
    const int normalizedValue = qBound(
        static_cast<int>(Masonry), static_cast<int>(mode),
        static_cast<int>(Icons));
    mode = static_cast<PresentationMode>(normalizedValue);
    if (_presentationMode == mode) {
        return;
    }
    qreal previousCurrentViewportY = _layoutUpdateCurrentViewportY;
    bool previousCurrentWasVisible = _layoutUpdateCurrentWasVisible;
    if (_layoutUpdateDepth == 0) {
        capturePresentationViewportAnchor(
            &previousCurrentViewportY, &previousCurrentWasVisible);
    }
    _presentationMode = mode;
    if (mode == Masonry && _metadataSettledRole >= 0 && canUseLightweightRows()
        && !_sparseCatalogRows) {
        for (auto &brick : _bricks) {
            if (brick.modelIsImage) {
                brick.masonryGeometryReady = false;
                if (brick.item)
                    brick.item->setProperty("masonryGeometryReady", false);
            }
        }
        scheduleLightweightRewrap();
    }
    _density = _modeDensities[normalizedValue];
    _targetHeight = qRound(_density);
    _currentLoadingRow.clear();
    _thumbnailPlanner.reset();
    _windowTopIndex = qBound(
        0, _topItem, maximumWindowTopIndex());
    if (_presentationMode == Columns && _currentIndex >= 0) {
        _windowTopIndex = windowTopIndexForIndex(_currentIndex);
    }
    if (_persistSettings && !isEmbedded()) {
        QSettings settings;
        settings.setValue(QStringLiteral("layout/presentationMode"),
                          normalizedValue);
    }
    emit presentationModeChanged();
    emit densityChanged();
    emit targetExtentChanged();
    emit targetHeightChanged();
    if (_layoutUpdateDepth > 0) {
        _layoutUpdatePresentationModeChanged = true;
        requestRewrap(false);
        return;
    }
    completePresentationModeChange(previousCurrentViewportY,
                                   previousCurrentWasVisible);
}

int MasonryLayout::columnCount() const {
    return _columnCount;
}

void MasonryLayout::setColumnCount(int columnCount) {
    columnCount = qBound(2, columnCount, 20);
    if (_columnCount == columnCount) {
        return;
    }
    _columnCount = columnCount;
    if (_persistSettings && !isEmbedded()) {
        QSettings settings;
        settings.setValue(QStringLiteral("layout/columnCount"),
                          _columnCount);
    }
    emit columnCountChanged();
    if (_presentationMode == Columns) {
        _windowTopIndex = qBound(
            0, _windowTopIndex, maximumWindowTopIndex());
        requestRewrap(false);
    }
}

qreal MasonryLayout::density() const {
    return _density;
}

void MasonryLayout::setDensity(qreal density) {
    density = normalizedDensity(_presentationMode, density);
    if (qFuzzyCompare(_density, density)) {
        return;
    }
    _density = density;
    _modeDensities[static_cast<int>(_presentationMode)] = density;
    if (_presentationMode != Masonry) {
        // Density is a user-facing zoom operation. Preserve the old layout's
        // semantic viewport anchor for exactly the rewrap below; unrelated
        // initialization, presentation and model rewraps must not resurrect
        // a stale viewport position.
        _preserveViewportAnchorForNextRewrap = true;
    }
    const int previousTargetHeight = _targetHeight;
    _targetHeight = qRound(density);
    if (_persistSettings && !isEmbedded()) {
        QSettings settings;
        const QString name = presentationModeSettingsName(_presentationMode);
        settings.setValue(QStringLiteral("layout/%1/density").arg(name),
                          _density);
        settings.setValue(
            QStringLiteral("layout/%1/targetExtent").arg(name),
            _targetHeight);
        if (_presentationMode == Masonry) {
            settings.setValue(QStringLiteral("targetHeight"),
                              _targetHeight);
        }
    }
    requestRewrap();
    emit densityChanged();
    emit targetExtentChanged();
    if (previousTargetHeight != _targetHeight) {
        emit targetHeightChanged();
    }
}

int MasonryLayout::targetExtent() const {
    return qRound(_density);
}

void MasonryLayout::setTargetExtent(int targetExtent) {
    setDensity(targetExtent);
}

int MasonryLayout::targetHeight() const {
    return _targetHeight;
}

void MasonryLayout::setTargetHeight(int newTargetHeight) {
    setDensity(newTargetHeight);
}

int MasonryLayout::windowTopIndex() const {
    return _windowTopIndex;
}

void MasonryLayout::setWindowTopIndex(int index) {
    index = qBound(0, index, maximumWindowTopIndex());
    if (_windowTopIndex == index) {
        return;
    }
    const qreal oldContentY = _contentY;
    _windowTopIndex = index;
    _contentY = contentYForWindowTopIndex(index);
    // An explicit window jump is authoritative.  Keep the semantic anchor in
    // sync before rewrap(), otherwise a stale anchor from the previous
    // horizontal viewport can immediately restore the old column.
    _topItem = _windowTopIndex;
    _topItemOffset = _topItem >= 0 && _topItem < logicalBrickCount()
        ? indexGeometry(_topItem).x() - _contentY : 0;
    emit windowTopIndexChanged();
    rewrap(false);
    if (!qFuzzyCompare(oldContentY, _contentY)) {
        emit contentYChanged();
    }
}

QVariantList MasonryLayout::visibleIndexes() const {
    QList<int> indexes = _visibleIndexSet.values();
    std::sort(indexes.begin(), indexes.end());
    QVariantList result;
    result.reserve(indexes.size());
    for (const int index : std::as_const(indexes)) {
        result.append(index);
    }
    return result;
}

QVariantList MasonryLayout::overscanIndexes() const {
    QList<int> indexes = _overscanIndexSet.values();
    std::sort(indexes.begin(), indexes.end());
    QVariantList result;
    result.reserve(indexes.size());
    for (const int index : std::as_const(indexes)) {
        result.append(index);
    }
    return result;
}

QVariantList MasonryLayout::layoutBands() const {
    QVariantList result;
    result.reserve(_layoutBands.size());
    for (int bandIndex = 0; bandIndex < _layoutBands.size(); ++bandIndex) {
        const LayoutBand &band = _layoutBands.at(bandIndex);
        QVariantList indexes;
        indexes.reserve(band.indexes.size());
        for (const int index : band.indexes) {
            indexes.append(index);
        }
        result.append(QVariantMap{
            {QStringLiteral("bandIndex"), bandIndex},
            {QStringLiteral("row"), band.row},
            {QStringLiteral("top"), band.top},
            {QStringLiteral("bottom"), band.bottom},
            {QStringLiteral("indexes"), indexes},
        });
    }
    return result;
}

QVariantList MasonryLayout::groupRanges() const {
    QVariantList result;
    result.reserve(_groupRanges.size());
    for (const auto &group : _groupRanges) {
        result.append(QVariantMap{
            {QStringLiteral("key"), group.key},
            {QStringLiteral("title"), group.title},
            {QStringLiteral("startIndex"), group.start},
            {QStringLiteral("count"), group.count},
        });
    }
    return result;
}

void MasonryLayout::setGroupRanges(const QVariantList &ranges) {
    QVector<ZoinGallery::GalleryLayoutGroup> next;
    next.reserve(ranges.size());
    for (const QVariant &value : ranges) {
        const QVariantMap map = value.toMap();
        bool startOk = false;
        bool countOk = false;
        int start = map.value(QStringLiteral("startIndex"))
                        .toInt(&startOk);
        if (!startOk) {
            start = map.value(QStringLiteral("start")).toInt(&startOk);
        }
        const int count = map.value(QStringLiteral("count")).toInt(&countOk);
        const QString key = map.value(QStringLiteral("key")).toString();
        QString title = map.value(QStringLiteral("title")).toString();
        if (title.isEmpty()) {
            title = key;
        }
        if (!startOk || !countOk || start < 0 || count <= 0
            || title.isEmpty()) {
            continue;
        }
        next.append({.start = start, .count = count,
                     .key = key, .title = title});
    }
    std::sort(next.begin(), next.end(), [](const auto &left,
                                            const auto &right) {
        if (left.start != right.start) {
            return left.start < right.start;
        }
        return left.count < right.count;
    });
    bool same = next.size() == _groupRanges.size();
    for (qsizetype index = 0; same && index < next.size(); ++index) {
        const auto &left = next.at(index);
        const auto &right = _groupRanges.at(index);
        same = left.start == right.start && left.count == right.count
            && left.key == right.key && left.title == right.title;
    }
    if (same) {
        return;
    }
    if (_currentIndex >= _visibleStart && _currentIndex <= _visibleEnd
        && _currentIndex >= 0 && _currentIndex < logicalBrickCount()) {
        _currentIndexOffsetOverride =
            _contentY - indexGeometry(_currentIndex).y();
    } else {
        _preserveViewportAnchorForNextRewrap = true;
    }
    _groupRanges = std::move(next);
    invalidateIconCaptionMetrics();
    _fixedLayoutPlanCached = false;
    emit groupRangesChanged();
    requestRewrap(false);
}

QVector<ZoinGallery::GalleryGroupHeader>
MasonryLayout::groupHeaderGeometryVector() const {
    if (_presentationMode == Masonry) {
        return _masonryGroupHeaders;
    }
    return fixedLayoutPlan().groupHeaders;
}

QVariantList MasonryLayout::groupHeaderGeometries() const {
    const QVector<ZoinGallery::GalleryGroupHeader> headers =
        groupHeaderGeometryVector();
    QVariantList result;
    result.reserve(headers.size());
    for (const auto &header : headers) {
        result.append(QVariantMap{
            {QStringLiteral("key"), header.key},
            {QStringLiteral("title"), header.title},
            {QStringLiteral("x"), header.geometry.x()},
            {QStringLiteral("y"), header.geometry.y()},
            {QStringLiteral("width"), header.geometry.width()},
            {QStringLiteral("height"), header.geometry.height()},
        });
    }
    return result;
}

QVariantList MasonryLayout::visibleGroupHeaderGeometries() const {
    const QVector<ZoinGallery::GalleryGroupHeader> headers =
        groupHeaderGeometryVector();
    const bool horizontal = _presentationMode == Columns;
    const qreal start = _contentY;
    const qreal end = start + viewportExtent();
    const auto first = std::lower_bound(
        headers.cbegin(), headers.cend(), start,
        [horizontal](const ZoinGallery::GalleryGroupHeader &header,
                     qreal position) {
            const qreal trailing = horizontal ? header.geometry.right()
                                              : header.geometry.bottom();
            return trailing < position;
        });
    QVariantList result;
    for (auto current = first; current != headers.cend(); ++current) {
        const qreal leading = horizontal ? current->geometry.left()
                                         : current->geometry.top();
        if (leading > end) {
            break;
        }
        const QRectF geometry = ZoinGallery::PixelGrid::snapDeviceRect(
            current->geometry, devicePixelRatio());
        result.append(QVariantMap{
            {QStringLiteral("key"), current->key},
            {QStringLiteral("title"), current->title},
            {QStringLiteral("x"), geometry.x()},
            {QStringLiteral("y"), geometry.y()},
            {QStringLiteral("width"), geometry.width()},
            {QStringLiteral("height"), geometry.height()},
        });
    }
    return result;
}

qreal MasonryLayout::groupHeaderHeight() const {
    return groupingActive()
        ? qMax<qreal>(22, qRound(_groupHeaderExtent * devicePixelRatio()) / devicePixelRatio())
        : _groupHeaderHeight;
}

void MasonryLayout::setGroupHeaderHeight(qreal height) {
    if (!qIsFinite(height)) {
        return;
    }
    height = qMax<qreal>(0, height);
    if (qAbs(_groupHeaderHeight - height) < 0.0001) {
        return;
    }
    if (_currentIndex >= _visibleStart && _currentIndex <= _visibleEnd
        && _currentIndex >= 0 && _currentIndex < logicalBrickCount()) {
        _currentIndexOffsetOverride =
            _contentY - indexGeometry(_currentIndex).y();
    } else {
        _preserveViewportAnchorForNextRewrap = true;
    }
    _groupHeaderHeight = height;
    _fixedLayoutPlanCached = false;
    emit groupHeaderHeightChanged();
    requestRewrap(false);
}

QVariantList MasonryLayout::groups() const
{
    return _groupDescriptors;
}

void MasonryLayout::setGroups(const QVariantList &groups)
{
    if (_groupDescriptors == groups) {
        return;
    }
    _groupDescriptors = groups;
    const int catalogCount = _model ? _model->rowCount() : -1;
    if (!_groupIndex.setDescriptors(_groupDescriptors, catalogCount)) {
        _groupIndex.clear();
    }
    restoreGroupState();
    invalidateIconCaptionMetrics();
    emit groupsChanged();
    requestRewrap(false);
    // The ungrouped rewrap path does not publish header geometry. Notify even
    // when clearing groups leaves the viewport/content extent unchanged.
    emit groupHeadersChanged();
}

QString MasonryLayout::groupStateKey() const
{
    return _groupStateKey;
}

void MasonryLayout::setGroupStateKey(const QString &key)
{
    if (_groupStateKey == key) {
        return;
    }
    saveGroupState();
    _groupStateKey = key;
    restoreGroupState();
    emit groupStateKeyChanged();
    requestRewrap(false);
}

ZoinGallery::GallerySession *MasonryLayout::groupSession() const
{
    return _groupSession;
}

bool MasonryLayout::thumbnailsEnabled() const
{
    return _thumbnailsEnabled;
}

void MasonryLayout::setThumbnailsEnabled(bool enabled)
{
    if (_thumbnailsEnabled == enabled) {
        return;
    }
    _thumbnailsEnabled = enabled;
    const auto updateBrick = [this, enabled](MasonryBrick &brick) {
        if (!brick.modelIsImage) {
            return;
        }
        const QSize size = enabled && brick.modelKnownSize.isValid()
            ? brick.modelKnownSize : GridView_Folder.toSize();
        brick.originalSize = size;
        brick.masonryGeometryReady = enabled
            ? (_metadataSettledRole < 0 || brick.modelMetadataSettled
               || _presentationMode != Masonry)
            : true;
        if (brick.item) {
            brick.item->setProperty("masonryGeometryReady",
                                    brick.masonryGeometryReady);
        }
    };
    for (MasonryBrick &brick : _bricks) {
        updateBrick(brick);
    }
    for (auto it = _sparseBricks.begin(); it != _sparseBricks.end(); ++it) {
        updateBrick(it.value());
    }
    _preserveViewportAnchorForNextRewrap = true;
    emit thumbnailsEnabledChanged();
    requestRewrap(false);
    if (enabled) {
        planViewportThumbnails(_overscanIndexSet);
    }
}

void MasonryLayout::setGroupSession(ZoinGallery::GallerySession *session)
{
    if (_groupSession == session) {
        return;
    }
    saveGroupState();
    if (_groupSessionThumbnailsConnection) {
        disconnect(_groupSessionThumbnailsConnection);
        _groupSessionThumbnailsConnection = {};
    }
    _groupSession = session;
    if (session) {
        setThumbnailsEnabled(session->thumbnailsEnabled());
        _groupSessionThumbnailsConnection = connect(
            session, &ZoinGallery::GallerySession::thumbnailsEnabledChanged,
            this, [this, session]() {
                if (_groupSession == session) {
                    setThumbnailsEnabled(session->thumbnailsEnabled());
                }
            });
    } else {
        setThumbnailsEnabled(true);
    }
    restoreGroupState();
    emit groupSessionChanged();
    requestRewrap(false);
}

QVariantList MasonryLayout::visibleGroupHeaders() const
{
    QVariantList result;
    if (!groupingActive()) {
        return result;
    }
    const qreal headerHeight = groupHeaderHeight();
    const bool horizontal = _presentationMode == Columns;
    const qreal start = _contentY;
    const qreal end = _contentY + (horizontal ? width() : height());
    if (!horizontal) {
        const QVariantList candidates = _groupIndex.headersForRange(
            start, end, height());
        result.reserve(candidates.size());
        for (const QVariant &candidateValue : candidates) {
            QVariantMap candidate = candidateValue.toMap();
            const qreal offset = candidate.value(
                QStringLiteral("offset")).toReal();
            candidate.insert(QStringLiteral("x"), 0);
            candidate.insert(QStringLiteral("y"), offset - _contentY);
            candidate.insert(QStringLiteral("width"), width());
            candidate.insert(QStringLiteral("height"), headerHeight);
            result.append(candidate);
        }
        return result;
    }

    const qreal cellWidth = qMax<qreal>(1, fixedLayoutPlan().cellWidth);
    const auto firstIt = std::lower_bound(
        _groupSections.cbegin(), _groupSections.cend(), start,
        [](const GroupSection &section, qreal value) {
            return section.offset + section.extent < value;
        });
    const auto lastIt = std::upper_bound(
        _groupSections.cbegin(), _groupSections.cend(), end,
        [](qreal value, const GroupSection &section) {
            return value < section.offset;
        });
    const int firstGroup = static_cast<int>(std::distance(
        _groupSections.cbegin(), firstIt));
    const int lastGroup = static_cast<int>(std::distance(
        _groupSections.cbegin(), lastIt));
    for (int group = firstGroup; group < lastGroup; ++group) {
        const GroupSection &section = _groupSections.at(group);
        const auto *descriptor = _groupIndex.descriptor(group);
        for (int column = 0; column < section.columns; ++column) {
            const qreal offset = section.offset + column * cellWidth;
            if (offset + cellWidth < start || offset > end) {
                continue;
            }
            result.append(QVariantMap{
                {QStringLiteral("key"), descriptor->key},
                {QStringLiteral("title"), descriptor->title},
                {QStringLiteral("count"), descriptor->count},
                {QStringLiteral("collapsed"),
                 _groupIndex.isCollapsed(group)},
                {QStringLiteral("groupIndex"), group},
                {QStringLiteral("column"), column},
                {QStringLiteral("offset"), offset},
                {QStringLiteral("extent"), cellWidth},
                {QStringLiteral("groupOffset"), section.offset},
                {QStringLiteral("groupExtent"), section.extent},
                {QStringLiteral("headerExtent"), headerHeight},
                {QStringLiteral("x"), offset - _contentY},
                {QStringLiteral("y"), _paddingTop},
                {QStringLiteral("width"), cellWidth},
                {QStringLiteral("height"), headerHeight},
            });
        }
    }
    return result;
}

bool MasonryLayout::groupingActive() const
{
    return !_containedPreview && _groupIndex.active();
}


void MasonryLayout::saveGroupState()
{
    if (_groupStateKey.isEmpty() || !_groupIndex.active()) {
        return;
    }
    const QSet<QString> collapsed = _groupIndex.collapsedKeys();
    _groupCollapsedState.insert(_groupStateKey, collapsed);
    while (_groupCollapsedState.size() > 64) {
        _groupCollapsedState.erase(_groupCollapsedState.begin());
    }
    if (_groupSession) {
        QStringList keys = collapsed.values();
        keys.sort();
        _groupSession->setCollapsedGroupKeys(_groupStateKey, keys);
    }
}

void MasonryLayout::restoreGroupState()
{
    if (!_groupIndex.active()) {
        return;
    }
    if (_groupSession) {
        QSet<QString> collapsed;
        for (const QString &key :
             _groupSession->collapsedGroupKeys(_groupStateKey)) {
            collapsed.insert(key);
        }
        _groupIndex.setCollapsedKeys(collapsed);
    } else {
        _groupIndex.setCollapsedKeys(_groupCollapsedState.value(_groupStateKey));
    }
}

bool MasonryLayout::toggleGroup(const QString &key)
{
    return setGroupCollapsed(key, !_groupIndex.isCollapsed(key));
}

bool MasonryLayout::setGroupCollapsed(const QString &key, bool collapsed)
{
    if (!groupingActive() || !_groupIndex.setCollapsed(key, collapsed)) {
        return false;
    }
    saveGroupState();
    requestRewrap(false);
    emit groupHeadersChanged();
    return true;
}

bool MasonryLayout::isGroupCollapsed(const QString &key) const
{
    return groupingActive() && _groupIndex.isCollapsed(key);
}

int MasonryLayout::groupForIndex(int index) const
{
    return groupingActive() ? _groupIndex.groupForSourceIndex(index) : -1;
}

int MasonryLayout::nearestVisibleIndexOutsideGroup(
    int index, const QString &key, bool forward) const
{
    const int count = logicalBrickCount();
    if (count <= 0) {
        return -1;
    }
    if (!groupingActive()) {
        const int candidate = index + (forward ? 1 : -1);
        return candidate >= 0 && candidate < count ? candidate : -1;
    }
    const int group = _groupIndex.groupForSourceIndex(index);
    if (group >= 0 && _groupIndex.descriptor(group)->key == key) {
        const auto *descriptor = _groupIndex.descriptor(group);
        return forward
            ? _groupIndex.nearestVisibleSourceIndex(
                  descriptor->startIndex + descriptor->count - 1, true)
            : _groupIndex.nearestVisibleSourceIndex(
                  descriptor->startIndex, false);
    }
    return _groupIndex.nearestVisibleSourceIndex(index, forward);
}

int MasonryLayout::nearestVisibleIndex(int index, bool forward) const
{
    const int count = logicalBrickCount();
    if (count <= 0) {
        return -1;
    }
    if (groupingActive()) {
        return _groupIndex.nearestVisibleSourceIndex(index, forward);
    }
    const int candidate = index + (forward ? 1 : -1);
    return candidate >= 0 && candidate < count ? candidate : -1;
}

QVariantList MasonryLayout::visibleIndexesInRange(int first, int last) const
{
    QVariantList result;
    const int count = logicalBrickCount();
    if (count <= 0) {
        return result;
    }
    if (groupingActive()) {
        const QVector<int> indexes =
            _groupIndex.visibleSourceIndexesInRange(first, last);
        result.reserve(indexes.size());
        for (const int index : indexes) {
            result.append(index);
        }
        return result;
    }
    first = qBound(0, first, count - 1);
    last = qBound(0, last, count - 1);
    if (first > last) {
        std::swap(first, last);
    }
    result.reserve(last - first + 1);
    for (int index = first; index <= last; ++index) {
        result.append(index);
    }
    return result;
}

quint64 MasonryLayout::layoutRevision() const {
    return _layoutRevision;
}

quint64 MasonryLayout::delegateCommitRevision() const {
    return _delegateCommitRevision;
}

qreal MasonryLayout::contentY() const {
    return _contentY;
}

void MasonryLayout::setScrollAnimationRunning(bool running) {
    if (_scrollAnimationRunning == running) return;
    _scrollAnimationRunning = running;
    // Leave the aligned starting pose intact until the first motion frame.
    // A pause, including the auto-scroll dead zone, restores the resting grid.
    if (!running) positionViewport();
    emit scrollAnimationRunningChanged();
}

void MasonryLayout::setContentY(qreal newContentY) {
    newContentY = qBound<qreal>(-_overscrollLimit, newContentY,
                               maximumContentOffset() + _overscrollLimit);
    if (_presentationMode == Columns) {
        const int nextTop = windowTopIndexForContentY(newContentY);
        if (nextTop != _windowTopIndex) {
            _windowTopIndex = nextTop;
            emit windowTopIndexChanged();
        }
        setContentYInternal(newContentY);
        _topItem = _windowTopIndex;
        _topItemOffset = _topItem >= 0 && _topItem < logicalBrickCount()
            ? indexGeometry(_topItem).x() - _contentY : 0;
        return;
    }
    setContentYInternal(newContentY);
    constexpr qreal edgeEpsilon = 0.001;
    if (_presentationMode == Masonry && !sparseMasonryLayout()) {
        // Preserve the first fully visible row, as in the original gallery.
        // A clipped row can change height on reflow and move the row below
        // it even when that clipped row retains its own viewport offset.
        const auto band = std::lower_bound(
            _layoutBands.cbegin(), _layoutBands.cend(), _contentY,
            [](const LayoutBand &candidate, qreal position) {
                return candidate.top + edgeEpsilon < position;
            });
        if (band != _layoutBands.cend() && !band->indexes.isEmpty()
            && band->top < _contentY + height()) {
            _topItem = band->indexes.constFirst();
        } else {
            const int clipped = bandIndexAt(_contentY);
            if (clipped >= 0 && !_layoutBands[clipped].indexes.isEmpty())
                _topItem = _layoutBands[clipped].indexes.constFirst();
        }
    } else {
        const qreal probe = qMax(_paddingTop + edgeEpsilon,
                                 _contentY + edgeEpsilon);
        const QList<int> leadingIndexes = indexesForVerticalRange(probe, probe);
        if (!leadingIndexes.isEmpty()) {
            _topItem = leadingIndexes.constFirst();
            if (_presentationMode == Masonry) {
                const int following = leadingIndexes.constLast() + 1;
                const QRectF followingGeometry = indexGeometry(following);
                if (following < logicalBrickCount() && followingGeometry.isValid()
                    && indexGeometry(_topItem).top() + edgeEpsilon < _contentY
                    && followingGeometry.top() + edgeEpsilon >= _contentY
                    && followingGeometry.top() < _contentY + height())
                    _topItem = following;
            }
        }
    }
    if (_topItem != -1 && _topItem < logicalBrickCount()) {
        _topItemOffset = indexGeometry(_topItem).y() - _contentY;
//        qDebug() << "set contentY" << newContentY << "top item" << _topItem << "offset" << _topItemOffset;
    }
//    _topItem = _visibleStart;
//    setCurrentIndex(_topItem);
}

qreal MasonryLayout::overscrollLimit() const {
    return _overscrollLimit;
}

void MasonryLayout::setOverscrollLimit(qreal limit) {
    limit = qIsFinite(limit) ? qBound<qreal>(0, limit, 240) : 0;
    if (qFuzzyCompare(_overscrollLimit, limit))
        return;
    _overscrollLimit = limit;
    setContentY(_contentY);
    emit overscrollLimitChanged();
}

void MasonryLayout::setContentYInternal(qreal newContentY) {
    static int depth = 0;
    depth++;
    if (qFuzzyCompare(_contentY, newContentY) || depth > 1) {
//        qDebug() << "skip";
        depth--;
        return;
    }
//    qDebug() << "contentY" << _contentY << "->" << newContentY;
    const bool scrolling = !_containedPreview
        && !_deferDelegateWindowCommit && !_delegateRefreshPending
        && !_visualSnapshotRefresh && !_presentationModeCommitInProgress
        && !_layoutUpdateDepth && _delegateLayoutRevision == _layoutRevision;
    const auto previousDelegates = scrolling
        ? delegateIndexesForCurrentViewport() : QList<int>{};
    const auto previousVisible = scrolling ? _visibleIndexSet : QSet<int>{};
    const auto previousGeneration = _delegateCatalogGeneration;
    const auto previousLayoutRevision = _layoutRevision;
    _contentY = newContentY;
    positionViewport();

    if (!_deferDelegateWindowCommit) {
        // Scrolling translates one shared surface. While its materialized rows
        // are unchanged, their metadata and geometry need no repeated commit.
        // Keep decode/metadata demand current even inside the same row window.
        // When the delegate range changes, updateProperties() publishes
        // demand itself. Avoid issuing duplicate directory-preview requests.
        const bool sameDelegates = scrolling
            && previousDelegates == delegateIndexesForCurrentViewport();
        const bool preparingPage = scrolling
            && preparingViewportMotion() && _viewportMotionState->page;
        if (sameDelegates || preparingPage) updateViewportIndexSets();
        const bool sameWindow = sameDelegates
            && previousGeneration == _delegateCatalogGeneration
            && previousLayoutRevision == _layoutRevision
            && previousVisible == _visibleIndexSet;
        const bool prepared = !sameWindow && preparingPage
            && previousGeneration == _delegateCatalogGeneration
            && previousLayoutRevision == _layoutRevision
            && commitPreparedMotionViewport(previousVisible);
        if (!sameWindow && !prepared) updateProperties();
        emit contentYChanged();
        // An empty header list cannot change when only the viewport moves.
        // Keep rewrap notifications intact so removing groups clears delegates.
        if (!_groupRanges.isEmpty() || groupingActive()) {
            emit groupHeaderGeometriesChanged();
        }
        if (groupingActive()) {
            emit groupHeadersChanged();
        }
    }
    depth--;
}

QRectF MasonryLayout::MasonryBrick::geometry() const {
    return QRectF(QPointF(x, y), normalizedSize);
}

QSize MasonryLayout::MasonryBrick::thumbnailSize(int spacing) const {
    if (previewGeometry.isValid() && !previewGeometry.isEmpty()) {
        return ZoinGallery::PixelGrid::snapLogicalRect(
            previewGeometry).toRect().size();
    }
    return ZoinGallery::PixelGrid::snapLogicalRect(
        geometry()).toRect().size() - QSize(spacing, spacing);
}

QAbstractItemModel *MasonryLayout::model() const {
    return _model;
}

void MasonryLayout::setModel(QAbstractItemModel *newModel) {
    if (_model == newModel) {
        return;
    }
    if (_model) {
        if (auto *source = dynamic_cast<ZoinGallery::GalleryCatalogSource *>(_model))
            source->requestDirectoryPreviews({});
        disconnect(_model, nullptr, this, nullptr);
    }
    _model = newModel;
    updateModelRoleCache();
    if (!_groupDescriptors.isEmpty()) {
        if (!_groupIndex.setDescriptors(_groupDescriptors,
                                        _model ? _model->rowCount() : -1)) {
            _groupIndex.clear();
        }
        restoreGroupState();
    }
    if (_model) {
        connect(_model, &QObject::destroyed, this, [this]() {
            // Preview catalogs can expire while their pooled QML delegate and
            // a metadata-triggered rewrap timer still exist. The derived model
            // and its ImageFiles are already gone: do not call setModel(),
            // query the old source, or preserve its visual facades here.
            _model = nullptr;
            updateModelRoleCache();
            onModelAboutToBeReset();
            onModelReset();
        });
        connect(_model, &QAbstractItemModel::dataChanged,
                this, &MasonryLayout::onDataChanged);
        connect(_model, &QAbstractItemModel::modelAboutToBeReset,
                this, [this]() {
            const bool preserveReset =
                propertyModelRequestsViewStatePreservation(_model);
            _preserveDecodeQueueForCurrentRebuild = preserveReset;
            if (preserveReset) {
                preserveCurrentItemPositionForNextModelReset();
                preservePendingThumbnailRequestsForModelReset();
            }
            else {
                _preservedPendingThumbnailInfo.clear();
                _skipThumbnailBackfillUntilFlush = false;
            }
            onModelAboutToBeReset();
        });
        connect(_model, &QAbstractItemModel::modelReset,
                this, &MasonryLayout::onModelReset);
        connect(_model, &QAbstractItemModel::layoutAboutToBeChanged,
                this, [this]() {
            prepareForIncrementalModelChange();
        });
        connect(_model, &QAbstractItemModel::layoutChanged,
                this, [this]() { applyIncrementalModelChange(); });
        connect(_model, &QAbstractItemModel::rowsAboutToBeInserted,
                this, [this](const QModelIndex &parent, int first,
                             int last) {
            if (parent.isValid()) {
                return;
            }
            if (propertyModelRequestsViewStatePreservation(_model)) {
                // The metadata for a watcher-added row arrives after this
                // signal. Do not rebuild the old loading row from index zero;
                // request that new row directly when its dimensions arrive.
                _skipThumbnailBackfillUntilFlush = true;
            }
            prepareForIncrementalModelChange(first, last);
        });
        connect(_model, &QAbstractItemModel::rowsInserted,
                this, [this](const QModelIndex &parent) {
            if (!parent.isValid()) {
                applyIncrementalModelChange();
            }
        });
        connect(_model, &QAbstractItemModel::rowsAboutToBeRemoved,
                this, [this](const QModelIndex &parent) {
            if (parent.isValid()) {
                return;
            }
            prepareForIncrementalModelChange();
        });
        connect(_model, &QAbstractItemModel::rowsRemoved,
                this, [this](const QModelIndex &parent) {
            if (!parent.isValid()) {
                applyIncrementalModelChange();
            }
        });
        connect(_model, &QAbstractItemModel::rowsAboutToBeMoved,
                this, [this](const QModelIndex &sourceParent, int, int,
                             const QModelIndex &destinationParent, int) {
            if (!sourceParent.isValid() && !destinationParent.isValid()) {
                prepareForIncrementalModelChange();
            }
        });
        connect(_model, &QAbstractItemModel::rowsMoved,
                this, [this](const QModelIndex &sourceParent, int, int,
                             const QModelIndex &destinationParent, int) {
            if (!sourceParent.isValid() && !destinationParent.isValid()) {
                applyIncrementalModelChange();
            }
        });
    }

    onModelAboutToBeReset();
    onModelReset();
}

int MasonryLayout::currentIndex() const {
    return _currentIndex;
}

void MasonryLayout::updateCurrentImageIndex() {
    _currentImageIndex = 0;
    if (_sparseCatalogRows) {
        for (const int row : materializedModelRows()) {
            if (row >= _currentIndex) {
                break;
            }
            if (brickIsImage(row)) {
                ++_currentImageIndex;
            }
        }
    }
    else {
        for (int i = 0; i < _currentIndex && i < _bricks.size(); i++) {
            if (brickIsImage(i)) {
                ++_currentImageIndex;
            }
        }
    }
    emit currentImageIndexChanged();
}

void MasonryLayout::setCurrentIndex(int newCurrentIndex) {
    const int rowCount = _model ? _model->rowCount() : 0;
    newCurrentIndex = rowCount > 0
        ? qMin(qMax(0, newCurrentIndex), rowCount - 1)
        : -1;
    if (_currentIndex == newCurrentIndex) {
        return;
    }
    _currentIndex = newCurrentIndex;
    emit currentIndexChanged();

    updateCurrentImageIndex();

    if (_quickSearch && !_quickSearch->mask().isEmpty()) {
        _quickSearch->updateItemsText();
    }
}

int MasonryLayout::spacing() const {
    return _spacing;
}

void MasonryLayout::setSpacing(int newSpacing) {
    if (_spacing == newSpacing)
        return;
    _spacing = newSpacing;
    emit spacingChanged();
    requestRewrap();
}

QQuickItem *MasonryLayout::currentItem() const {
    return itemForIndex(_currentIndex);
}

QQuickItem *MasonryLayout::itemForIndex(int index) const {
    const MasonryBrick *brick = brickAt(index);
    return brick ? brick->item : nullptr;
}

int MasonryLayout::count() const {
    if (_model) {
        return _model->rowCount();
    }
    return 0;
}

MasonryLayoutQuickSearch *MasonryLayout::quickSearch() const {
    return _quickSearch;
}

bool MasonryLayout::needScroll() const {
    return _needScroll;
}

bool MasonryLayout::listView() const {
    return _listView;
}

void MasonryLayout::setListView(bool isListView) {
    if (_listView == isListView) {
        return;
    }
    _listView = isListView;
    if (_persistSettings) {
        QSettings set;
        set.setValue("listView", isListView);
    }

    for (int i = 0; i < _bricks.size(); i++) {
        if (brickIsFolder(i)) {
            if (!_listView) {
                _bricks[i].originalSize = GridView_Folder;
                _bricks[i].lineBreakAfter = false;
            }
            else {
                const bool folderView = _bricks[i].image
                    && _bricks[i].image->folderView();
                _bricks[i].originalSize = QSize(
                    0, folderView ? 0 : listRowHeight());
                _bricks[i].lineBreakAfter = true;
            }
        }
    }
    requestRewrap();

    emit listViewChanged();
}

int MasonryLayout::imageCount() const {
    return _imageCount;
}

int MasonryLayout::currentImageIndex() const {
    return _currentImageIndex;
}

void MasonryLayout::setCurrentImageIndex(int newCurrentImageIndex) {
    if (_currentImageIndex == newCurrentImageIndex) {
        return;
    }
    for (int i = 0, imageIndex = 0; i < _bricks.size(); i++) {
        if (brickIsImage(i)) {
            if (imageIndex == newCurrentImageIndex) {
                setCurrentIndex(i);
                break;
            }
            imageIndex++;
        }
    }
}

bool MasonryLayout::showTransparentGrid() const {
    return _showTransparentGrid;
}

void MasonryLayout::setShowTransparentGrid(bool newShowTransparentGrid) {
    if (_showTransparentGrid == newShowTransparentGrid) {
        return;
    }

    _showTransparentGrid = newShowTransparentGrid;

    if (_persistSettings) {
        QSettings set;
        set.setValue("showTransparentGrid", _showTransparentGrid);
    }

    emit showTransparentGridChanged();
}

bool MasonryLayout::animateResizing() const {
    return _animateResizing;
}

void MasonryLayout::setAnimateResizing(bool newAnimateResizing) {
    if (_animateResizing == newAnimateResizing) {
        return;
    }

    _animateResizing = newAnimateResizing;

    if (_persistSettings) {
        QSettings set;
        set.setValue("animateResizing", _animateResizing);
    }

    emit animateResizingChanged();
}




QVariantList MasonryLayout::currentImageExif() const {
    if (_currentIndex >= 0 && _currentIndex < _bricks.size()) {
        ImageFile *image = const_cast<MasonryLayout *>(this)
                               ->materializeImageForIndex(_currentIndex);
        return image ? image->exifList() : QVariantList();
    }
    return QVariantList();
}
