#include "MasonryLayout.h"
#include "GalleryIconTextMeasurer.h"
#include "GalleryPixelGrid.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

namespace {

ZoinGallery::GalleryPresentationMode enginePresentationMode(
    MasonryLayout::PresentationMode mode) {
    using EngineMode = ZoinGallery::GalleryPresentationMode;
    switch (mode) {
    case MasonryLayout::Masonry: return EngineMode::Masonry;
    case MasonryLayout::Columns: return EngineMode::Columns;
    case MasonryLayout::Details: return EngineMode::Details;
    case MasonryLayout::Grid: return EngineMode::Grid;
    case MasonryLayout::Icons: return EngineMode::Icons;
    }
    return EngineMode::Masonry;
}

} // namespace

qreal MasonryLayout::effectiveTargetExtent() const {
    if (_presentationMode == Details || _presentationMode == Columns)
        return qMax<qreal>(_density,
            ZoinGallery::GalleryIconTextMeasurer(_iconLabelFont).lineHeight() + 6);
    return qMax<qreal>(1.0, _density);
}

ZoinGallery::GalleryLayoutRequest MasonryLayout::layoutRequest() const {
    ZoinGallery::GalleryLayoutRequest request;
    request.mode = enginePresentationMode(_presentationMode);
    request.viewportSize = QSizeF(width(), height());
    request.insets = {
        .left = _paddingLeft,
        .right = _paddingRight,
        .top = _paddingTop,
        .bottom = _paddingBottom,
    };
    request.density = effectiveTargetExtent();
    request.spacing = _spacing;
    request.cellHorizontalPadding = _cellHorizontalPadding;
    request.cellVerticalPadding = _cellVerticalPadding;
    request.cellCaptionSpacing = _cellCaptionSpacing;
    if (_presentationMode == Grid) {
        request.gridLabelLineHeight =
            ZoinGallery::GalleryIconTextMeasurer(_iconLabelFont).lineHeight();
    }
    if (_presentationMode == Icons) {
        request.iconLabelLineHeight =
            ZoinGallery::GalleryIconTextMeasurer(_iconLabelFont).lineHeight();
        request.iconCaptionLineCounts = _iconCaptionLineCounts;
    }
    request.columnCount = _columnCount;
    request.devicePixelRatio = devicePixelRatio();
    request.groupHeaderHeight = _groupHeaderHeight;
    request.groups = _groupRanges;
    if (_presentationMode == Icons && groupingActive()) {
        request.groupHeaderHeight = groupHeaderHeight();
        request.groups.clear();
        for (int group = 0; group < _groupIndex.groupCount(); ++group) {
            const auto *descriptor = _groupIndex.descriptor(group);
            request.groups.append({descriptor->startIndex, descriptor->count,
                                   descriptor->key, descriptor->title});
        }
    }
    if (_presentationMode == Icons) {
        request.iconRowHeight = virtualGridRowHeight();
    }
    return request;
}

ZoinGallery::GalleryFixedLayoutPlan MasonryLayout::fixedLayoutPlan() const {
    if (_fixedLayoutPlanCached) {
        return _cachedFixedLayoutPlan;
    }
    ZoinGallery::GalleryLayoutRequest request = layoutRequest();
    _cachedFixedLayoutPlan = ZoinGallery::GalleryLayoutEngine::fixedPlan(
        request, logicalBrickCount());
    _fixedLayoutPlanCached = true;
    return _cachedFixedLayoutPlan;
}

int MasonryLayout::effectiveColumnCount() const {
    return fixedLayoutPlan().columns;
}

int MasonryLayout::rowsPerColumn() const {
    return fixedLayoutPlan().rowsPerColumn;
}

qreal MasonryLayout::columnStride() const {
    return fixedLayoutPlan().cellWidth;
}

qreal MasonryLayout::columnViewportWidth() const {
    // Both insets and the pixels left over from dividing the canvas are
    // outside the file columns. No part of the next column belongs there.
    const auto plan = fixedLayoutPlan();
    return plan.cellWidth * plan.columns;
}

qreal MasonryLayout::groupHeaderTopSpacing() const {
    return ZoinGallery::GridMetrics(devicePixelRatio()).snap(8);
}

qreal MasonryLayout::pathViewportOffset(qreal offset, int cursorIndex) const {
    // Center on the nearest whole row. Use the same origin for the first
    // synchronous layout and for a later authoritative cursor or saved offset.
    const qreal maximum = maximumContentOffset();
    if (_presentationMode == Details)
        return qBound<qreal>(0, alignedDetailsOffset(offset, 0), maximum);
    offset = qBound<qreal>(0, offset, maximum);
    if (_presentationMode == Columns) {
        const qreal stride = columnStride();
        return stride > 0 ? qBound<qreal>(0, qRound(offset / stride) * stride, maximum) : offset;
    }
    if (groupingActive() || maximum <= 0 || height() <= 0)
        return offset;

    // Tile rows can have different heights. Pick the nearest real row start
    // that leaves the cursor fully visible. At the end of the catalog the
    // scroll limit can make that impossible, so keep the cursor in view.
    const QRectF cursor = indexGeometry(cursorIndex);
    if (!cursor.isValid() || cursor.height() > height())
        return offset;
    const qreal first = qBound<qreal>(0, cursor.bottom() - height(), maximum);
    const qreal last = qBound<qreal>(first, cursor.top(), maximum);
    if (offset < first - .001 || offset > last + .001)
        offset = qBound(first, cursor.center().y() - height() / 2, last);
    if (offset <= 0)
        return 0;

    qreal best = offset;
    qreal distance = height() + 1;
    const auto rows = indexesForVerticalRange(first, last + .001);
    for (const int index : rows) {
        const auto rect = indexGeometry(index);
        if (!rect.isValid())
            continue;
        const qreal top = index == 0 ? 0 : rect.top();
        const qreal delta = qAbs(top - offset);
        if (top >= first - .001 && top <= last + .001 && delta < distance) {
            distance = delta;
            best = top;
        }
    }
    return qBound<qreal>(0, best, maximum);
}

qreal MasonryLayout::alignedDetailsOffset(qreal offset, int direction) const {
    if (offset <= 0)
        return 0;
    const qreal pitch = fixedLayoutPlan().extent;
    constexpr qreal epsilon = 1e-6;
    const auto snap = [&](qreal origin) {
        const qreal row = (offset - origin) / pitch;
        const qreal aligned = direction < 0 ? std::floor(row + epsilon)
            : direction > 0 ? std::ceil(row - epsilon) : std::round(row);
        return origin + aligned * pitch;
    };
    if (!groupingActive())
        return snap(0);

    // Each section starts a new row sequence. Once pinned, the heading
    // loses its top gap and the first complete file sits just below it.
    const auto next = std::upper_bound(
        _groupSections.cbegin(), _groupSections.cend(), offset,
        [](qreal y, const GroupSection &section) { return y < section.offset; });
    if (next == _groupSections.cbegin())
        return snap(0); // Ungrouped prefix, e.g. the parent directory.
    const auto &section = *(next - 1);
    const qreal origin = section.offset + groupHeaderTopSpacing();
    if (offset < origin - epsilon)
        return direction > 0 && offset > section.offset + epsilon
            ? origin : section.offset;
    return qMin(section.offset + section.extent, snap(origin));
}

int MasonryLayout::maximumWindowTopIndex() const {
    if (_presentationMode != Columns) {
        return 0;
    }
    const int rows = rowsPerColumn();
    const int count = logicalBrickCount();
    return count <= 0 ? 0 : ((count - 1) / rows) * rows;
}

qreal MasonryLayout::contentYForWindowTopIndex(int index) const {
    const int rows = rowsPerColumn();
    const qreal cellWidth = columnStride();
    const int firstColumn = qBound(0, index, maximumWindowTopIndex()) / rows;
    return qBound<qreal>(0, firstColumn * cellWidth,
                         maximumContentOffset());
}

int MasonryLayout::windowTopIndexForContentY(qreal contentY) const {
    const int rows = rowsPerColumn();
    const qreal cellWidth = columnStride();
    if (cellWidth <= 0) {
        return 0;
    }
    const int column = qMax(0, int(std::floor(contentY / cellWidth)));
    return qBound(0, column * rows, maximumWindowTopIndex());
}

void MasonryLayout::updateWindowTopFromContentY() {
    if (_presentationMode != Columns) {
        return;
    }
    const int top = windowTopIndexForContentY(_contentY);
    if (_windowTopIndex != top) {
        _windowTopIndex = top;
        emit windowTopIndexChanged();
    }
}

qreal MasonryLayout::maximumContentOffset() const {
    return qMax<qreal>(
        0, _contentHeight - (_presentationMode == Columns ? width() : height()));
}

qreal MasonryLayout::viewportExtent() const {
    return _presentationMode == Columns ? width() : height();
}

void MasonryLayout::updatePixelGridOrigin() {
    // The scrolling surface owns the scene-space phase for every delegate.
    // Observe host placement once per panel; QML leaves need only local
    // insets/centering, with no dependency on contentY or the host hierarchy.
    const QPointF origin = mapToScene(QPointF());
    const QPointF offset = mapFromScene(
        ZoinGallery::PixelGrid::snapDevicePoint(origin, devicePixelRatio()));
    _viewportPixelGridOffset = offset;
    const auto *parent = parentItem();
    const QPointF parentOffset = parent ? parent->mapFromScene(
        ZoinGallery::PixelGrid::snapDevicePoint(
            parent->mapToScene(QPointF()), devicePixelRatio())) : QPointF();
    if (_parentPixelGridOffset != parentOffset) {
        _parentPixelGridOffset = parentOffset;
        emit parentPixelGridOffsetChanged();
    }
    positionViewport();
}

void MasonryLayout::positionViewport() {
    if (!_viewport) {
        return;
    }
    const QPointF scrollPosition(
        _presentationMode == Columns ? -_contentY : 0,
        _presentationMode == Columns ? 0 : -_contentY);
    auto *scope = static_cast<ZoinGallery::PixelGridScope *>(_viewport);
    scope->setMotionActive(_scrollAnimationRunning);
    scope->setViewportPosition(_viewportPixelGridOffset
        + ZoinGallery::PixelGrid::snapDevicePoint(QPointF(_paddingLeft, 0), devicePixelRatio()),
        scrollPosition);
    const QPointF viewportOrigin = _viewport->mapToScene(QPointF());
    if (_viewportSceneOrigin != viewportOrigin) {
        _viewportSceneOrigin = viewportOrigin;
        emit viewportSceneOriginChanged();
    }
    updateSceneBranchBounds();
}

void MasonryLayout::observePixelGridAncestors() {
    for (const auto &connection : std::as_const(_pixelGridConnections))
        disconnect(connection);
    _pixelGridConnections.clear();
    for (QQuickItem *item = this; item; item = item->parentItem()) {
        _pixelGridConnections.append(connect(item, &QQuickItem::parentChanged,
            this, &MasonryLayout::observePixelGridAncestors));
        _pixelGridConnections.append(connect(item, &QQuickItem::xChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
        _pixelGridConnections.append(connect(item, &QQuickItem::yChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
        _pixelGridConnections.append(connect(item, &QQuickItem::widthChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
        _pixelGridConnections.append(connect(item, &QQuickItem::heightChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
        _pixelGridConnections.append(connect(item, &QQuickItem::scaleChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
        _pixelGridConnections.append(connect(item, &QQuickItem::rotationChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
        _pixelGridConnections.append(connect(item, &QQuickItem::transformOriginChanged,
            this, &MasonryLayout::updatePixelGridOrigin));
    }
    updatePixelGridOrigin();
}

void MasonryLayout::calcFixedLayout() {
    // Geometry is materialized only for the viewport. Icons keep compact
    // row metrics separately; no full-catalog brick/delegate rewrite.
}

bool MasonryLayout::sparseMasonryLayout() const {
    return _sparseCatalogRows && _presentationMode == Masonry;
}

int MasonryLayout::virtualGridColumnCount() const {
    const qreal canvasWidth = qMax<qreal>(
        1.0, width() - _paddingLeft - _paddingRight);
    const qreal target = qMax<qreal>(1.0, effectiveTargetExtent());
    return qMax(1, static_cast<int>(std::floor(canvasWidth / target)));
}

qreal MasonryLayout::virtualGridRowHeight() const {
    if (_presentationMode != Icons) {
        return qMax<qreal>(1.0, effectiveTargetExtent());
    }

    const int columns = virtualGridColumnCount();
    const qreal canvasWidth = qMax<qreal>(
        0, width() - _paddingLeft - _paddingRight);
    const qreal cellWidth = columns > 0
        ? canvasWidth / columns : canvasWidth;
    // Maximum pitch for unknown rows. Received captions use the compact
    // per-row metrics in fixedLayoutPlan instead of this fallback.
    ZoinGallery::GalleryIconTextMeasurer textMeasurer(_iconLabelFont);
    return qMax<qreal>(1.0, cellWidth + 3 * textMeasurer.lineHeight());
}

QRectF MasonryLayout::virtualGridGeometry(int index) const {
    if (index < 0 || index >= logicalBrickCount()) {
        return {};
    }
    return fixedLayoutPlan().geometryFor(index);
}

void MasonryLayout::applyVirtualGridGeometry(
    MasonryBrick &brick, int index) const {
    const QRectF geometry = virtualGridGeometry(index);
    if (!geometry.isValid() || geometry.isEmpty()) {
        return;
    }
    const ZoinGallery::GalleryFixedLayoutPlan plan = fixedLayoutPlan();
    brick.row = plan.rowFor(index);
    brick.column = plan.columnFor(index);
    brick.x = geometry.x();
    brick.y = geometry.y();
    brick.normalizedSize = geometry.size();

    applyIconCaptionGeometry(brick, geometry);
}

const MasonryLayout::SparseMasonryBlock *
MasonryLayout::sparseMasonryBlockForIndex(int index) const {
    const auto end = _sparseMasonryBlocks.cend();
    const auto block = std::lower_bound(_sparseMasonryBlocks.cbegin(), end, index,
        [](const SparseMasonryBlock &candidate, int row) {
            return candidate.end() <= row;
        });
    return block != end && index >= block->first ? &*block : nullptr;
}

ZoinGallery::GalleryLayoutCell MasonryLayout::sparseMasonryCell(int index) const {
    const auto *block = sparseMasonryBlockForIndex(index);
    if (!block) return {};
    auto cell = block->layout.cells.at(index - block->first);
    cell.geometry.translate(0, block->top);
    cell.previewGeometry.translate(0, block->top);
    cell.row += block->rowBase;
    return cell;
}

QList<int> MasonryLayout::sparseMasonryIndexesForRange(qreal top, qreal bottom) const {
    QList<int> result;
    const auto end = _sparseMasonryBlocks.cend();
    auto block = std::lower_bound(_sparseMasonryBlocks.cbegin(), end, top,
        [](const SparseMasonryBlock &candidate, qreal y) {
            return candidate.bottom() < y;
        });
    for (; block != end && block->top <= bottom; ++block) {
        const auto &bands = block->layout.bands;
        const qreal localTop = top - block->top;
        const qreal localBottom = bottom - block->top;
        auto band = std::lower_bound(bands.cbegin(), bands.cend(), localTop,
            [](const ZoinGallery::GalleryLayoutBand &candidate, qreal y) {
                return candidate.bottom < y;
            });
        for (; band != bands.cend() && band->top <= localBottom; ++band) {
            for (const int row : band->indexes)
                result.append(block->first + row);
        }
    }
    return result;
}

void MasonryLayout::applyIconCaptionGeometry(
    MasonryBrick &brick, const QRectF &geometry) const {
    const qreal labelWidth = cellCaptionWidth(geometry);
    const QString sourceText = brick.modelText;
    const size_t nameHash = qHash(sourceText);
    if (brick.iconLabelPresentationMode != Icons
        || brick.iconLabelStyleRevision != _iconCaptionStyleRevision
        || brick.iconLabelNameHash != nameHash || brick.iconLabelWidth != labelWidth) {
        brick.iconLabelText = fittedCaption(sourceText, labelWidth);
        brick.iconLabelStyleRevision = _iconCaptionStyleRevision;
        brick.iconLabelNameHash = nameHash;
        brick.iconLabelWidth = labelWidth;
        brick.iconLabelPresentationMode = Icons;
    }
    brick.previewGeometry = fixedLayoutPlan().previewGeometryForRect(geometry);
}

void MasonryLayout::rebuildGroupSections(
    const ZoinGallery::GalleryFixedLayoutPlan &plan)
{
    _groupSections.clear();
    if (!groupingActive()
        || (_presentationMode == Masonry && !_sparseCatalogRows)
        || _groupIndex.groupCount() == 0) {
        _groupIndex.setSectionGeometry({}, {}, 0);
        return;
    }

    const int groupCount = _groupIndex.groupCount();
    _groupSections.resize(groupCount);
    QVector<qreal> offsets;
    QVector<qreal> extents;
    offsets.reserve(groupCount);
    extents.reserve(groupCount);

    const qreal headerExtent = groupHeaderHeight();
    if (_presentationMode == Columns) {
        const int prefixCount = _groupIndex.descriptor(0)->startIndex;
        const int prefixColumns = prefixCount > 0
            ? (prefixCount + qMax(1, plan.rowsPerColumn) - 1)
                / qMax(1, plan.rowsPerColumn)
            : 0;
        const qreal availableHeight = qMax<qreal>(
            1, height() - _paddingTop - _paddingBottom);
        const int rowsPerGroupColumn = qMax(1, static_cast<int>(std::floor(
            qMax<qreal>(1, availableHeight - headerExtent)
            / qMax<qreal>(1, plan.extent))));
        qreal offset = prefixColumns * plan.cellWidth;
        for (int group = 0; group < groupCount; ++group) {
            const auto *descriptor = _groupIndex.descriptor(group);
            const int columns = qMax(1, (descriptor->count
                + rowsPerGroupColumn - 1) / rowsPerGroupColumn);
            GroupSection &section = _groupSections[group];
            section.offset = offset;
            section.columns = columns;
            section.rowsPerColumn = rowsPerGroupColumn;
            section.extent = columns * plan.cellWidth;
            if (_groupIndex.isCollapsed(group)) {
                section.extent = plan.cellWidth;
            }
            offsets.append(section.offset);
            extents.append(section.extent);
            offset += section.extent;
        }
    }
    else {
        const bool virtualRows = _presentationMode == Icons;
        const int columns = virtualRows ? virtualGridColumnCount()
                                  : qMax(1, plan.columns);
        const qreal rowExtent = virtualRows ? virtualGridRowHeight()
                                     : qMax<qreal>(1, plan.extent);
        const qreal virtualCanvasWidth = qMax<qreal>(
            0, width() - _paddingLeft - _paddingRight);
        const qreal cellWidth = virtualRows
            ? qMax<qreal>(1, virtualCanvasWidth / qMax(1, columns))
            : qMax<qreal>(1, plan.cellWidth);
        const int prefixCount = _groupIndex.descriptor(0)->startIndex;
        const int prefixRows = prefixCount > 0
            ? (prefixCount + columns - 1) / columns : 0;
        qreal offset = _presentationMode == Icons && prefixCount > 0
            ? plan.geometryFor(prefixCount - 1).bottom()
            : _paddingTop + prefixRows * rowExtent;
        for (int group = 0; group < groupCount; ++group) {
            const auto *descriptor = _groupIndex.descriptor(group);
            const int rows = qMax(1, (descriptor->count + columns - 1)
                / columns);
            GroupSection &section = _groupSections[group];
            section.offset = offset;
            section.columns = columns;
            section.rowsPerColumn = rows;
            section.extent = headerExtent + rows * rowExtent;
            if (_presentationMode == Icons) {
                const int planSection = plan.sectionIndexFor(descriptor->startIndex);
                if (planSection >= 0)
                    section.extent = plan.sections.at(planSection).contentExtent;
            }
            if (_groupIndex.isCollapsed(group)) {
                section.extent = headerExtent;
            }
            offsets.append(section.offset);
            extents.append(section.extent);
            offset += section.extent;
        }
    }
    _groupIndex.setSectionGeometry(offsets, extents, headerExtent);
}

QRectF MasonryLayout::groupedFixedGeometry(int index) const
{
    if (!groupingActive()
        || (_presentationMode == Masonry && !_sparseCatalogRows)) {
        return {};
    }
    const int group = _groupIndex.groupForSourceIndex(index);
    if (group < 0 || _groupIndex.isCollapsed(group)
        || group >= _groupSections.size()) {
        return {};
    }
    const auto *descriptor = _groupIndex.descriptor(group);
    const GroupSection &section = _groupSections.at(group);
    const int local = index - descriptor->startIndex;
    const auto plan = fixedLayoutPlan();
    if (_presentationMode == Icons) {
        QRectF geometry = plan.geometryFor(index);
        const int planSection = plan.sectionIndexFor(index);
        if (planSection < 0) return {};
        geometry.translate(0, section.offset - _paddingTop
            - plan.sections.at(planSection).contentOffset);
        return geometry;
    }
    if (_presentationMode == Columns) {
        const int rows = qMax(1, section.rowsPerColumn);
        const int column = local / rows;
        const int row = local % rows;
        return QRectF(
            section.offset + column * plan.cellWidth,
            _paddingTop + groupHeaderHeight() + row * plan.extent,
            plan.cellWidth, plan.extent);
    }

    const int columns = qMax(1, section.columns);
    const qreal rowExtent = qMax<qreal>(1, plan.extent);
    const qreal cellWidth = qMax<qreal>(1, plan.cellWidth);
    const int row = local / columns;
    const int column = local % columns;
    const qreal width = _presentationMode == Details ? plan.canvasWidth
                                                      : cellWidth;
    return QRectF(
        column * cellWidth,
        section.offset + groupHeaderHeight() + row * rowExtent,
        width, rowExtent);
}

QRectF MasonryLayout::groupedFixedPreviewGeometry(int index) const
{
    const QRectF geometry = groupedFixedGeometry(index);
    if (!geometry.isValid() || geometry.isEmpty()) {
        return {};
    }
    if (_presentationMode == Icons) {
        const qreal lineHeight =
            ZoinGallery::GalleryIconTextMeasurer(_iconLabelFont).lineHeight();
        return QRectF(geometry.x(), geometry.y(), geometry.width(),
                      qMax<qreal>(1, geometry.width() - 3 - lineHeight - 3));
    }
    if (_presentationMode == Grid) {
        return fixedLayoutPlan().previewGeometryForRect(geometry);
    }
    return geometry.adjusted(_spacing / 2.0, _spacing / 2.0,
                             -_spacing / 2.0, -_spacing / 2.0);
}

int MasonryLayout::logicalBrickCount() const {
    return _sparseCatalogRows && _model
        ? _model->rowCount() : _bricks.size();
}

MasonryLayout::MasonryBrick *MasonryLayout::brickAt(int index) {
    if (index < 0 || index >= logicalBrickCount()) {
        return nullptr;
    }
    if (!_sparseCatalogRows) {
        return index < _bricks.size() ? &_bricks[index] : nullptr;
    }
    const auto found = _sparseBricks.find(index);
    return found == _sparseBricks.end() ? nullptr : &found.value();
}

const MasonryLayout::MasonryBrick *MasonryLayout::brickAt(int index) const {
    if (index < 0 || index >= logicalBrickCount()) {
        return nullptr;
    }
    if (!_sparseCatalogRows) {
        return index < _bricks.size() ? &_bricks[index] : nullptr;
    }
    const auto found = _sparseBricks.constFind(index);
    return found == _sparseBricks.cend() ? nullptr : &found.value();
}

MasonryLayout::MasonryBrick &MasonryLayout::ensureBrickAt(int index) {
    Q_ASSERT(index >= 0 && index < logicalBrickCount());
    if (!_sparseCatalogRows) {
        MasonryBrick &brick = _bricks[index];
        if (_presentationMode != Masonry) {
            applyAnalyticFixedGeometry(brick, index);
        }
        return brick;
    }
    auto found = _sparseBricks.find(index);
    if (found == _sparseBricks.end()) {
        MasonryBrick brick;
        if (_model && index < _model->rowCount() && _entryIdRole >= 0 &&
            !_model->index(index, 0).data(_entryIdRole).toString().isEmpty()) {
            brick = lightweightBrickForModelRow(index);
        }
        brick.globalIndex = index;
        found = _sparseBricks.insert(index, std::move(brick));
    }
    applyAnalyticFixedGeometry(found.value(), index);
    return found.value();
}

void MasonryLayout::discardSparseBrick(int index) {
    if (!_sparseCatalogRows) {
        return;
    }
    const auto found = _sparseBricks.find(index);
    if (found != _sparseBricks.end() && !found->item) {
        _sparseBricks.erase(found);
    }
}

QRectF MasonryLayout::analyticFixedGeometry(int index) const {
    if (index < 0 || index >= logicalBrickCount()) {
        return {};
    }
    if (sparseMasonryLayout())
        return sparseMasonryCell(index).geometry;
    if (groupingActive()
        && (_presentationMode != Masonry || _sparseCatalogRows)) {
        const int group = _groupIndex.groupForSourceIndex(index);
        if (group >= 0) {
            return groupedFixedGeometry(index);
        }
    }
    if (_presentationMode == Icons) {
        return virtualGridGeometry(index);
    }
    if (_presentationMode == Details || _presentationMode == Columns
        || _presentationMode == Grid) {
        return fixedLayoutPlan().geometryFor(index);
    }
    const MasonryBrick *brick = brickAt(index);
    return brick ? brick->geometry() : QRectF();
}

void MasonryLayout::applyAnalyticFixedGeometry(
    MasonryBrick &brick, int index) const {
    if (sparseMasonryLayout()) {
        const auto cell = sparseMasonryCell(index);
        brick.row = cell.row;
        brick.column = cell.column;
        brick.x = cell.geometry.x();
        brick.y = cell.geometry.y();
        brick.normalizedSize = cell.geometry.size();
        brick.previewGeometry = cell.previewGeometry;
        return;
    }
    if (groupingActive()) {
        const QRectF geometry = groupedFixedGeometry(index);
        const int group = _groupIndex.groupForSourceIndex(index);
        if (group >= 0 && (!geometry.isValid() || geometry.isEmpty())) {
            brick.normalizedSize = {};
            brick.previewGeometry = {};
            return;
        }
        if (geometry.isValid() && !geometry.isEmpty()) {
            const int local = group >= 0
                ? index - _groupIndex.descriptor(group)->startIndex : index;
            if (_presentationMode == Columns) {
                const int rows = qMax(1, _groupSections.at(group).rowsPerColumn);
                brick.row = local % rows;
                brick.column = local / rows;
            }
            else {
                const int columns = qMax(1, _groupSections.at(group).columns);
                brick.row = local / columns;
                brick.column = local % columns;
            }
            brick.x = geometry.x();
            brick.y = geometry.y();
            brick.normalizedSize = geometry.size();
            brick.previewGeometry = groupedFixedPreviewGeometry(index);
            if (_presentationMode == Icons)
                applyIconCaptionGeometry(brick, geometry);
            return;
        }
    }
    if (_presentationMode == Icons) {
        applyVirtualGridGeometry(brick, index);
        return;
    }
    const QRectF geometry = analyticFixedGeometry(index);
    if (!geometry.isValid() || geometry.isEmpty()) {
        return;
    }
    if (_presentationMode == Columns) {
        const int rows = rowsPerColumn();
        brick.row = index % rows;
        brick.column = index / rows;
    }
    else if (_presentationMode == Grid) {
        const int columns = effectiveColumnCount();
        brick.row = index / columns;
        brick.column = index % columns;
    }
    else {
        brick.row = index;
        brick.column = 0;
    }
    brick.x = geometry.x();
    brick.y = geometry.y();
    brick.normalizedSize = geometry.size();
    brick.previewGeometry = fixedLayoutPlan().previewGeometryFor(index);
}

QList<int> MasonryLayout::indexesForHorizontalRange(
    qreal left, qreal right) const {
    if (_presentationMode != Columns) {
        return {};
    }
    // The geometry index includes touching edges. Only materialize cells
    // with a nonempty intersection, including during a partial scroll.
    if (right < left)
        std::swap(left, right);
    constexpr qreal epsilon = 1e-6;
    if (right - left > 2 * epsilon) {
        left += epsilon;
        right -= epsilon;
    }
    if (groupingActive()) {
        QList<int> result;
        const auto plan = fixedLayoutPlan();
        const int count = logicalBrickCount();
        const int prefixCount = _groupIndex.groupCount() > 0
            ? _groupIndex.descriptor(0)->startIndex : 0;
        const QList<int> prefix = plan.indexesIntersecting(left, right).toList();
        for (const int index : prefix) {
            if (index < prefixCount) {
                result.append(index);
            }
        }
        for (int group = 0; group < _groupSections.size(); ++group) {
            const GroupSection &section = _groupSections.at(group);
            if (section.offset + section.extent < left
                || section.offset > right) {
                continue;
            }
            const int firstColumn = qMax(0, static_cast<int>(std::floor(
                (left - section.offset) / qMax<qreal>(1, plan.cellWidth))));
            const int lastColumn = qMax(0, static_cast<int>(std::floor(
                (right - section.offset) / qMax<qreal>(1, plan.cellWidth))));
            const int beginColumn = qMin(firstColumn, section.columns - 1);
            const int endColumn = qMin(lastColumn, section.columns - 1);
            if (endColumn < 0 || beginColumn > endColumn
                || _groupIndex.isCollapsed(group)) {
                continue;
            }
            const auto *descriptor = _groupIndex.descriptor(group);
            for (int column = beginColumn; column <= endColumn; ++column) {
                const int first = descriptor->startIndex
                    + column * section.rowsPerColumn;
                const int last = qMin(descriptor->startIndex + descriptor->count,
                                      first + section.rowsPerColumn);
                for (int index = first; index < last && index < count; ++index) {
                    if (indexGeometry(index).intersects(
                            QRectF(left, 0, right - left, height()))) {
                        result.append(index);
                    }
                }
            }
        }
        return result;
    }
    return fixedLayoutPlan().indexesIntersecting(left, right).toList();
}

QList<int> MasonryLayout::materializedModelRows() const {
    QList<int> rows;
    if (!_model || !_model->property("sparseCatalog").toBool()) {
        return rows;
    }
    const QVariantList values = _model->property("materializedRows").toList();
    rows.reserve(values.size());
    for (const QVariant &value : values) {
        bool ok = false;
        const int row = value.toInt(&ok);
        if (ok && row >= 0 && row < _model->rowCount()) {
            rows.append(row);
        }
    }
    return rows;
}

void MasonryLayout::rebuildLayoutBands() {
    if (_presentationMode != Masonry || sparseMasonryLayout()) {
        _geometryIndex.clear();
        // Fixed presentations have their own analytic indexes. Sparse
        // Masonry indexes each block independently, sharing unread geometry.
        ++_layoutRevision;
        emit layoutRevisionChanged();
        emit layoutBandsChanged();
        emit groupHeaderGeometriesChanged();
        return;
    }
    QVector<ZoinGallery::GalleryGeometryRecord> records;
    records.reserve(_bricks.size());
    for (int index = 0; index < _bricks.size(); ++index) {
        if (groupingActive()) {
            const int group = _groupIndex.groupForSourceIndex(index);
            if (group >= 0 && _groupIndex.isCollapsed(group)) {
                continue;
            }
        }
        const MasonryBrick &brick = _bricks.at(index);
        records.append({
            .index = index,
            .row = brick.row,
            .geometry = brick.geometry(),
        });
    }
    if (!_geometryIndex.rebuild(records)) {
        emit groupHeaderGeometriesChanged();
        return;
    }
    ++_layoutRevision;
    emit layoutRevisionChanged();
    emit layoutBandsChanged();
    emit groupHeaderGeometriesChanged();
}

int MasonryLayout::bandIndexAt(qreal y) const {
    return _geometryIndex.firstBandIntersecting(y);
}

QList<int> MasonryLayout::indexesForVerticalRange(
    qreal top, qreal bottom) const {
    QList<int> indexes;
    if (bottom < top) {
        std::swap(top, bottom);
    }
    if (sparseMasonryLayout())
        return sparseMasonryIndexesForRange(top, bottom);
    if (groupingActive() && _presentationMode != Columns
        && _presentationMode != Masonry) {
        QList<int> result;
        const auto plan = fixedLayoutPlan();
        const int prefixCount = _groupIndex.groupCount() > 0
            ? _groupIndex.descriptor(0)->startIndex : 0;
        for (const int index : plan.indexesIntersecting(top, bottom)) {
            if (index < prefixCount) {
                result.append(index);
            }
        }
        const QRectF range(0, top, width(), bottom - top);
        for (int group = 0; group < _groupSections.size(); ++group) {
            const GroupSection &section = _groupSections.at(group);
            if (_groupIndex.isCollapsed(group)
                || section.offset + section.extent < top
                || section.offset > bottom) {
                continue;
            }
            const auto *descriptor = _groupIndex.descriptor(group);
            if (_presentationMode == Icons) {
                const int planSection = plan.sectionIndexFor(descriptor->startIndex);
                if (planSection < 0) continue;
                const qreal translation = _paddingTop
                    + plan.sections.at(planSection).contentOffset - section.offset;
                for (const int index : plan.indexesIntersecting(top + translation, bottom + translation)) {
                    if (index >= descriptor->startIndex
                        && index < descriptor->startIndex + descriptor->count
                        && indexGeometry(index).intersects(range)) result.append(index);
                }
                continue;
            }
            const qreal rowExtent = qMax<qreal>(1, plan.extent);
            const int columns = qMax(1, section.columns);
            const int firstRow = qMax(0, static_cast<int>(std::floor(
                (top - section.offset - groupHeaderHeight()) / rowExtent)));
            const int lastRow = qMax(0, static_cast<int>(std::floor(
                (bottom - section.offset - groupHeaderHeight()) / rowExtent)));
            for (int row = firstRow; row <= lastRow; ++row) {
                const int first = descriptor->startIndex + row * columns;
                const int last = qMin(descriptor->startIndex + descriptor->count,
                                      first + columns);
                for (int index = first; index < last; ++index) {
                    if (indexGeometry(index).intersects(range)) {
                        result.append(index);
                    }
                }
            }
        }
        return result;
    }
    if (_presentationMode == Details || _presentationMode == Grid
        || _presentationMode == Icons) {
        return fixedLayoutPlan().indexesIntersecting(top, bottom).toList();
    }
    const QVector<int> candidates = _geometryIndex.indexesIntersecting(
        top, bottom);
    if (!groupingActive()) {
        return candidates.toList();
    }
    QList<int> result;
    result.reserve(candidates.size());
    for (const int index : candidates) {
        const int group = _groupIndex.groupForSourceIndex(index);
        if (group < 0 || !_groupIndex.isCollapsed(group)) {
            result.append(index);
        }
    }
    return result;
}
