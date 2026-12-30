pragma ComponentBehavior: Bound

import QtQuick

Item {
    id: root

    required property var viewport
    readonly property var session: viewport.hdrImageSession
    readonly property int index: viewport.hdrImageIndex
    readonly property int neighborIndex: viewport.hdrNeighborIndex
    readonly property list<int> fitPrefetchRows: viewport.hdrFitPrefetchRows
    readonly property string revision: viewport.hdrImageRevision
    readonly property bool wantsHdr: viewport.active && viewport.imageHdrEnabled

    property Photo selected: null
    property Photo displayed: null
    property Photo neighbor: null
    signal fallbackRequested()
    readonly property bool pending: wantsHdr && index >= 0
        && (!selected || !selected.matches(index) || selected.presentationPending
            || selected !== displayed)
    readonly property bool neighborPending: wantsHdr && neighborIndex >= 0
        && (!neighbor || !neighbor.matches(neighborIndex) || neighbor.presentationPending)

    property bool initialized: false
    property bool updating: false

    component Photo: MacHdrImage {
        id: photo
        anchors.fill: parent
        objectName: root.selected === photo ? "galleryMacHdrImage" : "galleryMacHdrAlternateImage"
        property int row: -1
        property var owner: null
        property string version: ""
        property bool awaitedHdr: false
        viewingViewport: root.viewport
        viewing: row >= 0 && root.wantsHdr
        detailEnabled: root.displayed === photo && !root.viewport.zoomFitView

        function matches(index) {
            return row === index && owner === root.session && version === root.revision
        }

        function load(index) {
            awaitedHdr = false
            owner = index >= 0 ? root.session : null
            row = index
            version = root.revision
            setGalleryEntry(owner, row, version)
            awaitedHdr = presentationPending
        }

        onPresentationPendingChanged: {
            if (presentationPending)
                awaitedHdr = true
            root.synchronize()
        }
        onActiveChanged: if (active) root.synchronize()
    }

    Photo { id: first }
    Photo { id: second }

    function prepare(row, protect) {
        if (first.matches(row)) return first
        if (second.matches(row)) return second
        const slot = protect === first ? second : first
        slot.load(row)
        return slot
    }

    function releaseUnused() {
        for (const slot of [first, second]) {
            if (slot.row >= 0 && slot !== selected && slot !== displayed && slot !== neighbor)
                slot.load(-1)
        }
    }

    function updateFitPrefetch() {
        // Keep one plan owner as the two presentation slots exchange roles.
        first.setFitPrefetch(session, fitPrefetchRows, revision)
    }

    function presentFallback() {
        if (selected && selected !== displayed && selected.matches(index) && !selected.presentationPending) {
            displayed = selected
            synchronize()
        }
    }

    function synchronize() {
        if (!initialized || updating) return
        updating = true
        selected = index >= 0 ? prepare(index, displayed) : null
        if (!selected || !wantsHdr || (!selected.presentationPending
                && (selected.active || !displayed || !selected.awaitedHdr)))
            displayed = selected

        // A swipe can prepare its actual Fit texture in the spare slot. A new
        // selection takes precedence while the previous picture is on screen.
        neighbor = wantsHdr && neighborIndex >= 0 && neighborIndex !== index
                   && (!displayed || displayed === selected)
                   ? prepare(neighborIndex, selected) : null
        updating = false
        if (selected && selected !== displayed && !selected.presentationPending)
            fallbackRequested()
        // Selection and gesture cleanup can arrive in either order in one event.
        Qt.callLater(releaseUnused)
    }

    onFitPrefetchRowsChanged: Qt.callLater(updateFitPrefetch)
    onSessionChanged: {
        synchronize()
        Qt.callLater(updateFitPrefetch)
    }
    onIndexChanged: synchronize()
    onRevisionChanged: {
        synchronize()
        Qt.callLater(updateFitPrefetch)
    }
    onNeighborIndexChanged: synchronize()
    onWantsHdrChanged: synchronize()
    Component.onCompleted: {
        initialized = true
        synchronize()
        Qt.callLater(updateFitPrefetch)
    }
}
