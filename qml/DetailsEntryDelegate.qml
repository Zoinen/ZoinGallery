pragma ComponentBehavior: Bound

import QtQuick

Item {
    id: content

    required property GalleryEntryDelegateBase entry
    readonly property alias previewHost: detailsIconSlot
    readonly property real paintedHeight: height
    readonly property var presentation: entry.panelRoot.fileFieldPresentationHelper
    readonly property real nameEnd: presentation.nameX + presentation.nameWidth
    readonly property string displayName: entry.isFolder && presentation.nameColumn?.uppercaseDirs
        ? entry.displayBaseName.toUpperCase() : entry.displayBaseName
    readonly property string extension: entry.displayExtension
    readonly property var formatter: entry.panelRoot.quickSearchFormatter
    // Avoid re-evaluating both text fragments and formats on every ID
    // change when no search is active. A match belongs to the entire row.
    readonly property var searchMatch: formatter.active ? formatter.matchForEntry(entry.entryId) : null
    readonly property int stripe: presentation.striped
        ? Math.max(0, Math.round(entry.x / Math.max(1, presentation.detailsContentWidth()))) : 0
    function fieldKey(column) {
        return column.stripeFields?.[stripe] || column.presetField
    }

    // MasonryLayout aligns the viewport and brick edges in C++. These local
    // calculations are independent of scrolling and host/panel placement.
    function snap(value) {
        return entry.panelRoot.fileFieldPresentationHelper.detailsPixelExtent(value)
    }

    FontMetrics {
        id: nameMetrics
        font: baseNameText.font
    }

    GalleryExtensionMetrics {
        id: extensionMetrics
        font: extensionText.font
        textWidth: extensionText.implicitWidth
        minimumWidth: content.entry.panelRoot.detailsExtensionMinimumWidth
        maximumWidth: content.entry.panelRoot.detailsExtensionMaximumWidth
        devicePixelRatio: content.entry.renderDpr
    }

    Item {
        id: detailsRow
        anchors.fill: parent
        opacity: content.entry.hiddenEntry ? 0.5 : 1
        objectName: "galleryDetailsRow-" + content.entry.viewIndex

        Item {
            id: detailsIconSlot
            objectName: "galleryDetailsIconSlot-" + content.entry.viewIndex
            x: content.entry.effectivePreviewX
            y: content.entry.effectivePreviewY
            width: content.entry.effectivePreviewWidth
            height: content.entry.effectivePreviewHeight
        }

        GalleryMotionText {
            motionActive: content.entry.motionActive
            id: baseNameText
            GalleryLayoutDebugZone { visible: content.entry.debugLayoutZones }
            font.family: content.entry.panelRoot.metrics.panelFontFamily
            objectName: "galleryBaseName-" + content.entry.viewIndex
            visible: content.presentation.nameIndex >= 0 && width > 0
            x: content.snap(detailsIconSlot.x + detailsIconSlot.width
                            + (detailsIconSlot.width > 0 ? content.entry.panelRoot.detailsRowSpacing : 0))
            y: content.snap((parent.height - height) / 2)
            height: content.entry.panelRoot.fileFieldPresentationHelper.detailsPixelExtent(
                        implicitHeight)
            width: Math.max(0,
                content.entry.panelRoot.fileFieldPresentationHelper.detailsPixelExtent(
                    (extensionText.visible
                     ? extensionText.x - content.entry.panelRoot.detailsRowInset
                     : content.nameEnd)
                    - baseNameText.x
                    - content.entry.panelRoot.detailsRowSpacing))
            text: (content.presentation.nameColumn?.mark
                   ? (content.entry.selected && content.displayName !== ".." ? "√ " : "  ") : "")
                  + content.formatter.styledTextForMatch(
                      content.entry.panelRoot.separateFileExtensions || content.presentation.hasExtensionColumn
                          ? content.displayName
                          : content.displayName
                            + (content.extension !== "" ? "." + content.extension : ""),
                      content.searchMatch, 0)
            textFormat: content.searchMatch ? Text.StyledText : Text.PlainText
            color: content.entry.itemTextColor
            // Qt supports multi-line elision only at the right edge. Keep
            // middle elision for the compact, single-line presentation.
            maximumLineCount: Math.max(1, Math.floor((content.height - 4) / nameMetrics.height))
            wrapMode: maximumLineCount > 1 ? Text.Wrap : Text.NoWrap
            elide: maximumLineCount > 1 ? Text.ElideRight : Text.ElideMiddle
            font.pixelSize:
                content.entry.panelRoot.detailsNameFontPixelSize
        }

        GalleryMotionText {
            motionActive: content.entry.motionActive
            id: extensionText
            GalleryLayoutDebugZone { visible: content.entry.debugLayoutZones }
            font.family: content.entry.panelRoot.metrics.panelFontFamily
            objectName: "galleryExtension-" + content.entry.viewIndex
            x: content.snap(content.nameEnd
                            - content.entry.panelRoot.detailsRowInset - width)
            y: content.snap((parent.height - height) / 2)
            visible: content.entry.panelRoot.separateFileExtensions
                     && !content.presentation.hasExtensionColumn
                     && content.presentation.nameIndex >= 0
                     && x >= baseNameText.x + content.entry.panelRoot.detailsRowSpacing
                     && content.extension.length > 0
            width: extensionMetrics.columnWidth
            height: content.snap(implicitHeight)
            text: content.searchMatch
                  ? content.formatter.styledTextForMatch(content.extension, content.searchMatch,
                        content.formatter.codePointLength(content.entry.displayBaseName) + 1)
                  : content.extension
            textFormat: content.searchMatch ? Text.StyledText : Text.PlainText
            color: content.entry.itemTextColor
            elide: Text.ElideRight
            horizontalAlignment: extensionMetrics.alignment
            font.pixelSize:
                content.entry.panelRoot.detailsSecondaryFontPixelSize
        }

        Repeater {
            id: detailsFieldColumnsRepeater
            model: content.presentation.fieldColumns

            delegate: GalleryMotionText {
                motionActive: content.entry.motionActive
                id: detailsFieldText
                GalleryLayoutDebugZone { visible: content.entry.debugLayoutZones }
                font.family: content.entry.panelRoot.metrics.panelFontFamily
                required property int index
                required property var modelData
                readonly property var column: modelData.column
                readonly property string fieldId:
                    String(column.role || column.id || "")
                readonly property int schemaIndex:
                    Number(modelData.schemaIndex)
                objectName: "galleryFileField-" + fieldId + "-"
                            + content.entry.viewIndex
                x: content.entry.panelRoot.fileFieldPresentationHelper.detailsColumnX(schemaIndex)
                   + content.entry.panelRoot.detailsHeaderCellInset
                width: Math.max(
                    0, content.entry.panelRoot.fileFieldPresentationHelper.detailsPixelExtent(
                        content.entry.panelRoot.fileFieldPresentationHelper.detailsColumnWidth(schemaIndex)
                        - content.entry.panelRoot.detailsHeaderCellInset * 2))
                height: content.entry.panelRoot.fileFieldPresentationHelper.detailsPixelExtent(
                            implicitHeight)
                y: content.snap((parent.height - height) / 2)
                visible: width > 0
                text: {
                    if (fieldId === "extension")
                        return content.entry.displayExtension
                    const fields = content.entry.visualModel.displayFields
                    if (column.presetField)
                        return fields[content.fieldKey(column)] ?? ""
                    if (fieldId === "modified")
                        return fields.mtimeText || ""
                    if (fieldId === "attributes")
                        return fields.modeText || ""
                    return content.presentation.formatDetailsField(fieldId, fields[fieldId])
                }
                color: content.entry.itemMetadataColor
                horizontalAlignment:
                    column.alignment === "right"
                    ? Text.AlignRight : Text.AlignLeft
                elide: fieldId === "path" ? Text.ElideMiddle : Text.ElideRight
                textFormat: Text.PlainText
                font.pixelSize:
                    content.entry.panelRoot.detailsSecondaryFontPixelSize
            }
        }

        GalleryMotionText {
            motionActive: content.entry.motionActive
            id: sizeText
            GalleryLayoutDebugZone { visible: content.entry.debugLayoutZones }
            font.family: content.entry.panelRoot.metrics.panelFontFamily
            objectName: "gallerySize-" + content.entry.viewIndex
            visible: content.presentation.sizeIndex >= 0 && width > 0
            x: content.snap(content.presentation.sizeX
                            + content.entry.panelRoot.detailsHeaderCellInset)
            width: Math.max(0, content.snap(
                content.presentation.sizeWidth
                - content.entry.panelRoot.detailsHeaderCellInset * 2))
            y: content.snap((parent.height - height) / 2)
            height: content.snap(implicitHeight)
            text: content.presentation.sizeColumn?.presetField
                  ? (content.entry.visualModel.displayFields[content.fieldKey(content.presentation.sizeColumn)]
                     ?? content.entry.displaySize) : content.entry.displaySize
            elide: Text.ElideRight
            color: content.entry.itemMetadataColor
            horizontalAlignment: Text.AlignRight
            font.pixelSize:
                content.entry.panelRoot.detailsSecondaryFontPixelSize
        }
    }
}
