#include "GalleryLayoutEngine.h"
#include "GalleryPixelGrid.h"

#include <QtMath>

#include <algorithm>
#include <cmath>

namespace ZoinGallery {
namespace {

GalleryInsets physicalInsets(const GalleryLayoutRequest &request) {
    const GridMetrics grid(request.devicePixelRatio);
    return {.left = grid.snap(request.insets.left), .right = grid.snap(request.insets.right),
            .top = grid.snap(request.insets.top), .bottom = grid.snap(request.insets.bottom)};
}

qreal canvasWidth(const GalleryLayoutRequest &request) {
    const auto insets = physicalInsets(request);
    return qMax<qreal>(0, GridMetrics(request.devicePixelRatio).snap(request.viewportSize.width())
                             - insets.left - insets.right);
}

qreal usableHeight(const GalleryLayoutRequest &request) {
    const auto insets = physicalInsets(request);
    return qMax<qreal>(1, request.viewportSize.height()
                             - insets.top - insets.bottom);
}

int uniformColumnCount(const GalleryLayoutRequest &request) {
    const qreal extent = qMax<qreal>(1, request.density);
    return qMax(1, static_cast<int>(std::floor(
                       qMax<qreal>(1, canvasWidth(request)) / extent)));
}

qreal snappedHeaderHeight(const GalleryLayoutRequest &request) {
    if (request.groupHeaderHeight <= 0) {
        return 0;
    }
    const qreal dpr = qMax<qreal>(0.01, request.devicePixelRatio);
    return std::ceil(request.groupHeaderHeight * dpr - 0.000001) / dpr;
}

void buildFixedSections(const GalleryLayoutRequest &request,
                        GalleryFixedLayoutPlan *plan) {
    if (!plan || plan->entryCount <= 0) {
        return;
    }

    QVector<GalleryLayoutGroup> groups = request.groups;
    std::sort(groups.begin(), groups.end(), [](const auto &left,
                                               const auto &right) {
        if (left.start != right.start) {
            return left.start < right.start;
        }
        return left.count < right.count;
    });
    int cursor = 0;
    for (const GalleryLayoutGroup &group : groups) {
        const int start = qBound(0, group.start, plan->entryCount);
        const int end = qBound(start, group.start + group.count,
                               plan->entryCount);
        if (end <= cursor) {
            continue;
        }
        if (start > cursor) {
            plan->sections.append({.start = cursor,
                                   .count = start - cursor});
        }
        const int effectiveStart = qMax(cursor, start);
        plan->sections.append({.start = effectiveStart,
                               .count = end - effectiveStart,
                               .key = group.key,
                               .title = group.title.isEmpty()
                                   ? group.key : group.title});
        cursor = end;
    }
    if (cursor < plan->entryCount) {
        plan->sections.append({.start = cursor,
                               .count = plan->entryCount - cursor});
    }

    const qreal headerHeight = snappedHeaderHeight(request);
    plan->groupHeaderHeight = headerHeight;
    if (plan->horizontal()) {
        if (std::any_of(plan->sections.cbegin(), plan->sections.cend(),
                        [](const GalleryLayoutSection &section) {
                            return !section.title.isEmpty();
                        })) {
            plan->rowsPerColumn = qMax(1, static_cast<int>(std::floor(
                qMax<qreal>(1, usableHeight(request) - headerHeight)
                / plan->extent)));
        }
        qreal x = 0;
        for (GalleryLayoutSection &section : plan->sections) {
            section.primaryOffset = x;
            section.primaryCells = (section.count + plan->rowsPerColumn - 1)
                / plan->rowsPerColumn;
            if (!section.title.isEmpty()) {
                plan->groupHeaders.append({
                    .key = section.key,
                    .title = section.title,
                    .geometry = QRectF(
                        x, plan->insets.top,
                        section.primaryCells * plan->cellWidth,
                        headerHeight),
                });
            }
            x += section.primaryCells * plan->cellWidth;
        }
        const qreal trailingCanvasRemainder = qMax<qreal>(
            0, request.viewportSize.width() - plan->insets.left - plan->insets.right
                - plan->columns * plan->cellWidth);
        plan->contentExtent = plan->insets.left + x
            + trailingCanvasRemainder + plan->insets.right;
        return;
    }

    qreal offset = 0;
    for (GalleryLayoutSection &section : plan->sections) {
        section.contentOffset = offset;
        section.primaryCells = plan->mode == GalleryPresentationMode::Details
            ? section.count
            : (section.count + plan->columns - 1) / plan->columns;
        if (!section.title.isEmpty()) {
            plan->groupHeaders.append({
                .key = section.key,
                .title = section.title,
                .geometry = QRectF(
                    0, plan->insets.top + offset,
                    plan->canvasWidth, headerHeight),
            });
        }
        offset += !section.title.isEmpty() ? headerHeight : 0;
        if (plan->mode == GalleryPresentationMode::Icons
            && request.iconLabelLineHeight > 0
            && request.iconCaptionLineCounts.size() == plan->entryCount) {
            section.firstIconRow = plan->iconRowTops.size();
            const qreal lineHeight = request.iconLabelLineHeight;
            const qreal verticalPadding = request.cellVerticalPadding < 0 ? 0
                : qRound64(request.cellVerticalPadding * plan->devicePixelRatio)
                    / plan->devicePixelRatio;
            const qreal labelSpacing = request.cellVerticalPadding < 0 ? 6
                : 2 * verticalPadding + qRound64(request.cellCaptionSpacing * plan->devicePixelRatio)
                    / plan->devicePixelRatio;
            plan->iconPreviewHeight = qMax<qreal>(
                1, plan->cellWidth - labelSpacing - lineHeight);
            for (int row = 0; row < section.primaryCells; ++row) {
                const int first = section.start + row * plan->columns;
                const int end = qMin(section.start + section.count,
                                     first + plan->columns);
                int lines = 1;
                for (int index = first; index < end; ++index) {
                    const int measured = request.iconCaptionLineCounts.at(index);
                    lines = qMax(lines, measured > 0 ? qMin(measured, 4) : 4);
                }
                const qreal height = qMax(plan->cellWidth,
                    plan->iconPreviewHeight + labelSpacing + lines * lineHeight);
                const qreal dpr = qMax<qreal>(0.01, request.devicePixelRatio);
                const qreal snappedHeight = std::ceil(height * dpr - 0.000001) / dpr;
                plan->iconRowTops.append(plan->insets.top + offset);
                plan->iconRowHeights.append(snappedHeight);
                offset += snappedHeight;
            }
        } else {
            offset += section.primaryCells * plan->extent;
        }
        section.contentExtent = offset - section.contentOffset;
    }
    if (plan->mode == GalleryPresentationMode::Details) {
        const qreal height = usableHeight(request);
        const int visibleRows = int(std::floor(
            height / plan->extent + 0.000000001));
        const qreal remainder = visibleRows > 0
            ? qMax<qreal>(0, height - visibleRows * plan->extent) : 0;
        plan->contentExtent = plan->insets.top + offset + remainder
            + plan->insets.bottom;
    } else {
        plan->contentExtent = plan->insets.top + offset + plan->insets.bottom;
    }
}

int sectionForIndex(const GalleryFixedLayoutPlan &plan, int index) {
    const auto found = std::upper_bound(
        plan.sections.cbegin(), plan.sections.cend(), index,
        [](int value, const GalleryLayoutSection &section) {
            return value < section.start;
        });
    if (found == plan.sections.cbegin()) {
        return -1;
    }
    const int sectionIndex = int(std::distance(plan.sections.cbegin(), found)) - 1;
    const GalleryLayoutSection &section = plan.sections.at(sectionIndex);
    return index < section.start + section.count ? sectionIndex : -1;
}

QSizeF scaleToWidthWithSpacing(const QSizeF &size, qreal width,
                               qreal spacing, qreal horizontalSpacing) {
    if (size.width() <= 0 || size.height() <= 0) {
        return QSizeF(qMax<qreal>(0, width), qMax<qreal>(0, width));
    }
    const qreal aspect = size.width() / size.height();
    return QSizeF(qMax<qreal>(0, width),
                  qMax<qreal>(0, (width - horizontalSpacing) / aspect + spacing));
}

QSizeF scaleToHeightWithSpacing(const QSizeF &size, qreal height,
                                qreal spacing, qreal horizontalSpacing) {
    if (size.width() <= 0 || size.height() <= 0) {
        return QSizeF(qMax<qreal>(0, height), qMax<qreal>(0, height));
    }
    const qreal aspect = size.width() / size.height();
    return QSizeF((height - spacing) * aspect + horizontalSpacing, height);
}

qreal scaleMasonryRow(QVector<GalleryLayoutCell> &cells,
                      const QVector<GalleryLayoutEntry> &entries,
                      qreal width, qreal targetHeight, qreal spacing,
                      qreal horizontalSpacing, int lastIndex, qreal requestedHeight = 0) {
    const int cellsInRow = cells.at(lastIndex).column + 1;
    qreal rowHeight = requestedHeight;
    if (rowHeight <= 0) {
        const qreal rowRight = cells.at(lastIndex).geometry.right();
        const qreal totalWithoutSpacing =
            rowRight - cellsInRow * horizontalSpacing;
        if (totalWithoutSpacing > 0) {
            const qreal stretch = (width - cellsInRow * horizontalSpacing)
                / totalWithoutSpacing;
            rowHeight = (targetHeight - spacing) * stretch + spacing;
        } else {
            rowHeight = targetHeight;
        }
    }

    const int firstIndex = lastIndex - cellsInRow + 1;
    for (int index = firstIndex; index <= lastIndex; ++index) {
        const QSizeF source = entries.at(index).originalSize.isEmpty()
            ? cells.at(index).geometry.size() : entries.at(index).originalSize;
        const QSizeF size = scaleToHeightWithSpacing(
            source, rowHeight, spacing, horizontalSpacing);
        const qreal x = index == firstIndex
            ? 0 : cells.at(index - 1).geometry.right();
        cells[index].geometry = QRectF(
            x, cells.at(index).geometry.y(), size.width(), size.height());
        cells[index].previewGeometry = cells[index].geometry.adjusted(
            horizontalSpacing / 2, spacing / 2, -horizontalSpacing / 2, -spacing / 2);
    }
    return rowHeight;
}

QSizeF masonryEntrySize(const GalleryLayoutEntry &entry,
                        qreal width, qreal targetHeight,
                        qreal spacing, qreal horizontalSpacing) {
    if (entry.originalSize.width() == 0
        && entry.originalSize.height() == 0) {
        return QSizeF(width, targetHeight);
    }
    if (entry.originalSize.width() == 0) {
        return QSizeF(width, entry.originalSize.height());
    }
    return scaleToHeightWithSpacing(
        entry.originalSize, targetHeight, spacing, horizontalSpacing);
}

struct MasonrySpacing {
    qreal vertical;
    qreal horizontal;
};

MasonrySpacing masonrySpacing(const GalleryLayoutRequest &request,
                              qreal width, qreal targetHeight) {
    const qreal vertical = request.cellVerticalPadding < 0 ? request.spacing
        : 2 * PixelGrid::cellVerticalInset(targetHeight, request.cellVerticalPadding, request.devicePixelRatio);
    const qreal horizontal = request.cellHorizontalPadding < 0 ? vertical
        : 2 * PixelGrid::cellHorizontalInset(width, request.cellHorizontalPadding, request.devicePixelRatio);
    return {vertical, horizontal};
}

void matchFinalMasonryRow(
    QVector<GalleryLayoutCell> &cells,
    const QVector<GalleryLayoutEntry> &entries,
    qreal width, qreal targetHeight, qreal spacing, qreal horizontalSpacing,
    int index, qreal previousRowHeight, qreal lastY) {
    scaleMasonryRow(
        cells, entries, width, targetHeight, spacing, horizontalSpacing, index,
        previousRowHeight);
    if (cells.at(index).geometry.right() <= width) {
        return;
    }
    const int first = index - cells.at(index).column;
    for (int item = first; item <= index; ++item) {
        const QSizeF resetSize = scaleToHeightWithSpacing(
            entries.at(item).originalSize, targetHeight, spacing, horizontalSpacing);
        const qreal resetX = item == first ? 0 : cells.at(item - 1).geometry.right();
        cells[item].geometry = QRectF(
            resetX, lastY, resetSize.width(), resetSize.height());
    }
    scaleMasonryRow(
        cells, entries, width, targetHeight, spacing, horizontalSpacing, index);
}

QVector<GalleryLayoutBand> buildBands(
    const QVector<GalleryLayoutCell> &cells) {
    QVector<GalleryLayoutBand> bands;
    for (int index = 0; index < cells.size(); ++index) {
        const GalleryLayoutCell &cell = cells.at(index);
        if (!cell.geometry.isValid() || cell.geometry.isEmpty()) {
            continue;
        }
        if (bands.isEmpty() || bands.last().row != cell.row) {
            GalleryLayoutBand band;
            band.row = cell.row;
            band.top = cell.geometry.top();
            band.bottom = cell.geometry.bottom();
            bands.append(std::move(band));
        }
        GalleryLayoutBand &band = bands.last();
        band.top = qMin(band.top, cell.geometry.top());
        band.bottom = qMax(band.bottom, cell.geometry.bottom());
        band.indexes.append(index);
    }
    return bands;
}

} // namespace

bool GalleryFixedLayoutPlan::horizontal() const {
    return mode == GalleryPresentationMode::Columns;
}

QRectF GalleryFixedLayoutPlan::geometryFor(int index) const {
    const int sectionIndex = sectionForIndex(*this, index);
    if (sectionIndex < 0) {
        return {};
    }
    const GalleryLayoutSection &section = sections.at(sectionIndex);
    const int localIndex = index - section.start;
    const qreal headerHeight = section.title.isEmpty()
        ? 0 : groupHeaderHeight;
    if (mode == GalleryPresentationMode::Columns) {
        return QRectF(section.primaryOffset
                          + (localIndex / rowsPerColumn) * cellWidth,
                      insets.top + headerHeight
                          + (localIndex % rowsPerColumn) * extent,
                      cellWidth, extent);
    }
    if (mode == GalleryPresentationMode::Details) {
        return QRectF(0, insets.top + section.contentOffset
                          + headerHeight + localIndex * extent,
                      canvasWidth, extent);
    }
    const int row = localIndex / columns;
    const int column = localIndex % columns;
    const qreal left = columnEdges.isEmpty() ? column * cellWidth : columnEdges.at(column);
    const qreal width = columnEdges.isEmpty() ? cellWidth : columnEdges.at(column + 1) - left;
    if (!iconRowTops.isEmpty()) {
        const int globalRow = section.firstIconRow + row;
        return QRectF(left, iconRowTops.at(globalRow),
                      width, iconRowHeights.at(globalRow));
    }
    return QRectF(left,
                  insets.top + section.contentOffset + headerHeight
                      + row * extent,
                  width, extent);
}

QRectF GalleryFixedLayoutPlan::previewGeometryFor(int index) const {
    return previewGeometryForRect(geometryFor(index));
}

QRectF GalleryFixedLayoutPlan::previewGeometryForRect(const QRectF &geometry) const {
    if (geometry.isEmpty()) {
        return {};
    }
    const auto preview = [&]() -> QRectF {
    const qreal halfSpacing = spacing / 2;
    const qreal horizontalInset = cellHorizontalPadding < 0 ? halfSpacing
        : PixelGrid::cellHorizontalInset(geometry.width(), cellHorizontalPadding, devicePixelRatio);
    const qreal verticalInset = cellVerticalPadding < 0 ? 0
        : PixelGrid::cellVerticalInset(geometry.height(), cellVerticalPadding, devicePixelRatio);
    if (mode == GalleryPresentationMode::Icons && iconPreviewHeight > 0)
        return QRectF(geometry.x() + (cellHorizontalPadding < 0 ? 0 : horizontalInset),
                      geometry.y() + verticalInset,
                      geometry.width() - (cellHorizontalPadding < 0 ? 0 : 2 * horizontalInset), iconPreviewHeight);
    if (mode == GalleryPresentationMode::Grid) {
        const qreal labelHeight = 2 * gridLabelLineHeight
            + qRound64(cellCaptionSpacing * devicePixelRatio) / devicePixelRatio;
        if (cellVerticalPadding >= 0) {
            const qreal inset = PixelGrid::cellVerticalInset(
                geometry.height() - labelHeight, cellVerticalPadding, devicePixelRatio);
            return QRectF(geometry.x() + horizontalInset, geometry.y() + inset,
                          geometry.width() - 2 * horizontalInset,
                          qMax<qreal>(1 / devicePixelRatio,
                              geometry.height() - 2 * inset - labelHeight));
        }
        const QRectF inner = geometry.adjusted(
            horizontalInset, halfSpacing, -horizontalInset, -halfSpacing);
        // Two font-sized lines, a preview/text gap, and bottom padding.
        // Keep row pitch uniform; filenames never cause per-entry relayout.
        const qreal topPadding = qMin<qreal>(8, qMax<qreal>(0, inner.height() - 1));
        return QRectF(inner.left(), inner.top() + topPadding, inner.width(),
                      qMax<qreal>(1, inner.height() - topPadding - labelHeight - 4));
    }
    const qreal side = qMax<qreal>(
        1, qMin(geometry.height() - spacing,
                geometry.width() - spacing));
    return QRectF(geometry.x() + halfSpacing,
                  geometry.y() + halfSpacing, side, side);
    };
    return GridMetrics(devicePixelRatio).rect(preview());
}

QVector<int> GalleryFixedLayoutPlan::indexesIntersecting(
    qreal start, qreal end) const {
    QVector<int> result;
    if (entryCount <= 0 || cellWidth <= 0 || extent <= 0
        || sections.isEmpty()) {
        return result;
    }
    if (end < start) {
        std::swap(start, end);
    }
    if (horizontal()) {
        for (const GalleryLayoutSection &section : sections) {
            const qreal sectionLeft = section.primaryOffset;
            const qreal sectionRight = sectionLeft
                + section.primaryCells * cellWidth;
            if (sectionRight < start || sectionLeft > end) {
                continue;
            }
            const int firstColumn = qBound(0, int(std::floor(
                (start - sectionLeft) / cellWidth)),
                qMax(0, section.primaryCells - 1));
            const int lastColumn = qBound(0, int(std::floor(
                (end - sectionLeft) / cellWidth)),
                qMax(0, section.primaryCells - 1));
            for (int column = firstColumn; column <= lastColumn; ++column) {
                const int begin = section.start + column * rowsPerColumn;
                const int finish = qMin(section.start + section.count,
                                        begin + rowsPerColumn);
                for (int index = begin; index < finish; ++index) {
                    const QRectF geometry = geometryFor(index);
                    if (geometry.right() >= start
                        && geometry.left() <= end) {
                        result.append(index);
                    }
                }
            }
        }
        return result;
    }

    for (const GalleryLayoutSection &section : sections) {
        const qreal sectionTop = insets.top + section.contentOffset;
        const qreal sectionBottom = sectionTop + section.contentExtent;
        if (sectionBottom < start || sectionTop > end) {
            continue;
        }
        const qreal itemTop = sectionTop
            + (section.title.isEmpty() ? 0 : groupHeaderHeight);
        int firstRow;
        int lastRow;
        if (!iconRowTops.isEmpty()) {
            const auto first = iconRowTops.cbegin() + section.firstIconRow;
            const auto last = first + section.primaryCells;
            firstRow = qMax(0, int(std::upper_bound(first, last, start) - first) - 1);
            lastRow = qMax(0, int(std::upper_bound(first, last, end) - first) - 1);
        } else {
            firstRow = int(std::floor((start - itemTop) / extent));
            lastRow = int(std::floor((end - itemTop) / extent));
        }
        firstRow = qBound(0, firstRow, qMax(0, section.primaryCells - 1));
        lastRow = qBound(0, lastRow, qMax(0, section.primaryCells - 1));
        if (lastRow < firstRow || section.primaryCells <= 0) {
            continue;
        }
        for (int row = firstRow; row <= lastRow; ++row) {
            const int begin = section.start + row * columns;
            const int finish = qMin(section.start + section.count,
                                    begin + columns);
            for (int index = begin; index < finish; ++index) {
                const QRectF geometry = geometryFor(index);
                if (geometry.bottom() >= start && geometry.top() <= end) {
                    result.append(index);
                }
            }
        }
    }
    return result;
}

int GalleryFixedLayoutPlan::rowFor(int index) const {
    const int sectionIndex = sectionForIndex(*this, index);
    if (sectionIndex < 0) {
        return -1;
    }
    const GalleryLayoutSection &section = sections.at(sectionIndex);
    const int localIndex = index - section.start;
    return horizontal() ? localIndex % rowsPerColumn
                        : (mode == GalleryPresentationMode::Details
                               ? localIndex : localIndex / columns);
}

int GalleryFixedLayoutPlan::sectionIndexFor(int index) const {
    return sectionForIndex(*this, index);
}

int GalleryFixedLayoutPlan::columnFor(int index) const {
    const int sectionIndex = sectionForIndex(*this, index);
    if (sectionIndex < 0) {
        return -1;
    }
    const GalleryLayoutSection &section = sections.at(sectionIndex);
    const int localIndex = index - section.start;
    return horizontal() ? localIndex / rowsPerColumn
                        : (mode == GalleryPresentationMode::Details
                               ? 0 : localIndex % columns);
}

qreal GalleryDensityPolicy::normalized(
    GalleryPresentationMode mode, qreal density) {
    if (!qIsFinite(density)) {
        density = mode == GalleryPresentationMode::Masonry ? 150
            : mode == GalleryPresentationMode::Grid ? 160
            : mode == GalleryPresentationMode::Icons ? 64 : 30;
    }
    switch (mode) {
    case GalleryPresentationMode::Masonry:
        return qBound<qreal>(30, density, 500);
    case GalleryPresentationMode::Columns:
    case GalleryPresentationMode::Details:
        return qBound<qreal>(22, density, 216);
    case GalleryPresentationMode::Grid:
        return qBound<qreal>(96, density, 320);
    case GalleryPresentationMode::Icons:
        return qBound<qreal>(18, density, 256);
    }
    return density;
}

GalleryFixedLayoutPlan ColumnMajorStrategy::plan(
    const GalleryLayoutRequest &request, int entryCount) {
    GalleryFixedLayoutPlan result;
    result.mode = GalleryPresentationMode::Columns;
    result.entryCount = qMax(0, entryCount);
    result.columns = qBound(2, request.columnCount, 20);
    result.extent = qMax<qreal>(1, GridMetrics(request.devicePixelRatio).snap(request.density));
    result.devicePixelRatio = request.devicePixelRatio;
    result.rowsPerColumn = qMax(1, static_cast<int>(std::floor(
        usableHeight(request) / result.extent)));
    result.canvasWidth = canvasWidth(request);
    result.insets = physicalInsets(request);
    result.spacing = GridMetrics(request.devicePixelRatio).snap(request.spacing);
    const qreal dpr = qMax<qreal>(0.01, request.devicePixelRatio);
    const qreal physicalCanvas = std::floor(result.canvasWidth * dpr
                                             + 0.000001);
    const qreal physicalStride = std::floor(physicalCanvas / result.columns);
    result.cellWidth = physicalStride < 1
        ? result.canvasWidth / result.columns : physicalStride / dpr;
    const int totalColumns = result.entryCount <= 0 ? 0
        : (result.entryCount + result.rowsPerColumn - 1)
              / result.rowsPerColumn;
    const qreal trailingCanvasRemainder = qMax<qreal>(
        0, request.viewportSize.width() - result.insets.left - result.insets.right
            - result.columns * result.cellWidth);
    result.contentExtent = request.insets.left
        + totalColumns * result.cellWidth + trailingCanvasRemainder
        + request.insets.right;
    buildFixedSections(request, &result);
    return result;
}

GalleryFixedLayoutPlan DetailsStrategy::plan(
    const GalleryLayoutRequest &request, int entryCount) {
    GalleryFixedLayoutPlan result;
    result.mode = GalleryPresentationMode::Details;
    result.entryCount = qMax(0, entryCount);
    result.columns = 1;
    result.rowsPerColumn = result.entryCount;
    result.canvasWidth = canvasWidth(request);
    result.extent = qMax<qreal>(1, GridMetrics(request.devicePixelRatio).snap(request.density));
    result.devicePixelRatio = request.devicePixelRatio;
    result.cellWidth = result.canvasWidth;
    const int completeVisibleRows = int(std::floor(
        usableHeight(request) / result.extent + 0.000000001));
    const qreal trailingViewportRemainder = completeVisibleRows > 0
        ? qMax<qreal>(0, usableHeight(request)
                            - completeVisibleRows * result.extent)
        : 0;
    result.contentExtent = request.insets.top
        + result.entryCount * result.extent + trailingViewportRemainder
        + request.insets.bottom;
    result.insets = physicalInsets(request);
    result.spacing = GridMetrics(request.devicePixelRatio).snap(request.spacing);
    buildFixedSections(request, &result);
    return result;
}

GalleryFixedLayoutPlan UniformGridStrategy::analyticalPlan(
    const GalleryLayoutRequest &request, int entryCount) {
    GalleryFixedLayoutPlan result;
    result.mode = request.mode;
    result.gridLabelLineHeight = qMax<qreal>(1, request.gridLabelLineHeight);
    result.cellHorizontalPadding = request.cellHorizontalPadding;
    result.cellVerticalPadding = request.cellVerticalPadding;
    result.cellCaptionSpacing = request.cellCaptionSpacing;
    result.devicePixelRatio = request.devicePixelRatio;
    result.entryCount = qMax(0, entryCount);
    result.columns = uniformColumnCount(request);
    result.rowsPerColumn = 1;
    result.canvasWidth = canvasWidth(request);
    result.extent = request.mode == GalleryPresentationMode::Icons
        && request.iconRowHeight > 0
        ? GridMetrics(request.devicePixelRatio).snap(request.iconRowHeight)
        : qMax<qreal>(1, GridMetrics(request.devicePixelRatio).snap(request.density));
    result.cellWidth = result.columns > 0
        ? result.canvasWidth / result.columns : result.canvasWidth;
    result.columnEdges.reserve(result.columns + 1);
    const GridMetrics grid(request.devicePixelRatio);
    for (int column = 0; column <= result.columns; ++column)
        result.columnEdges.append(grid.partition(result.canvasWidth, column, result.columns));
    const int rows = result.columns > 0
        ? (result.entryCount + result.columns - 1) / result.columns : 0;
    result.contentExtent = request.insets.top + rows * result.extent
        + request.insets.bottom;
    result.insets = physicalInsets(request);
    result.spacing = GridMetrics(request.devicePixelRatio).snap(request.spacing);
    buildFixedSections(request, &result);
    return result;
}

GalleryLayoutResult UniformGridStrategy::layout(
    const GalleryLayoutRequest &request,
    const QVector<GalleryLayoutEntry> &entries,
    UniformGridPolicy policy,
    qreal oneLineHeight) {
    GalleryLayoutResult result;
    const GalleryFixedLayoutPlan plan = analyticalPlan(request, entries.size());
    result.cells.resize(entries.size());
    if (entries.isEmpty()) {
        result.contentExtent = request.insets.top + request.insets.bottom;
        return result;
    }

    if (policy == UniformGridPolicy::Icons) {
        const int rowCount = (entries.size() + plan.columns - 1)
            / plan.columns;
        QVector<qreal> rowHeights(rowCount, plan.cellWidth);
        const qreal verticalPadding = request.cellVerticalPadding < 0 ? 0
            : qRound64(request.cellVerticalPadding * plan.devicePixelRatio) / plan.devicePixelRatio;
        const qreal labelSpacing = request.cellVerticalPadding < 0 ? 6
            : 2 * verticalPadding + qRound64(request.cellCaptionSpacing * plan.devicePixelRatio)
                / plan.devicePixelRatio;
        const qreal previewHeight = qMax<qreal>(
            1, plan.cellWidth - labelSpacing - oneLineHeight);
        for (int index = 0; index < entries.size(); ++index) {
            const int row = index / plan.columns;
            const qreal required = previewHeight + labelSpacing
                + qMax(oneLineHeight, entries.at(index).labelHeight);
            rowHeights[row] = qMax(rowHeights[row], required);
        }
        QVector<qreal> rowTops(rowCount, request.insets.top);
        for (int row = 1; row < rowCount; ++row) {
            rowTops[row] = rowTops[row - 1] + rowHeights[row - 1];
        }
        for (int index = 0; index < entries.size(); ++index) {
            GalleryLayoutCell &cell = result.cells[index];
            cell.row = index / plan.columns;
            cell.column = index % plan.columns;
            cell.geometry = QRectF(cell.column * plan.cellWidth,
                                   rowTops[cell.row], plan.cellWidth,
                                   rowHeights[cell.row]);
            const qreal inset = request.cellHorizontalPadding < 0 ? 0
                : PixelGrid::cellHorizontalInset(plan.cellWidth, request.cellHorizontalPadding, request.devicePixelRatio);
            cell.previewGeometry = QRectF(
                cell.geometry.x() + inset, cell.geometry.y() + verticalPadding,
                plan.cellWidth - 2 * inset, previewHeight);
            cell.displayLabel = entries.at(index).displayLabel;
        }
    } else {
        for (int index = 0; index < entries.size(); ++index) {
            GalleryLayoutCell &cell = result.cells[index];
            cell.row = index / plan.columns;
            cell.column = index % plan.columns;
            cell.geometry = plan.geometryFor(index);
            cell.previewGeometry = plan.previewGeometryFor(index);
            cell.displayLabel = entries.at(index).displayLabel;
        }
    }
    const GridMetrics grid(request.devicePixelRatio);
    for (auto &cell : result.cells) {
        cell.geometry = grid.rect(cell.geometry);
        cell.previewGeometry = grid.rect(cell.previewGeometry);
    }
    result.bands = buildBands(result.cells);
    result.contentExtent = result.cells.isEmpty()
        ? request.insets.top + request.insets.bottom
        : result.cells.last().geometry.bottom() + request.insets.bottom;
    return result;
}

int JustifiedMasonryStrategy::uniformRowCapacity(
    const GalleryLayoutRequest &request, const QSizeF &entrySize) {
    const qreal width = canvasWidth(request);
    const qreal targetHeight = qMax<qreal>(1, request.density);
    const auto [spacing, horizontalSpacing] = masonrySpacing(request, width, targetHeight);
    const qreal cellWidth = masonryEntrySize(
        {.originalSize = entrySize}, width, targetHeight, spacing, horizontalSpacing).width();
    // A cell that exactly reaches the right edge wraps to the next row.
    return cellWidth > 0 ? qMax(1, qCeil(width / cellWidth) - 1) : 1;
}

GalleryLayoutResult JustifiedMasonryStrategy::layout(
    const GalleryLayoutRequest &request,
    const QVector<GalleryLayoutEntry> &entries) {
    return layoutChunk(request, entries, {});
}

GalleryLayoutResult JustifiedMasonryStrategy::layoutChunk(
    const GalleryLayoutRequest &request,
    const QVector<GalleryLayoutEntry> &entries, Chunk chunk) {
    GalleryLayoutResult result;
    result.cells.resize(entries.size());
    if (entries.isEmpty()) {
        result.contentExtent = request.insets.top + request.insets.bottom;
        return result;
    }

    const qreal width = canvasWidth(request);
    const qreal targetHeight = qMax<qreal>(1, request.density);
    const auto [spacing, horizontalSpacing] = masonrySpacing(request, width, targetHeight);
    int currentRow = 0;
    int currentColumn = 0;
    qreal lastX = 0;
    qreal lastY = request.insets.top;
    qreal previousRowHeight = chunk.previousRowHeight;

    for (int index = 0; index < entries.size(); ++index) {
        const GalleryLayoutEntry &entry = entries.at(index);
        GalleryLayoutCell &cell = result.cells[index];
        QSizeF size = masonryEntrySize(
            entry, width, targetHeight, spacing, horizontalSpacing);
        cell.row = currentRow;
        cell.column = currentColumn;
        cell.geometry = QRectF(lastX, lastY, size.width(), size.height());
        cell.previewGeometry = cell.geometry.adjusted(
            horizontalSpacing / 2, spacing / 2, -horizontalSpacing / 2, -spacing / 2);

        bool lineBreak = false;
        if (index > 0) {
            const GalleryLayoutEntry &previous = entries.at(index - 1);
            lineBreak = previous.temporaryLineBreakAfter
                || previous.lineBreakAfter;
        }
        if ((lastX + size.width() < width
             && (!lineBreak || currentColumn == 0))
            || request.singleRow) {
            lastX += size.width();
            if (index == entries.size() - 1 && !chunk.hasFollowingEntries
                && previousRowHeight >= 0 && request.lastRowMatchesPrevious) {
                matchFinalMasonryRow(
                    result.cells, entries, width, targetHeight,
                    spacing, horizontalSpacing, index, previousRowHeight, lastY);
            }
        } else if (currentColumn == 0) {
            if (!entry.originalSize.isEmpty()) {
                size = scaleToWidthWithSpacing(
                    entry.originalSize, width, spacing, horizontalSpacing);
                cell.geometry.setSize(size);
                cell.previewGeometry = cell.geometry.adjusted(
                    horizontalSpacing / 2, spacing / 2,
                    -horizontalSpacing / 2, -spacing / 2);
            }
            ++currentRow;
            currentColumn = -1;
            lastX = 0;
            previousRowHeight = cell.geometry.height();
            if (index != entries.size() - 1) {
                lastY += previousRowHeight;
            }
        } else {
            const qreal rowHeight = request.singleRow
                ? targetHeight
                : scaleMasonryRow(result.cells, entries, width,
                                   targetHeight, spacing, horizontalSpacing, index - 1);
            ++currentRow;
            currentColumn = -1;
            lastX = 0;
            lastY += rowHeight;
            previousRowHeight = rowHeight;
            --index;
        }
        ++currentColumn;
    }

    // The last row is lookahead. Its first cell established the wrap,
    // but the following chunk needs the entire row to lay it out.
    if (chunk.hasFollowingEntries)
        result.cells.resize(result.cells.size() - result.cells.last().column - 1);
    if (!result.cells.isEmpty())
        result.lastMasonryRowHeight = result.cells.last().geometry.height();

    const GridMetrics grid(request.devicePixelRatio);
    for (auto &cell : result.cells) {
        cell.geometry = grid.rect(cell.geometry);
        cell.previewGeometry = grid.rect(cell.previewGeometry);
    }
    result.bands = buildBands(result.cells);
    result.contentExtent = result.cells.isEmpty()
        ? request.insets.top + request.insets.bottom
        : result.cells.last().geometry.bottom() + request.insets.bottom;
    return result;
}

GalleryFixedLayoutPlan GalleryLayoutEngine::fixedPlan(
    const GalleryLayoutRequest &request, int entryCount) {
    switch (request.mode) {
    case GalleryPresentationMode::Columns:
        return ColumnMajorStrategy::plan(request, entryCount);
    case GalleryPresentationMode::Details:
        return DetailsStrategy::plan(request, entryCount);
    case GalleryPresentationMode::Grid:
    case GalleryPresentationMode::Icons:
        return UniformGridStrategy::analyticalPlan(request, entryCount);
    case GalleryPresentationMode::Masonry:
        break;
    }
    return {};
}

GalleryLayoutResult GalleryLayoutEngine::layout(
    const GalleryLayoutRequest &request,
    const QVector<GalleryLayoutEntry> &entries,
    qreal oneLineHeight) {
    switch (request.mode) {
    case GalleryPresentationMode::Grid:
        return UniformGridStrategy::layout(
            request, entries, UniformGridPolicy::Grid, oneLineHeight);
    case GalleryPresentationMode::Icons:
        return UniformGridStrategy::layout(
            request, entries, UniformGridPolicy::Icons, oneLineHeight);
    case GalleryPresentationMode::Masonry:
        return JustifiedMasonryStrategy::layout(request, entries);
    case GalleryPresentationMode::Columns:
    case GalleryPresentationMode::Details: {
        const GalleryFixedLayoutPlan plan = fixedPlan(request, entries.size());
        GalleryLayoutResult result;
        result.cells.resize(entries.size());
        for (int index = 0; index < entries.size(); ++index) {
            GalleryLayoutCell &cell = result.cells[index];
            cell.geometry = plan.geometryFor(index);
            cell.previewGeometry = plan.previewGeometryFor(index);
            if (request.mode == GalleryPresentationMode::Columns) {
                cell.row = index % plan.rowsPerColumn;
                cell.column = index / plan.rowsPerColumn;
            } else {
                cell.row = index;
                cell.column = 0;
            }
        }
        result.contentExtent = plan.contentExtent;
        result.bands = buildBands(result.cells);
        return result;
    }
    }
    return {};
}

} // namespace ZoinGallery
