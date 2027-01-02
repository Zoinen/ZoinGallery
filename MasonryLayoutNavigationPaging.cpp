#include "MasonryLayout.h"
#include "FileListModel.h"
#include "GalleryPixelGrid.h"
#include "GalleryViewportMotion.h"
#include <ZoinGallery/PixelGrid.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace {

ImageFile *imageFileFromNavigationIndex(const QModelIndex &index) {
    return index.data(FileListModel::ImageFileRole).value<ImageFile *>();
}

QPointF viewportMotionCorrection(QQuickItem *viewport,
    const std::shared_ptr<GalleryViewportMotionState> &state) {
    if (!state || !state->active.load(std::memory_order_acquire)) return {};
    const auto *scope = qobject_cast<ZoinGallery::PixelGridScope *>(viewport);
    if (!scope) return {};
    return {0, state->contentY.load(std::memory_order_acquire)
        + scope->appliedMotionOffset().y()};
}

} // namespace

int MasonryLayout::indexAtViewport(qreal x, qreal y) const {
    if (_presentationMode == Columns) {
        const qreal left = _paddingLeft + _viewportPixelGridOffset.x();
        if (x < left || x >= left + columnViewportWidth())
            return -1;
    }
    if (_viewport) {
        QPointF point = _viewport->mapFromItem(this, QPointF(x, y));
        if (_presentationMode == Masonry)
            point += viewportMotionCorrection(_viewport, _viewportMotionState);
        return indexAt(point.x(), point.y());
    }
    return _presentationMode == Columns
        ? indexAt(x - _paddingLeft + _contentY, y)
        : indexAt(x - _paddingLeft, y + _contentY);
}

// Probe the destination without moving the camera or creating any facades.
// Return the first missing run only: collapsed groups may separate adjacent
// visible cells by many thousands of logical rows.
QPoint MasonryLayout::missingScrollRows(qreal offset) const {
    if (!_sparseCatalogRows || !_model || _entryIdRole < 0)
        return {-1, -1};
    offset = qBound<qreal>(0, offset, maximumContentOffset());
    const auto rows = _presentationMode == Columns
        ? indexesForHorizontalRange(offset, offset + columnViewportWidth())
        : indexesForVerticalRange(offset, offset + height());
    int first = -1;
    int last = -1;
    for (int row : rows) {
        if (first >= 0 && row != last + 1)
            break;
        if (!_model->index(row, 0).data(_entryIdRole).toString().isEmpty()) {
            if (first >= 0)
                break;
            continue;
        }
        if (first < 0)
            first = row;
        last = row;
    }
    return {first, last};
}

QVariantList MasonryLayout::indexesInViewportRect(qreal x, qreal y, qreal width, qreal height) const {
    QRectF viewportRect(x, y, width, height);
    viewportRect = viewportRect.normalized();
    if (_presentationMode == Columns) {
        viewportRect = viewportRect.intersected(QRectF(
            _paddingLeft + _viewportPixelGridOffset.x(), 0, columnViewportWidth(), this->height()));
        if (viewportRect.isEmpty())
            return {};
    }
    QRectF contentRect = _presentationMode == Columns
        ? QRectF(viewportRect.x() - _paddingLeft + _contentY,
                 viewportRect.y(), viewportRect.width(), viewportRect.height())
        : QRectF(viewportRect.x() - _paddingLeft,
                 viewportRect.y() + _contentY,
                 viewportRect.width(), viewportRect.height());
    if (_viewport) {
        contentRect = _viewport->mapRectFromItem(this, viewportRect);
        if (_presentationMode == Masonry)
            contentRect.translate(viewportMotionCorrection(_viewport, _viewportMotionState));
    }

    QVariantList result;
    const qreal margin = 1 / devicePixelRatio();
    const QList<int> candidates = _presentationMode == Columns
        ? indexesForHorizontalRange(contentRect.left() - margin, contentRect.right() + margin)
        : indexesForVerticalRange(contentRect.top() - margin, contentRect.bottom() + margin);
    for (const int index : candidates) {
        if (ZoinGallery::PixelGrid::snapDeviceRect(indexGeometry(index),
                                                  devicePixelRatio()).intersects(contentRect)) {
            result.append(index);
        }
    }
    return result;
}

QList<int> MasonryLayout::viewportMotionCandidates(const QRectF &contentRect) const {
    QList<int> result;
    if (_presentationMode != Masonry || contentRect.isEmpty()) return result;
    const auto candidates = indexesForVerticalRange(contentRect.top(), contentRect.bottom());
    for (const int index : candidates)
        if (indexGeometry(index).intersects(contentRect)) result.append(index);
    return result;
}

void MasonryLayout::prepareViewportMotionTarget(qreal targetY) {
    if (_presentationMode != Masonry || !_viewportMotionState
        || !_viewportMotionState->active.load(std::memory_order_acquire)) return;
    if (_viewportMotionState->page) {
        _viewportMotionState->targetY.store(targetY);
        scheduleNearbyPreparation();
        return;
    }
    const auto previous = delegateIndexesForCurrentViewport();
    const qreal previousTarget = _viewportMotionState->targetY.exchange(targetY);
    if (_viewportMotionState->edgeJump && previousTarget != targetY) {
        emit metadataDemandChanged();
        planViewportThumbnails(_overscanIndexSet);
        scheduleNearbyPreparation();
    }
    if (previous != delegateIndexesForCurrentViewport()) updateProperties(false);
}

QRectF MasonryLayout::indexGeometry(int index) const {
    if (index < 0 || index >= logicalBrickCount()) {
        return QRectF();
    }
    if (groupingActive() && _presentationMode == Masonry
        && !_sparseCatalogRows) {
        const int group = _groupIndex.groupForSourceIndex(index);
        if (group >= 0 && _groupIndex.isCollapsed(group)) {
            return QRectF();
        }
    }
    if (_presentationMode != Masonry || sparseMasonryLayout()) {
        return analyticFixedGeometry(index);
    }
    const MasonryBrick *brick = brickAt(index);
    if (!brick || !brick->normalizedSize.isValid() ||
        brick->normalizedSize.isEmpty()) {
        return QRectF();
    }
    if (_presentationMode != Masonry) {
        return brick->geometry();
    }
    if (brick->row == _bricks.constLast().row) {
        return brick->geometry().adjusted(0, 0, 0, _paddingBottom);
    }
    if (!brick->row) {
        return brick->geometry().adjusted(0, -_paddingTop, 0, 0);
    }
    return brick->geometry();
}

bool MasonryLayout::indexIntersectsViewport(int index) const {
    if (index < 0 || index >= logicalBrickCount() || height() <= 0) {
        return false;
    }
    const QRectF geometry = indexGeometry(index);
    if (geometry.width() <= 0 || geometry.height() <= 0) {
        return false;
    }
    // A cell merely touching a clipped edge has no painted area.
    return _presentationMode == Columns
        ? geometry.left() < _contentY + columnViewportWidth() - 1e-6
            && geometry.right() > _contentY + 1e-6
        : geometry.top() < _contentY + height() && geometry.bottom() > _contentY;
}

QRectF MasonryLayout::indexPreviewGeometry(int index) const {
    if (sparseMasonryLayout())
        return sparseMasonryCell(index).previewGeometry;
    if (_presentationMode != Masonry && index >= 0 && index < logicalBrickCount()) {
        MasonryBrick temporary;
        if (const MasonryBrick *source = brickAt(index)) {
            temporary.modelText = source->modelText;
            temporary.image = source->image;
        }
        applyAnalyticFixedGeometry(temporary, index);
        return temporary.previewGeometry;
    }
    const MasonryBrick *brick = brickAt(index);
    if (brick) {
        return brick->previewGeometry;
    }
    return QRectF();
}

QString MasonryLayout::indexImageIdUrl(int index) const {
    if (index >= 0 && index < logicalBrickCount()) {
        ImageFile *image = const_cast<MasonryLayout *>(this)
                               ->materializeImageForIndex(index);
        return image ? image->imageIdUrl() : QString();
    }
    return QString();
}

QString MasonryLayout::indexText(int index) const {
    if (index >= 0 && index < logicalBrickCount()) {
        const MasonryBrick *brick = brickAt(index);
        if (brick && !brick->modelText.isEmpty()) {
            return brick->modelText;
        }
        if (_sparseCatalogRows && _model && _entryNameRole >= 0) {
            const QString text = _model->index(index, 0)
                                     .data(_entryNameRole).toString();
            if (!text.isEmpty()) {
                return text;
            }
        }
        ImageFile *image = const_cast<MasonryLayout *>(this)
                               ->materializeImageForIndex(index);
        return image ? image->fileName() : QString();
    }
    return QString();
}

QString MasonryLayout::indexFullPath(int index) const {
    if (index >= 0 && index < logicalBrickCount()) {
        return QDir::toNativeSeparators(brickPath(index));
    }
    return QString();
}

QSize MasonryLayout::indexOriginalSize(int index) const {
    if (index >= 0 && index < logicalBrickCount()) {
        const MasonryBrick *brick = brickAt(index);
        if (thumbnailsEnabled() && brick && brick->modelKnownSize.isValid()) {
            return brick->modelKnownSize;
        }
        return brick ? brick->originalSize.toSize() : QSize();
    }
    return QSize();
}

QVariantMap MasonryLayout::indexExif(int index) const {
    if (index >= 0 && index < logicalBrickCount()) {
        ImageFile *image = const_cast<MasonryLayout *>(this)
                               ->materializeImageForIndex(index);
        return image ? image->info().exif : QVariantMap();
    }
    return QVariantMap();
}

int MasonryLayout::nextImageIndex(bool forward, bool moveToEnd) {
    int nextIndex = _currentIndex;
    if (groupingActive()) {
        for (int i = _currentIndex;;) {
            i = _groupIndex.nearestVisibleSourceIndex(i, forward);
            if (i < 0 || i >= logicalBrickCount()) {
                break;
            }
            if (brickIsImage(i)) {
                nextIndex = i;
                if (!moveToEnd) {
                    break;
                }
            }
        }
        return nextIndex;
    }
    for (int i = _currentIndex + (forward ? 1 : -1);
         i >= 0 && i < logicalBrickCount();
         i += (forward ? 1 : -1)) {
        if (brickIsImage(i)) {
            nextIndex = i;
            if (!moveToEnd) {
                break;
            }
        }
    }
    return nextIndex;
}

int MasonryLayout::neighborIndex(
    int index, NavigationDirection direction) const {
    return navigationTarget(index, direction, false)
        .value(QStringLiteral("targetIndex"), index).toInt();
}

int MasonryLayout::pageIndex(
    int index, NavigationDirection direction) const {
    return navigationTarget(index, direction, true)
        .value(QStringLiteral("targetIndex"), index).toInt();
}

int MasonryLayout::columnsNavigationIndex(
    int index, NavigationDirection direction, bool page,
    int lastIndex) const {
    if (!_groupRanges.isEmpty()) {
        const ZoinGallery::GalleryFixedLayoutPlan plan = fixedLayoutPlan();
        const int sectionIndex = plan.sectionIndexFor(index);
        if (sectionIndex >= 0) {
            const ZoinGallery::GalleryLayoutSection &section =
                plan.sections.at(sectionIndex);
            const int row = plan.rowFor(index);
            const int column = plan.columnFor(index);
            const bool backwards = direction == NavigateLeft;
            if (page) {
                const QRectF current = indexGeometry(index);
                const qreal currentCenter = current.center().x();
                const qreal target = currentCenter
                    + (direction == NavigateLeft || direction == NavigateUp
                           ? -1 : 1) * qMax<qreal>(1, width());
                const qreal reach = qMax<qreal>(
                    columnStride(), width() / 2);
                const QVector<int> candidates = plan.indexesIntersecting(
                    target - reach, target + reach);
                int best = index;
                qreal bestScore = std::numeric_limits<qreal>::max();
                for (const int candidate : candidates) {
                    if (candidate == index) {
                        continue;
                    }
                    const QRectF geometry = indexGeometry(candidate);
                    const qreal center = geometry.center().x();
                    if ((target < currentCenter && center >= currentCenter)
                        || (target > currentCenter
                            && center <= currentCenter)) {
                        continue;
                    }
                    const qreal score = qAbs(center - target)
                        + qAbs(geometry.center().y()
                               - current.center().y()) * 0.01;
                    if (score < bestScore) {
                        best = candidate;
                        bestScore = score;
                    }
                }
                if (best != index) {
                    return best;
                }
            }
            else {
                if (direction == NavigateUp || direction == NavigateDown) {
                    return qBound(0, index
                        + (direction == NavigateUp ? -1 : 1), lastIndex);
                }
                const int nextColumn = column + (backwards ? -1 : 1);
                if (nextColumn >= 0 && nextColumn < section.primaryCells) {
                    const int candidate = section.start
                        + nextColumn * plan.rowsPerColumn + row;
                    if (candidate < section.start + section.count) {
                        return candidate;
                    }
                }
                const int step = backwards ? -1 : 1;
                for (int nextSection = sectionIndex + step;
                     nextSection >= 0 && nextSection < plan.sections.size();
                     nextSection += step) {
                    const auto &adjacent = plan.sections.at(nextSection);
                    if (adjacent.count <= 0 || adjacent.primaryCells <= 0) {
                        continue;
                    }
                    const int edgeColumn = backwards
                        ? adjacent.primaryCells - 1 : 0;
                    const int rowCount = qMin(
                        plan.rowsPerColumn,
                        adjacent.count - edgeColumn * plan.rowsPerColumn);
                    const int candidate = adjacent.start
                        + edgeColumn * plan.rowsPerColumn
                        + qMin(row, qMax(0, rowCount - 1));
                    if (candidate >= adjacent.start
                        && candidate < adjacent.start + adjacent.count) {
                        return candidate;
                    }
                }
                return index;
            }
        }
    }
    const int rows = rowsPerColumn();
    if (page) {
        const bool backwards =
            direction == NavigateLeft || direction == NavigateUp;
        const int step = rows * effectiveColumnCount();
        return qBound(0, index + (backwards ? -step : step), lastIndex);
    }
    const int column = index / rows;
    switch (direction) {
    case NavigateLeft:
        return column > 0 ? index - rows : 0;
    case NavigateRight:
        return qMin(lastIndex, index + rows);
    case NavigateUp:
        return qMax(0, index - 1);
    case NavigateDown:
        return qMin(lastIndex, index + 1);
    }
    return index;
}

int MasonryLayout::masonryNavigationIndex(
    int index, NavigationDirection direction, int lastIndex) const {
    if (direction == NavigateLeft) {
        return qMax(0, index - 1);
    }
    if (direction == NavigateRight) {
        return qMin(lastIndex, index + 1);
    }
    const QRectF current = _bricks.at(index).geometry();
    if (!current.isValid() || current.isEmpty()) {
        return index;
    }
    const qreal probeY = direction == NavigateUp
        ? current.top() - 2 : current.bottom() + 2;
    const int adjacent = indexAt(current.center().x(), probeY);
    if (adjacent >= 0 && adjacent != index) {
        return adjacent;
    }
    if (groupingActive()) {
        const int visible = nearestVisibleIndex(
            index, direction == NavigateDown);
        if (visible >= 0) {
            return visible;
        }
    }
    return index;
}

int MasonryLayout::groupBoundaryIndex(
    int index, qreal anchorX, bool forward) const {
    if (!groupingActive() || _presentationMode != Masonry
        || index < 0 || index >= logicalBrickCount()) {
        return -1;
    }
    const int group = _groupIndex.groupForSourceIndex(index);
    if (group < 0 || group >= _groupSections.size()) {
        return -1;
    }
    const QRectF current = indexGeometry(index);
    if (!current.isValid() || current.isEmpty()) {
        return -1;
    }

    const GroupSection &section = _groupSections.at(group);
    const qreal headerBoundary = section.offset + groupHeaderHeight();
    const qreal sectionBoundary = section.offset + section.extent;
    const bool atBoundary = forward
        ? current.bottom() + 2 >= sectionBoundary - 0.01
        : current.top() - 2 <= headerBoundary + 0.01;
    if (!atBoundary) {
        return -1;
    }

    int targetGroup = group + (forward ? 1 : -1);
    while (targetGroup >= 0 && targetGroup < _groupIndex.groupCount()
           && _groupIndex.isCollapsed(targetGroup)) {
        targetGroup += forward ? 1 : -1;
    }

    int targetSource = -1;
    if (targetGroup >= 0 && targetGroup < _groupIndex.groupCount()) {
        const auto *descriptor = _groupIndex.descriptor(targetGroup);
        targetSource = forward
            ? descriptor->startIndex
            : descriptor->startIndex + descriptor->count - 1;
    }
    else if (!forward && group == 0) {
        const auto *first = _groupIndex.descriptor(0);
        targetSource = first ? first->startIndex - 1 : -1;
    }
    else if (forward && group == _groupIndex.groupCount() - 1) {
        const auto *last = _groupIndex.descriptor(group);
        targetSource = last ? last->startIndex + last->count : -1;
    }
    if (targetSource < 0 || targetSource >= logicalBrickCount()) {
        return -1;
    }

    const QRectF targetGeometry = indexGeometry(targetSource);
    if (!targetGeometry.isValid() || targetGeometry.isEmpty()) {
        return -1;
    }
    const qreal targetY = targetGeometry.center().y();
    const int target = indexAt(anchorX, targetY);
    if (target >= 0) {
        const int targetIndexGroup = _groupIndex.groupForSourceIndex(target);
        if (targetIndexGroup == targetGroup
            || (targetGroup < 0
                && targetIndexGroup < 0)) {
            return target;
        }
    }
    // A trailing partial row may not cover the preserved X coordinate. Keep
    // the move in the adjacent section rather than falling back to source
    // order, which would walk the remainder of the current group.
    return targetSource;
}

int MasonryLayout::fixedNavigationIndex(
    int index, NavigationDirection direction, bool page,
    int lastIndex) const {
    if (sparseMasonryLayout()) {
        if (!page)
            return sparseMasonryNeighbor(index, direction);
        const QRectF cell = indexGeometry(index);
        if (cell.isEmpty()) return index;
        const bool backwards = direction == NavigateLeft || direction == NavigateUp;
        const int target = sparseMasonryIndexNear(cell.center().x(),
            cell.center().y() + (backwards ? -height() : height()));
        return target >= 0 ? target : index;
    }
    const bool usesFixedGeometry = _presentationMode != Masonry;
    if ((usesFixedGeometry && !_groupRanges.isEmpty())
        || (_presentationMode == Icons && page)) {
        const ZoinGallery::GalleryFixedLayoutPlan plan = fixedLayoutPlan();
        if (page) {
            const QRectF current = indexGeometry(index);
            if (current.isValid() && !current.isEmpty()) {
                const bool backwards = direction == NavigateLeft
                    || direction == NavigateUp;
                const qreal currentCenter = current.center().y();
                const qreal target = qBound<qreal>(0, currentCenter
                    + (backwards ? -1 : 1) * qMax<qreal>(
                        1, height()), contentHeight());
                const qreal reach = qMax<qreal>(
                    effectiveTargetExtent(), height() / 2);
                const QVector<int> candidates = indexesForVerticalRange(
                    target - reach, target + reach);
                int best = index;
                qreal bestScore = std::numeric_limits<qreal>::max();
                for (const int candidate : candidates) {
                    if (candidate == index) {
                        continue;
                    }
                    const QRectF geometry = indexGeometry(candidate);
                    const qreal center = geometry.center().y();
                    if ((backwards && center >= currentCenter)
                        || (!backwards && center <= currentCenter)) {
                        continue;
                    }
                    const qreal score = qAbs(center - target)
                        + qAbs(geometry.center().x()
                               - current.center().x()) * 0.01;
                    if (score < bestScore) {
                        best = candidate;
                        bestScore = score;
                    }
                }
                if (best != index) {
                    return best;
                }
            }
            if (_presentationMode == Icons)
                return index;
        } else if (_presentationMode == Grid || _presentationMode == Icons) {
            const int sectionIndex = plan.sectionIndexFor(index);
            if (sectionIndex >= 0) {
                const auto &section = plan.sections.at(sectionIndex);
                const int row = plan.rowFor(index);
                const int column = plan.columnFor(index);
                const int columns = qMax(1, plan.columns);
                if (direction == NavigateLeft
                    || direction == NavigateRight) {
                    const int targetColumn = column
                        + (direction == NavigateLeft ? -1 : 1);
                    const int rowBegin = section.start + row * columns;
                    const int rowEnd = qMin(section.start + section.count,
                                            rowBegin + columns);
                    const int candidate = rowBegin + targetColumn;
                    return targetColumn >= 0 && candidate < rowEnd
                        ? candidate : index;
                }
                const int targetRow = row
                    + (direction == NavigateUp ? -1 : 1);
                if (targetRow >= 0 && targetRow < section.primaryCells) {
                    const int rowBegin = section.start + targetRow * columns;
                    const int rowEnd = qMin(section.start + section.count,
                                            rowBegin + columns);
                    const int candidate = rowBegin + qMin(column,
                                                          rowEnd - rowBegin - 1);
                    if (candidate >= rowBegin && candidate < rowEnd) {
                        return candidate;
                    }
                }
                const int step = direction == NavigateUp ? -1 : 1;
                for (int nextSection = sectionIndex + step;
                     nextSection >= 0
                         && nextSection < plan.sections.size();
                     nextSection += step) {
                    const auto &adjacent = plan.sections.at(nextSection);
                    if (adjacent.count <= 0 || adjacent.primaryCells <= 0) {
                        continue;
                    }
                    const int edgeRow = direction == NavigateUp
                        ? adjacent.primaryCells - 1 : 0;
                    const int rowBegin = adjacent.start + edgeRow * columns;
                    const int rowEnd = qMin(
                        adjacent.start + adjacent.count, rowBegin + columns);
                    const int candidate = rowBegin
                        + qMin(column, rowEnd - rowBegin - 1);
                    if (candidate >= rowBegin && candidate < rowEnd) {
                        return candidate;
                    }
                }
                return index;
            }
        }
    }
    const qreal extent = _presentationMode == Icons
        ? virtualGridRowHeight()
        : qMax<qreal>(1.0, effectiveTargetExtent());
    const int columns =
        (_presentationMode == Grid || _presentationMode == Icons)
        ? virtualGridColumnCount() : 1;
    const int viewportRows = qMax(
        1, static_cast<int>(std::floor(
               qMax<qreal>(1.0, height() - _paddingTop - _paddingBottom)
               / extent)));
    const int capacity = qMax(1, viewportRows * columns);
    if (page) {
        const bool backwards =
            direction == NavigateLeft || direction == NavigateUp;
        return qBound(
            0, index + (backwards ? -capacity : capacity), lastIndex);
    }
    if (_presentationMode == Details) {
        switch (direction) {
        case NavigateLeft: return qMax(0, index - capacity);
        case NavigateRight: return qMin(lastIndex, index + capacity);
        case NavigateUp: return qMax(0, index - 1);
        case NavigateDown: return qMin(lastIndex, index + 1);
        }
    }
    if (_presentationMode == Grid || _presentationMode == Icons) {
        switch (direction) {
        case NavigateLeft: return qMax(0, index - 1);
        case NavigateRight: return qMin(lastIndex, index + 1);
        case NavigateUp: return qMax(0, index - columns);
        case NavigateDown: return qMin(lastIndex, index + columns);
        }
    }
    return masonryNavigationIndex(index, direction, lastIndex);
}

QVariantMap MasonryLayout::navigationTarget(
    int index, NavigationDirection direction, bool page) const {
    if (_lightweightRewrapPending) {
        const_cast<MasonryLayout *>(this)->flushLightweightRewrap();
    }
    QVariantMap result{
        {QStringLiteral("targetIndex"), index},
        {QStringLiteral("windowTopIndex"), _windowTopIndex},
    };
    const int count = logicalBrickCount();
    if (count <= 0 || index < 0 || index >= count) {
        return result;
    }
    const int lastIndex = count - 1;
    const int target = _presentationMode == Columns
        ? columnsNavigationIndex(index, direction, page, lastIndex)
        : fixedNavigationIndex(index, direction, page, lastIndex);
    result[QStringLiteral("targetIndex")] =
        qBound(0, target, lastIndex);
    int visibleTarget = qBound(0, target, lastIndex);
    if (groupingActive()
        && _groupIndex.visibleOrdinalForSourceIndex(visibleTarget) < 0) {
        const bool forward = direction == NavigateRight
            || direction == NavigateDown;
        int candidate = _groupIndex.nearestVisibleSourceIndex(
            visibleTarget, forward);
        if (candidate < 0) {
            candidate = _groupIndex.nearestVisibleSourceIndex(
                visibleTarget, !forward);
        }
        if (candidate >= 0 && candidate <= lastIndex) {
            visibleTarget = candidate;
        }
    }
    result[QStringLiteral("targetIndex")] = visibleTarget;
    return result;
}


struct MasonryLayout::MasonryPageState {
    int currentIndex = -1;
    qreal anchorX = 0;
    qreal itemViewportY = 0;
    qreal planned = 0;
    qreal rowViewportY = 0;
    int pageDirection = 1;
    qreal distance = 1;
    qreal maximum = 0;
    bool hasViewportRow = false;
    int sourceBandIndex = -1;
    int targetBandIndex = -1;
    qreal sourceBandTop = 0;
    qreal targetBandTop = 0;
    qreal destination = 0;
    bool terminalClamp = false;
    bool atStart = false;
    bool atEnd = false;
    qreal lastProbeY = 0;
    int targetIndex = -1;
    bool hitStart = false;
    bool hitEnd = false;
};

QVariantMap MasonryLayout::initialMasonryPageResult(
    const MasonryPageState &state) const {
    return {
        {QStringLiteral("valid"), false},
        {QStringLiteral("layoutRevision"),
         QVariant::fromValue<qulonglong>(_layoutRevision)},
        {QStringLiteral("targetIndex"), state.currentIndex},
        {QStringLiteral("contentY"), state.planned},
        {QStringLiteral("rowViewportY"), state.rowViewportY},
        {QStringLiteral("sourceBandIndex"), -1},
        {QStringLiteral("targetBandIndex"), -1},
        {QStringLiteral("sourceBandTop"), 0.0},
        {QStringLiteral("targetBandTop"), 0.0},
        {QStringLiteral("hitEdge"), false},
        {QStringLiteral("terminalClamp"), false},
    };
}

QVariantMap MasonryLayout::sparseMasonryPagePlan(
    MasonryPageState state, QVariantMap result) const {
    state.destination = qBound<qreal>(
        0, state.planned + state.pageDirection * state.distance,
        state.maximum);
    const qreal retainedRowViewportY =
        std::isfinite(state.rowViewportY)
        ? state.rowViewportY
        : (std::isfinite(state.itemViewportY)
           ? state.itemViewportY
           : indexGeometry(state.currentIndex).top() - state.planned);
    state.atStart = state.destination <= 0.01;
    state.atEnd = state.destination >= state.maximum - 0.01;
    const qreal probeY = state.atStart && state.pageDirection < 0 ? 0
        : state.atEnd && state.pageDirection > 0 ? _contentHeight
        : state.destination + retainedRowViewportY;
    state.targetIndex = sparseMasonryIndexNear(state.anchorX, probeY);
    if (state.targetIndex < 0) return result;
    result[QStringLiteral("valid")] = true;
    result[QStringLiteral("targetIndex")] = state.targetIndex;
    result[QStringLiteral("contentY")] = state.destination;
    result[QStringLiteral("rowViewportY")] = retainedRowViewportY;
    result[QStringLiteral("hitEdge")] = state.atStart || state.atEnd;
    result[QStringLiteral("terminalClamp")] =
        state.atStart || state.atEnd;
    return result;
}

int MasonryLayout::sparseMasonryIndexInBand(
    const SparseMasonryBlock &block, const ZoinGallery::GalleryLayoutBand &band,
    qreal x) const {
    int best = -1;
    qreal distance = std::numeric_limits<qreal>::max();
    for (const int row : band.indexes) {
        const QRectF &geometry = block.layout.cells.at(row).geometry;
        if (geometry.left() <= x && x < geometry.right()) return block.first + row;
        const qreal candidate = qAbs(geometry.center().x() - x);
        if (candidate < distance) {
            distance = candidate;
            best = block.first + row;
        }
    }
    return best;
}

int MasonryLayout::sparseMasonryIndexNear(qreal x, qreal y) const {
    if (_sparseMasonryBlocks.isEmpty()) return -1;
    const auto end = _sparseMasonryBlocks.cend();
    auto block = std::lower_bound(_sparseMasonryBlocks.cbegin(), end, y,
        [](const SparseMasonryBlock &candidate, qreal value) {
            return candidate.bottom() <= value;
        });
    if (block == end) --block;
    const auto &bands = block->layout.bands;
    if (bands.isEmpty()) return -1;
    const auto band = std::lower_bound(bands.cbegin(), bands.cend(), y - block->top,
        [](const ZoinGallery::GalleryLayoutBand &candidate, qreal value) {
            return candidate.bottom <= value;
        });
    return sparseMasonryIndexInBand(*block, band == bands.cend() ? bands.last() : *band, x);
}

int MasonryLayout::sparseMasonryNeighbor(int index, NavigationDirection direction) const {
    const bool backwards = direction == NavigateLeft || direction == NavigateUp;
    if (direction == NavigateLeft || direction == NavigateRight)
        return qBound(0, index + (backwards ? -1 : 1), logicalBrickCount() - 1);

    const auto *block = sparseMasonryBlockForIndex(index);
    if (!block) return index;
    const auto &cell = block->layout.cells.at(index - block->first);
    const auto &bands = block->layout.bands;
    auto band = std::lower_bound(bands.cbegin(), bands.cend(), cell.row,
        [](const ZoinGallery::GalleryLayoutBand &candidate, int row) {
            return candidate.row < row;
        });
    if (band == bands.cend()) return index;
    const qreal anchorX = cell.geometry.center().x();
    if (backwards && band != bands.cbegin())
        return sparseMasonryIndexInBand(*block, *--band, anchorX);
    if (!backwards && ++band != bands.cend())
        return sparseMasonryIndexInBand(*block, *band, anchorX);

    const auto *begin = _sparseMasonryBlocks.constData();
    const auto *end = begin + _sparseMasonryBlocks.size();
    if (backwards && block != begin) {
        --block;
        if (!block->layout.bands.isEmpty())
            return sparseMasonryIndexInBand(*block, block->layout.bands.last(), anchorX);
    } else if (!backwards && ++block != end && !block->layout.bands.isEmpty()) {
        return sparseMasonryIndexInBand(*block, block->layout.bands.first(), anchorX);
    }
    return index;
}

int MasonryLayout::closestLayoutBand(
    qreal target, int first, int last, bool preferHigherOnTie) const {
    first = qMax(0, first);
    last = qMin(last, _layoutBands.size() - 1);
    if (first > last) {
        return -1;
    }
    const auto begin = _layoutBands.cbegin() + first;
    const auto end = _layoutBands.cbegin() + last + 1;
    const auto next = std::lower_bound(
        begin, end, target,
        [](const LayoutBand &band, qreal value) {
            return band.top < value;
        });
    if (next == begin) {
        return first;
    }
    if (next == end) {
        return last;
    }
    const int nextIndex =
        int(std::distance(_layoutBands.cbegin(), next));
    const int previousIndex = nextIndex - 1;
    const qreal previousDistance =
        qAbs(_layoutBands.at(previousIndex).top - target);
    const qreal nextDistance =
        qAbs(_layoutBands.at(nextIndex).top - target);
    if (qFuzzyCompare(previousDistance, nextDistance)) {
        return preferHigherOnTie ? nextIndex : previousIndex;
    }
    return previousDistance < nextDistance ? previousIndex : nextIndex;
}

bool MasonryLayout::prepareDenseMasonryPage(
    MasonryPageState *state) const {
    state->hasViewportRow = std::isfinite(state->rowViewportY);
    if (state->hasViewportRow) {
        state->sourceBandIndex = closestLayoutBand(
            state->planned + state->rowViewportY,
            0, _layoutBands.size() - 1);
    } else {
        const auto after = std::upper_bound(
            _layoutBands.cbegin(), _layoutBands.cend(), state->planned,
            [](qreal value, const LayoutBand &band) {
                return value < band.top;
            });
        state->sourceBandIndex = after == _layoutBands.cbegin()
            ? 0 : int(std::distance(_layoutBands.cbegin(), after)) - 1;
    }
    if (state->sourceBandIndex < 0) {
        return false;
    }
    state->sourceBandTop =
        _layoutBands.at(state->sourceBandIndex).top;
    if (!state->hasViewportRow) {
        state->rowViewportY = state->sourceBandTop - state->planned;
    }
    const int firstCandidate = state->pageDirection < 0
        ? 0 : state->sourceBandIndex + 1;
    const int lastCandidate = state->pageDirection < 0
        ? state->sourceBandIndex - 1 : _layoutBands.size() - 1;
    state->targetBandIndex = closestLayoutBand(
        state->sourceBandTop + state->pageDirection * state->distance,
        firstCandidate, lastCandidate, state->pageDirection < 0);
    state->destination =
        state->pageDirection < 0 ? 0 : state->maximum;
    state->targetBandTop = state->sourceBandTop;
    if (state->targetBandIndex >= 0) {
        state->targetBandTop =
            _layoutBands.at(state->targetBandIndex).top;
        state->destination =
            state->targetBandTop - state->rowViewportY;
    }
    state->terminalClamp = state->targetBandIndex < 0
        || state->destination < 0
        || state->destination > state->maximum;
    state->destination = qBound<qreal>(
        0, state->destination, state->maximum);
    state->atStart = state->destination <= 0.01;
    state->atEnd = state->destination >= state->maximum - 0.01;
    state->lastProbeY = qMax<qreal>(
        0, std::nextafter(
               _contentHeight,
               -std::numeric_limits<qreal>::infinity()));
    return true;
}

void MasonryLayout::resolveDenseMasonryPageTarget(
    MasonryPageState *state) const {
    const qreal probeY = qBound<qreal>(
        0, state->destination + state->itemViewportY,
        state->lastProbeY);
    state->targetIndex = indexAt(state->anchorX, probeY);
    if (state->targetIndex < 0 && !state->atStart && !state->atEnd) {
        const int probeBandIndex = closestLayoutBand(
            probeY, 0, _layoutBands.size() - 1);
        if (probeBandIndex >= 0) {
            qreal closestDistance = std::numeric_limits<qreal>::max();
            for (const int index :
                 _layoutBands.at(probeBandIndex).indexes) {
                const QRectF geometry = _bricks.at(index).geometry();
                const qreal horizontalDistance =
                    state->anchorX < geometry.left()
                    ? geometry.left() - state->anchorX
                    : state->anchorX > geometry.right()
                        ? state->anchorX - geometry.right() : 0;
                if (horizontalDistance < closestDistance) {
                    closestDistance = horizontalDistance;
                    state->targetIndex = index;
                }
            }
        }
    }
    if (state->targetIndex < 0) {
        state->targetIndex =
            state->pageDirection < 0 ? 0 : _bricks.size() - 1;
    }
    state->hitStart = state->targetIndex == 0;
    state->hitEnd = state->targetIndex >= _bricks.size() - 1;
    if (state->pageDirection < 0
        && state->targetIndex == state->currentIndex
        && state->atStart) {
        state->targetIndex = indexAt(
            state->anchorX, qMin<qreal>(state->lastProbeY, 1));
        state->hitStart = true;
        if (state->targetIndex == state->currentIndex
            || state->targetIndex < 0) {
            state->targetIndex = 0;
        }
    } else if (state->pageDirection > 0
               && state->targetIndex == state->currentIndex
               && state->atEnd) {
        state->targetIndex = indexAt(
            state->anchorX, state->lastProbeY);
        state->hitEnd = true;
        if (state->targetIndex < 0) {
            state->targetIndex = indexAt(
                state->anchorX,
                qMax<qreal>(
                    0, _contentHeight
                       - effectiveTargetExtent() * 0.5));
        }
        if (state->targetIndex == state->currentIndex
            || state->targetIndex < 0) {
            state->targetIndex = _bricks.size() - 1;
        }
    }
    state->targetIndex = qBound(
        0, state->targetIndex, _bricks.size() - 1);
    state->hitStart = state->hitStart || state->targetIndex == 0;
    state->hitEnd = state->hitEnd
        || state->targetIndex == _bricks.size() - 1;
}

QVariantMap MasonryLayout::commitDenseMasonryPage(
    const MasonryPageState &state, QVariantMap result) const {
    result[QStringLiteral("valid")] = true;
    result[QStringLiteral("targetIndex")] = state.targetIndex;
    result[QStringLiteral("contentY")] = state.destination;
    result[QStringLiteral("rowViewportY")] = state.rowViewportY;
    result[QStringLiteral("sourceBandIndex")] = state.sourceBandIndex;
    result[QStringLiteral("targetBandIndex")] = state.targetBandIndex;
    result[QStringLiteral("sourceBandTop")] = state.sourceBandTop;
    result[QStringLiteral("targetBandTop")] = state.targetBandTop;
    result[QStringLiteral("hitEdge")] =
        state.hitStart || state.hitEnd;
    result[QStringLiteral("terminalClamp")] = state.terminalClamp;
    return result;
}

QVariantMap MasonryLayout::denseMasonryPagePlan(
    MasonryPageState state, QVariantMap result) const {
    if (!prepareDenseMasonryPage(&state)) {
        return result;
    }
    resolveDenseMasonryPageTarget(&state);
    return commitDenseMasonryPage(state, std::move(result));
}

QVariantMap MasonryLayout::masonryPagePlan(
    int currentIndex, qreal anchorX, qreal itemViewportY,
    qreal plannedContentY, qreal rowViewportY, int direction,
    qreal preferredDistance) const {
    MasonryPageState state;
    state.currentIndex = currentIndex;
    state.anchorX = anchorX;
    state.itemViewportY = itemViewportY;
    state.rowViewportY = rowViewportY;
    state.pageDirection = direction < 0 ? -1 : 1;
    state.distance = qMax<qreal>(1, qAbs(preferredDistance));
    state.maximum = qMax<qreal>(0, _contentHeight - height());
    state.planned = qBound<qreal>(
        0, plannedContentY, state.maximum);
    QVariantMap result = initialMasonryPageResult(state);
    if (_presentationMode != Masonry || currentIndex < 0
        || currentIndex >= logicalBrickCount() || direction == 0) {
        return result;
    }
    if (sparseMasonryLayout()) {
        return sparseMasonryPagePlan(state, std::move(result));
    }
    if (_layoutBands.isEmpty() || _bricks.isEmpty()
        || currentIndex >= _bricks.size()) {
        return result;
    }
    return denseMasonryPagePlan(state, std::move(result));
}


int MasonryLayout::windowTopIndexForIndex(int index) const {
    const int count = logicalBrickCount();
    if (_presentationMode != Columns || count <= 0) {
        return 0;
    }
    index = qBound(0, index, count - 1);
    const int rows = rowsPerColumn();
    const int columnTop = qBound(0, (index / rows) * rows,
                                 maximumWindowTopIndex());
    return windowTopIndexForContentY(
        contentYForWindowTopIndex(columnTop));
}
