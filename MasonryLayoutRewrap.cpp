#include "MasonryLayout.h"

#include <ZoinGallery/MediaTimingTrace.h>
#include <ZoinGallery/PixelGrid.h>

#include <QElapsedTimer>
#include <QScopeGuard>

#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>
#include <utility>

struct MasonryLayout::RewrapTrace
{
    bool enabled = false;
    QElapsedTimer timer;
    qint64 extentCompletedNs = 0;
    qint64 layoutCompletedNs = 0;
    qint64 bandsCompletedNs = 0;
    qint64 viewportCompletedNs = 0;
    qint64 propertiesCompletedNs = 0;
};

struct MasonryLayout::ViewportAnchor
{
    int index = -1;
    qreal offset = 0;
};

void MasonryLayout::rewrap(bool animate)
{
    const bool outerRewrap = ++_rewrapDepth == 1;
    const auto finishRewrap = qScopeGuard([this, outerRewrap] {
        --_rewrapDepth;
        if (outerRewrap) emit rewrapFinished();
    });
    if (outerRewrap) emit rewrapAboutToBegin();
    _fixedLayoutPlanCached = false;
    RewrapTrace trace;
    trace.enabled = qEnvironmentVariableIsSet("F4_NAV_BENCHMARK_TRACE");
    if (trace.enabled) {
        trace.timer.start();
    }
    qreal currentIndexOffset = _currentIndexOffsetOverride;
    _currentIndexOffsetOverride = -1;
    if (currentIndexOffset == -1 && _currentIndex != -1
        && _currentIndex >= _visibleStart && _currentIndex <= _visibleEnd) {
        currentIndexOffset = _contentY - indexGeometry(_currentIndex).y();
    }

    if (_presentationMode != Masonry) {
        rewrapFixed(animate, &trace);
    } else if (groupingActive() && !_sparseCatalogRows) {
        rewrapGroupedMasonry(animate, currentIndexOffset);
    } else if (sparseMasonryLayout()) {
        rewrapSparseMasonry(animate, currentIndexOffset);
    } else {
        rewrapMasonry(animate, currentIndexOffset);
    }
}

MasonryLayout::ViewportAnchor MasonryLayout::fixedViewportAnchor(
    bool preserve) const
{
    ViewportAnchor anchor;
    if (!preserve) {
        return anchor;
    }
    anchor.index = _topItem;
    anchor.offset = _topItemOffset;
    // setContentY() records the intersecting (possibly clipped) leading row
    // and its phase while the old density is still active. Do not derive the
    // anchor again here: setDensity() has already installed the new density,
    // so doing so would reinterpret the old pixel offset in the new lattice.
    return anchor;
}

void MasonryLayout::updateFixedContentExtent(
    const ZoinGallery::GalleryFixedLayoutPlan &plan)
{
    if (groupingActive()) {
        rebuildGroupSections(plan);
        if (!_groupSections.isEmpty()) {
            const GroupSection &last = _groupSections.constLast();
            if (_presentationMode == Columns) {
                setContentHeight(last.offset + last.extent);
            }
            else if (_presentationMode == Details) {
                // Collapsed sections and sticky headings change the final
                // page. Reserve just enough space to reach its next row edge.
                const qreal bottom = last.offset + last.extent + _paddingBottom;
                const qreal minimum = bottom - height();
                const bool fitsRow = height() >= groupHeaderHeight()
                    - groupHeaderTopSpacing() + plan.extent;
                setContentHeight(minimum > 0 && fitsRow
                    ? height() + alignedDetailsOffset(minimum, 1) : bottom);
            }
            else {
                setContentHeight(last.offset + last.extent + _paddingBottom);
            }
        }
        else {
            setContentHeight(0);
        }
        if (_presentationMode == Columns) {
            _contentY = qBound<qreal>(0, _contentY, maximumContentOffset());
        }
        else {
            _contentY = qBound<qreal>(
                0, _contentY, qMax<qreal>(0, _contentHeight - height()));
        }
        return;
    }
    setContentHeight(plan.contentExtent);
    if (_presentationMode == Columns) {
        _contentY = qBound<qreal>(0, _contentY, maximumContentOffset());
    } else if (_presentationMode != Icons || _sparseCatalogRows) {
        _contentY = qBound<qreal>(
            0, _contentY, qMax<qreal>(0, _contentHeight - height()));
    }
}

void MasonryLayout::calcGroupedMasonryLayout(
    qreal canvasWidth, int targetHeight, int spacing, qreal paddingTop,
    CalcLayoutMode mode) {
    _masonryGroupHeaders.clear();
    const qreal dpr = qMax<qreal>(0.01, devicePixelRatio());
    const qreal headerHeight = std::ceil(_groupHeaderHeight * dpr - 0.000001)
        / dpr;
    qreal nextTop = paddingTop;
    int nextBand = 0;

    auto layoutSpan = [&](int start, int end) {
        if (end <= start) {
            return;
        }
        QList<MasonryBrick> span;
        span.reserve(end - start);
        for (int index = start; index < end; ++index) {
            span.append(_bricks.at(index));
        }
        calcLayout(span, qRound(canvasWidth), targetHeight, spacing,
                   !_listView, nextTop, mode);
        int largestRow = -1;
        qreal bottom = nextTop;
        for (int offset = 0; offset < span.size(); ++offset) {
            MasonryBrick &brick = span[offset];
            brick.row += nextBand;
            largestRow = qMax(largestRow, brick.row - nextBand);
            bottom = qMax(bottom, brick.geometry().bottom());
            _bricks[start + offset] = std::move(brick);
        }
        nextTop = bottom;
        nextBand += largestRow + 1;
    };

    int cursor = 0;
    for (const auto &group : _groupRanges) {
        const int start = qBound(0, group.start, _bricks.size());
        const int end = qBound(start, group.start + group.count,
                               _bricks.size());
        if (end <= cursor) {
            continue;
        }
        layoutSpan(cursor, qMax(cursor, start));
        const int effectiveStart = qMax(cursor, start);
        nextTop = std::ceil(nextTop * dpr - 0.000001) / dpr;
        _masonryGroupHeaders.append({
            .key = group.key,
            .title = group.title,
            .geometry = QRectF(0, nextTop, canvasWidth, headerHeight),
        });
        nextTop += headerHeight;
        layoutSpan(effectiveStart, end);
        cursor = end;
    }
    layoutSpan(cursor, _bricks.size());
}

void MasonryLayout::restoreFixedViewportAnchor(const ViewportAnchor &anchor)
{
    if (anchor.index < 0 || anchor.index >= logicalBrickCount()) {
        return;
    }
    const QRectF geometry = indexGeometry(anchor.index);
    if (!geometry.isValid() || geometry.isEmpty()) {
        return;
    }
    const qreal position = _presentationMode == Columns
        ? geometry.left() : geometry.top();
    _contentY = qBound<qreal>(0, position - anchor.offset,
                              maximumContentOffset());
    _topItem = anchor.index;
    _topItemOffset = position - _contentY;
}

void MasonryLayout::commitFixedViewport(
    qreal oldContentY, bool animate, RewrapTrace *trace)
{
    applyPreparedResetViewport();
    if (_presentationMode == Columns) {
        updateWindowTopFromContentY();
    }
    positionViewport();
    trace->viewportCompletedNs = trace->enabled
        ? trace->timer.nsecsElapsed() : 0;
    if (!_deferDelegateWindowCommit) {
        updateProperties(animate);
    }
    trace->propertiesCompletedNs = trace->enabled
        ? trace->timer.nsecsElapsed() : 0;
    updateNeedScroll();
    if (!_deferDelegateWindowCommit
        && !qFuzzyCompare(oldContentY, _contentY)) {
        emit contentYChanged();
    }
}

void MasonryLayout::traceFixedRewrap(const RewrapTrace &trace) const
{
    if (!trace.enabled) {
        return;
    }
    const qint64 completedNs = trace.timer.nsecsElapsed();
    qInfo().nospace()
        << "F4_NAV_BENCHMARK_TRACE masonry.rewrap rows="
        << logicalBrickCount() << " mode="
        << static_cast<int>(_presentationMode)
        << " extentNs=" << trace.extentCompletedNs
        << " layoutNs="
        << (trace.layoutCompletedNs - trace.extentCompletedNs)
        << " bandsNs="
        << (trace.bandsCompletedNs - trace.layoutCompletedNs)
        << " viewportNs="
        << (trace.viewportCompletedNs - trace.bandsCompletedNs)
        << " propertiesNs="
        << (trace.propertiesCompletedNs - trace.viewportCompletedNs)
        << " totalNs=" << completedNs;
    ZoinGallery::MediaTimingTrace::event(
        QStringLiteral("qt.gallery.masonry.rewrap"), {
            {QStringLiteral("rows"), logicalBrickCount()},
            {QStringLiteral("mode"), static_cast<int>(_presentationMode)},
            {QStringLiteral("extentNs"), trace.extentCompletedNs},
            {QStringLiteral("layoutNs"),
             trace.layoutCompletedNs - trace.extentCompletedNs},
            {QStringLiteral("bandsNs"),
             trace.bandsCompletedNs - trace.layoutCompletedNs},
            {QStringLiteral("viewportNs"),
             trace.viewportCompletedNs - trace.bandsCompletedNs},
            {QStringLiteral("propertiesNs"),
             trace.propertiesCompletedNs - trace.viewportCompletedNs},
            {QStringLiteral("durationNs"), completedNs},
        });
}

void MasonryLayout::rewrapFixed(bool animate, RewrapTrace *trace)
{
    const qreal oldContentY = _contentY;
    const bool preserve = std::exchange(
        _preserveViewportAnchorForNextRewrap, false);
    const ViewportAnchor anchor = fixedViewportAnchor(preserve);
    prepareIconCaptionMetrics();
    const ZoinGallery::GalleryFixedLayoutPlan plan = fixedLayoutPlan();
    updateFixedContentExtent(plan);
    trace->extentCompletedNs = trace->enabled
        ? trace->timer.nsecsElapsed() : 0;

    calcFixedLayout();
    trace->layoutCompletedNs = trace->enabled
        ? trace->timer.nsecsElapsed() : 0;
    rebuildLayoutBands();
    if (groupingActive()) {
        emit groupHeadersChanged();
    }
    trace->bandsCompletedNs = trace->enabled
        ? trace->timer.nsecsElapsed() : 0;
    restoreFixedViewportAnchor(anchor);
    commitFixedViewport(oldContentY, animate, trace);
    traceFixedRewrap(*trace);
}

void MasonryLayout::rebuildSparseMasonryGeometry() {
    constexpr int blockSize = 256;
    const int count = logicalBrickCount();
    auto request = layoutRequest();
    request.insets = {.left = _paddingLeft, .right = _paddingRight};
    request.lastRowMatchesPrevious = !_listView;
    const auto geometryKey = [](const ZoinGallery::GalleryLayoutRequest &plan) {
        return std::tuple(plan.viewportSize.width(), plan.insets.left,
                          plan.insets.right, plan.density, plan.spacing,
                          plan.cellHorizontalPadding, plan.cellVerticalPadding,
                          plan.devicePixelRatio, plan.lastRowMatchesPrevious);
    };
    const bool useThumbnails = thumbnailsEnabled();
    const bool reuse = useThumbnails == _sparseMasonryThumbnailsEnabled
        && geometryKey(request) == geometryKey(_sparseMasonryRequest);

    QVector<SparseMasonryBlock> blocks;
    QHash<int, ZoinGallery::GalleryLayoutResult> placeholders;
    std::optional<QList<int>> materialized;
    auto previous = _sparseMasonryBlocks.cbegin();
    const auto previousEnd = _sparseMasonryBlocks.cend();
    const ZoinGallery::GridMetrics grid(request.devicePixelRatio);
    qreal top = grid.snap(_paddingTop);
    int rowBase = 0;

    const auto layoutBlock = [&](int first, int length, bool cachedStart,
                                 ZoinGallery::JustifiedMasonryStrategy::Chunk chunk) {
        const ZoinGallery::GalleryLayoutEntry placeholder{.originalSize = GridView_Folder};
        QVector<ZoinGallery::GalleryLayoutEntry> entries;
        const auto addSize = [&](int row) {
            const QSize size = _model->index(row, 0).data(_knownImageSizeRole).toSize();
            if (size.isEmpty()) return;
            if (entries.isEmpty()) entries.fill(placeholder, length);
            entries[row - first].originalSize = size;
        };
        if (useThumbnails && _knownImageSizeRole >= 0) {
            if (cachedStart) {
                for (int row = first; row < first + length; ++row)
                    addSize(row);
            } else {
                if (!materialized) materialized = materializedModelRows();
                auto row = std::lower_bound(materialized->cbegin(), materialized->cend(), first);
                for (; row != materialized->cend() && *row < first + length; ++row)
                    addSize(*row);
            }
        }
        if (!entries.isEmpty())
            return ZoinGallery::JustifiedMasonryStrategy::layoutChunk(request, entries, chunk);

        if (chunk.hasFollowingEntries) {
            auto found = placeholders.constFind(length);
            if (found != placeholders.cend()) return found.value();
        }
        entries.fill(placeholder, length);
        auto layout = ZoinGallery::JustifiedMasonryStrategy::layoutChunk(request, entries, chunk);
        if (chunk.hasFollowingEntries) placeholders.insert(length, layout);
        return layout;
    };

    // Blocks end at visual row boundaries, independently of catalog pages.
    // Unread blocks share placeholder geometry without materializing model rows.
    const auto appendRange = [&](int first, int end) {
        qreal previousRowHeight = -1;
        while (first < end) {
            while (previous != previousEnd && previous->first < first)
                ++previous;
            const bool cachedStart = reuse && previous != previousEnd && previous->first == first;
            const bool reusable = cachedStart && !previous->dirty && previous->end() <= end
                && previous->endsRange == (previous->end() == end)
                && (!previous->endsRange || previous->previousRowHeight == previousRowHeight);
            ZoinGallery::GalleryLayoutResult layout;
            if (reusable) {
                layout = previous->layout;
            } else {
                const int remaining = end - first;
                int length = qMin(blockSize + 1, remaining);
                do {
                    layout = layoutBlock(first, length, cachedStart, {
                        .hasFollowingEntries = length < remaining,
                        .previousRowHeight = previousRowHeight,
                    });
                    // A very wide viewport can fit the whole candidate in one row.
                    length += qMin(length, remaining - length);
                } while (layout.cells.isEmpty());
            }
            const int next = first + int(layout.cells.size());
            blocks.append({first, rowBase, top, std::move(layout), previousRowHeight, next == end});
            if (!blocks.last().layout.bands.isEmpty())
                rowBase += blocks.last().layout.bands.last().row + 1;
            previousRowHeight = blocks.last().layout.lastMasonryRowHeight;
            top = blocks.last().bottom();
            first = next;
        }
    };

    _masonryGroupHeaders.clear();
    _groupSections.clear();
    QVector<qreal> offsets;
    QVector<qreal> extents;
    int first = 0;
    const qreal headerHeight = grid.snap(groupHeaderHeight());
    const qreal canvasWidth = qMax<qreal>(0, width() - _paddingLeft - _paddingRight);
    if (groupingActive()) {
        const int groupCount = _groupIndex.groupCount();
        for (int group = 0; group < groupCount; ++group) {
            const auto *descriptor = _groupIndex.descriptor(group);
            appendRange(first, descriptor->startIndex);
            const qreal offset = top;
            _masonryGroupHeaders.append({
                descriptor->key, descriptor->title, QRectF(0, top, canvasWidth, headerHeight),
            });
            top += headerHeight;
            first = descriptor->startIndex + descriptor->count;
            if (!_groupIndex.isCollapsed(group))
                appendRange(descriptor->startIndex, first);
            _groupSections.append({.offset = offset, .extent = top - offset});
            offsets.append(offset);
            extents.append(top - offset);
        }
    } else {
        for (const auto &group : _groupRanges) {
            const int start = qBound(first, group.start, count);
            const int end = qBound(start, group.start + group.count, count);
            if (start == end) continue;
            appendRange(first, start);
            _masonryGroupHeaders.append({
                group.key, group.title, QRectF(0, top, canvasWidth, headerHeight),
            });
            top += headerHeight;
            appendRange(start, end);
            first = end;
        }
    }
    appendRange(first, count);
    _sparseMasonryBlocks = std::move(blocks);
    _sparseMasonryRequest = std::move(request);
    _sparseMasonryThumbnailsEnabled = useThumbnails;
    _groupIndex.setSectionGeometry(offsets, extents, headerHeight);
    setContentHeight(top + _paddingBottom);
    if (groupingActive())
        emit groupHeadersChanged();
}

void MasonryLayout::rewrapSparseMasonry(bool animate,
                                       qreal currentIndexOffset)
{
    const qreal oldContentY = _contentY;
    const int count = logicalBrickCount();
    rebuildSparseMasonryGeometry();
    _contentY = qBound<qreal>(
        0, _contentY, qMax<qreal>(0, _contentHeight - height()));
    rebuildLayoutBands();
    if (applyPreparedResetViewport()) {
        positionViewport();
    } else {
        qreal nextContentY = _contentY;
        if (currentIndexOffset != -1 && _currentIndex >= 0
            && _currentIndex < count) {
            nextContentY = qBound<qreal>(
                0, indexGeometry(_currentIndex).top() + currentIndexOffset,
                qMax<qreal>(0, _contentHeight - height()));
        } else if (oldContentY > 0 && _topItem >= 0 && _topItem < count) {
            // At the leading edge preserve the viewport origin. A sparse
            // row can have padding that the previous dense anchor excluded.
            nextContentY = qBound<qreal>(
                0, indexGeometry(_topItem).top() - _topItemOffset,
                qMax<qreal>(0, _contentHeight - height()));
        }
        if (!qFuzzyCompare(nextContentY + 1, _contentY + 1)) {
            setContentYInternal(nextContentY);
        }
        positionViewport();
    }
    if (!_deferDelegateWindowCommit) {
        updateProperties(animate);
    }
    updateNeedScroll();
    if (!_deferDelegateWindowCommit
        && !qFuzzyCompare(oldContentY + 1, _contentY + 1)) {
        emit contentYChanged();
    }
}

void MasonryLayout::rewrapMasonry(bool animate, qreal currentIndexOffset)
{
    if (groupingActive() && !_containedPreview) {
        rewrapGroupedMasonry(animate, currentIndexOffset);
        return;
    }
    if (_groupRanges.isEmpty()) {
        _masonryGroupHeaders.clear();
        calcLayout(_bricks, width() - _paddingLeft - _paddingRight,
                   _targetHeight, _spacing, !_listView, _paddingTop,
                   layoutMode());
    } else {
        calcGroupedMasonryLayout(
            width() - _paddingLeft - _paddingRight, _targetHeight,
            _spacing, _paddingTop, layoutMode());
    }
    if (_containedPreview) {
        const qreal dpr = devicePixelRatio();
        const int columns = width() < 80 ? 1 : width() < 150 ? 2 : width() < 300 ? 3 : 4;
        const int gap = qMax(1, qRound(_spacing * dpr));
        const int canvasWidth = qMax(0, qRound(width() * dpr));
        const int canvasHeight = qMax(0, qRound(height() * dpr));
        for (int i = 0; i < _bricks.size(); ++i) {
            auto &brick = _bricks[i];
            if (i >= columns * columns) { brick.normalizedSize = {}; continue; }
            const int column = i % columns, row = i / columns;
            const auto edge = [gap, columns](int extent, int cell) {
                return gap + qRound(qreal(extent - gap) * cell / columns);
            };
            const int left = edge(canvasWidth, column), top = edge(canvasHeight, row);
            const int right = edge(canvasWidth, column + 1) - gap;
            const int bottom = edge(canvasHeight, row + 1) - gap;
            const QSizeF original = brick.originalSize.isEmpty() ? QSizeF(1, 1) : brick.originalSize;
            const QSizeF fit = original.scaled(QSizeF(qMax(0, right - left), qMax(0, bottom - top)), Qt::KeepAspectRatio);
            const int w = qRound(fit.width()), h = qRound(fit.height());
            brick.x = (left + (right - left - w) / 2) / dpr;
            brick.y = (top + (bottom - top - h) / 2) / dpr;
            brick.normalizedSize = QSizeF(w / dpr, h / dpr);
            brick.row = row;
            brick.column = column;
        }
    }
    for (MasonryBrick &brick : _bricks) {
        const QRectF geometry = brick.geometry();
        if (_containedPreview)
            brick.previewGeometry = geometry;
        else if (!geometry.isValid() || geometry.isEmpty())
            brick.previewGeometry = {};
    }
    rebuildLayoutBands();
    if (_containedPreview) {
        setContentHeight(height());
        _contentY = 0;
    } else if (_bricks.isEmpty()) {
        setContentHeight(0);
    } else {
        setContentHeight(static_cast<int>(
            _bricks.last().y + _bricks.last().normalizedSize.height()
            + _paddingBottom));
    }

    const qreal oldContentY = _contentY;
    if (applyPreparedResetViewport()) {
        positionViewport();
        if (!_deferDelegateWindowCommit) {
            updateProperties(animate);
            if (!qFuzzyCompare(oldContentY + 1, _contentY + 1)) {
                emit contentYChanged();
            }
        }
        return;
    }
    qreal nextContentY = _contentY;
    const qreal maximumOffset = qMax<qreal>(
        0, contentHeight() - height());
    if (currentIndexOffset != -1) {
        nextContentY = qBound<qreal>(
            0, indexGeometry(_currentIndex).y() + currentIndexOffset,
            maximumOffset);
    } else if (_topItem < _bricks.size()) {
        // The saved anchor uses indexGeometry(), whose first row includes
        // the top padding. Restoring from the raw brick Y adds that padding
        // once per inserted row and walks a stationary viewport downward.
        nextContentY = qBound<qreal>(
            0, indexGeometry(_topItem).y() - _topItemOffset,
            maximumOffset);
    }
    if (nextContentY != _contentY) {
        if (ZoinGallery::MediaTimingTrace::enabled()) {
            ZoinGallery::MediaTimingTrace::event(QStringLiteral("qt.gallery.viewport.rewrap"), {
                {QStringLiteral("fix"), QStringLiteral("[FIX:parent-reentry]")},
                {QStringLiteral("currentIndex"), _currentIndex},
                {QStringLiteral("currentIndexOffset"), currentIndexOffset},
                {QStringLiteral("topItem"), _topItem},
                {QStringLiteral("topItemOffset"), _topItemOffset},
                {QStringLiteral("previous"), _contentY},
                {QStringLiteral("next"), nextContentY},
                {QStringLiteral("count"), _bricks.size()},
                {QStringLiteral("firstPath"), brickPath(0)},
            });
        }
        setContentYInternal(nextContentY);
    } else if (!_deferDelegateWindowCommit) {
        updateProperties(animate);
    }
}

void MasonryLayout::rewrapGroupedMasonry(
    bool animate, qreal currentIndexOffset)
{
    const qreal oldContentY = _contentY;
    const int count = logicalBrickCount();
    if (count <= 0 || _groupIndex.groupCount() == 0) {
        _groupSections.clear();
        _groupIndex.setSectionGeometry({}, {}, 0);
        setContentHeight(0);
        rebuildLayoutBands();
        if (!_deferDelegateWindowCommit) {
            updateProperties(animate);
        }
        return;
    }

    const int canvasWidth = qMax(0, static_cast<int>(
        width() - _paddingLeft - _paddingRight));
    const int targetHeight = qMax(1, static_cast<int>(_targetHeight));
    const int spacing = qMax(0, static_cast<int>(_spacing));
    const bool matchTrailingRow = !_listView;
    const CalcLayoutMode mode = layoutMode();
    int globalRowBase = 0;
    auto layoutRange = [&](int first, int rangeCount, qreal origin,
                           qreal header, qreal padding) -> qreal {
        QList<MasonryBrick> local;
        local.reserve(rangeCount);
        for (int i = 0; i < rangeCount; ++i) {
            local.append(_bricks.at(first + i));
        }
        calcLayout(local, canvasWidth, targetHeight, spacing,
                   matchTrailingRow, padding, mode);
        qreal extent = padding;
        int localRows = 0;
        for (int i = 0; i < local.size(); ++i) {
            const MasonryBrick &source = local.at(i);
            MasonryBrick &target = _bricks[first + i];
            target.x = source.x;
            target.y = origin + header + source.y;
            target.normalizedSize = source.normalizedSize;
            target.row = globalRowBase + qMax(0, source.row);
            target.column = source.column;
            target.temporaryLineBreakAfter = false;
            target.previewGeometry = source.previewGeometry.translated(0, origin + header);
            extent = qMax(extent,
                          source.y + source.normalizedSize.height());
            localRows = qMax(localRows, source.row + 1);
        }
        globalRowBase += localRows;
        return extent;
    };

    const int groupCount = _groupIndex.groupCount();
    _groupSections.resize(groupCount);
    QVector<qreal> offsets;
    QVector<qreal> extents;
    offsets.reserve(groupCount);
    extents.reserve(groupCount);

    const int prefixCount = _groupIndex.descriptor(0)->startIndex;
    qreal cursor = _paddingTop;
    if (prefixCount > 0) {
        cursor = layoutRange(0, qMin(prefixCount, count), 0, 0,
                             _paddingTop);
    }

    const qreal headerExtent = groupHeaderHeight();
    for (int group = 0; group < groupCount; ++group) {
        const auto *descriptor = _groupIndex.descriptor(group);
        GroupSection &section = _groupSections[group];
        section.offset = cursor;
        section.columns = 1;
        section.rowsPerColumn = 1;
        offsets.append(cursor);
        if (_groupIndex.isCollapsed(group)) {
            // Keep the group's cached file geometry intact. The visibility
            // index and indexGeometry() hide it without walking every file;
            // this is important when one large group is collapsed.
            section.extent = headerExtent;
        }
        else {
            const qreal localExtent = layoutRange(
                descriptor->startIndex, descriptor->count, cursor,
                headerExtent, 0);
            section.extent = headerExtent + localExtent;
        }
        extents.append(section.extent);
        cursor += section.extent;
    }

    const int trailingStart = groupCount > 0
        ? _groupIndex.descriptor(groupCount - 1)->startIndex
          + _groupIndex.descriptor(groupCount - 1)->count : prefixCount;
    if (trailingStart < count) {
        cursor += layoutRange(trailingStart, count - trailingStart,
                              cursor, 0, 0);
    }
    _groupIndex.setSectionGeometry(offsets, extents, headerExtent);
    setContentHeight(cursor + _paddingBottom);
    _contentY = qBound<qreal>(
        0, _contentY, qMax<qreal>(0, _contentHeight - height()));
    rebuildLayoutBands();
    emit groupHeadersChanged();

    if (applyPreparedResetViewport()) {
        positionViewport();
    }
    else {
        qreal nextContentY = _contentY;
        if (currentIndexOffset != -1 && _currentIndex >= 0
            && _currentIndex < count) {
            nextContentY = qBound<qreal>(
                0, indexGeometry(_currentIndex).top() + currentIndexOffset,
                qMax<qreal>(0, _contentHeight - height()));
        }
        else if (_topItem >= 0 && _topItem < count) {
            nextContentY = qBound<qreal>(
                0, indexGeometry(_topItem).top() - _topItemOffset,
                qMax<qreal>(0, _contentHeight - height()));
        }
        if (!qFuzzyCompare(nextContentY + 1, _contentY + 1)) {
            setContentYInternal(nextContentY);
        }
        positionViewport();
    }
    if (!_deferDelegateWindowCommit) {
        updateProperties(animate);
    }
    updateNeedScroll();
    if (!_deferDelegateWindowCommit
        && !qFuzzyCompare(oldContentY + 1, _contentY + 1)) {
        emit contentYChanged();
    }
}
