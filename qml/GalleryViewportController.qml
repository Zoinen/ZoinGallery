pragma ComponentBehavior: Bound

import QtQuick

import ZoinGallery.Native 1.0

QtObject {
    id: root

    required property GalleryPanel panel
    required property GalleryPanelController controller
    required property GalleryViewportItem layoutItem
    required property GalleryViewport viewportItem
    required property GalleryPointerLayer pointerInput
    required property NumberAnimation scrollAnimation
    required property ParallelAnimation chromeGeometryAnimation
    required property Timer pathPlacementTimer
    required property Timer viewportTimer
    required property Timer cursorTimer
    required property Timer cursorAfterScrollTimer
    required property Timer densityTimer

    readonly property GalleryViewportItem galleryLayout: layoutItem
    readonly property GalleryViewport galleryViewport: viewportItem
    readonly property GalleryPointerLayer pointerLayer: pointerInput
    readonly property NumberAnimation panelScrollAnimation: scrollAnimation
    readonly property ParallelAnimation cursorChromeGeometryAnimation:
        chromeGeometryAnimation
    readonly property Timer pathViewportPlacementTimer: pathPlacementTimer
    readonly property Timer viewportUpdateTimer: viewportTimer
    readonly property Timer cursorCommitTimer: cursorTimer
    readonly property Timer cursorCommitAfterScrollTimer:
        cursorAfterScrollTimer
    readonly property Timer densityCommitTimer: densityTimer

    readonly property bool controllerReady: panel.controllerReady
    readonly property string presentationMode: panel.presentationMode
    readonly property var presentationDensities: panel.presentationDensities
    readonly property string mouseWheelMode: panel.mouseWheelMode
    readonly property var hostCapabilities: panel.hostCapabilities
    readonly property real devicePixelRatio: panel.devicePixelRatio
    readonly property bool scrollingMode: panel.scrollingMode
    readonly property bool scrollingStarted: panel.scrollingStarted
    readonly property bool densityAdjustmentEnabled:
        panel.densityAdjustmentEnabled

    property bool restoringScrollOffset: false
    property bool viewportUpdateEnsuresCursor: false
    property bool viewportUpdateSuppressAnimation: false
    property bool viewportUpdatePendingAfterScroll: false
    property bool pathViewportPlacementPending: false
    property bool pathViewportCatalogReady: true
    property bool presentationSwitchPending: false
    property int presentationStateUpdateDepth: 0
    property real presentationSwitchCursorViewportY: Number.NaN
    property int thumbnailPinchStartHeight: 0
    property bool densityViewportTransaction: false
    property bool suppressScrollAnimationPersistence: false
    property bool presentationLayoutHidden: false
    property bool presentationStateHidesLayout: false
    readonly property real touchpadOverscrollLimit: 120
    readonly property real touchpadEdgeResistance: 0.25
    property bool suppressTouchpadMomentum: false
    property Timer overscrollIdleTimer: Timer {
        interval: 140
        onTriggered: root.releaseOverscroll()
    }
    property NumberAnimation overscrollReturnAnimation: NumberAnimation {
        objectName: "galleryOverscrollReturnAnimation"
        target: root.galleryLayout
        property: "contentY"
        duration: 280
        easing.type: Easing.OutCubic
        onFinished: root.cancelOverscroll()
    }

    function maximumScrollOffset() {
        const extent = presentationMode === "columns"
                ? galleryLayout.width : galleryLayout.height
        return Math.max(0, galleryLayout.contentHeight - extent)
    }

    function cancelOverscroll() {
        overscrollIdleTimer.stop()
        overscrollReturnAnimation.stop()
        if (galleryLayout)
            galleryLayout.overscrollLimit = 0
    }

    function releaseOverscroll() {
        overscrollIdleTimer.stop()
        const target = Math.max(0, Math.min(maximumScrollOffset(), galleryLayout.contentY))
        if (target === galleryLayout.contentY) {
            cancelOverscroll()
            return
        }
        // Once released, the old OS momentum stream no longer owns this edge,
        // even after the return has finished. Only a new finger gesture does.
        suppressTouchpadMomentum = true
        if (overscrollReturnAnimation.running) {
            if (overscrollReturnAnimation.paused)
                overscrollReturnAnimation.resume()
            return
        }
        overscrollReturnAnimation.from = galleryLayout.contentY
        overscrollReturnAnimation.to = target
        overscrollReturnAnimation.restart()
    }

    function scrollTouchpadBy(delta, phase) {
        overscrollReturnAnimation.stop()
        galleryLayout.overscrollLimit = touchpadOverscrollLimit
        const maximum = maximumScrollOffset()
        const current = galleryLayout.contentY
        let target = current + delta
        // Integrate edge resistance in raw-distance space: packet size must
        // not change the rubber-band curve. Reversing unwinds that distance.
        const limit = touchpadOverscrollLimit
        const resistance = touchpadEdgeResistance
        const unbend = distance => limit * distance
                / (resistance * Math.max(0.01, limit - distance))
        const bend = distance => limit * resistance * distance
                / (limit + resistance * distance)
        let raw = current < 0 ? -unbend(-current)
                : current > maximum ? maximum + unbend(current - maximum) : current
        raw += delta
        target = raw < 0 ? -bend(-raw)
                : raw > maximum ? maximum + bend(raw - maximum) : raw
        viewportUpdateTimer.stop()
        viewportUpdateEnsuresCursor = false
        viewportUpdateSuppressAnimation = false
        viewportUpdatePendingAfterScroll = false
        setPanelContentY(target, true, true)
        if (phase === Qt.ScrollMomentum && (target < 0 || target > maximum)) {
            releaseOverscroll()
            return
        }
        // Explicit phase ends usually arrive; the idle fallback covers lost
        // ends and devices which stop producing events after lifting fingers.
        overscrollIdleTimer.interval = phase === Qt.ScrollMomentum ? 140 : 500
        overscrollIdleTimer.restart()
    }

    function cancelScrollGesture() {
        pendingScrollOffset = -1
        cancelOverscroll()
    }

    onPresentationModeChanged: cancelScrollGesture()
    onControllerReadyChanged: {
        if (!controllerReady)
            cancelScrollGesture()
    }
    property Connections scrollLifecycle: Connections {
        target: root.panel
        function onActiveFocusChanged() {
            if (!root.panel.activeFocus && root.pendingPage)
                root.pendingScrollOffset = -1
        }
        function onVisibleChanged() {
            if (!root.panel.visible)
                root.cancelScrollGesture()
        }
        function onSessionChanged() { root.cancelScrollGesture() }
    }
    property Connections scrollPathLifecycle: Connections {
        target: root.controller
        function onCurrentPathChanged() { root.cancelScrollGesture() }
        function onCurrentIndexChanged() { root.pendingScrollOffset = -1 }
    }

    function densityChangeRequested(mode, density, finalChange) {
        panel.densityChangeRequested(mode, density, finalChange)
    }
    function consoleWheelRequested(x, y, angleDeltaY, modifiers) {
        panel.consoleWheelRequested(x, y, angleDeltaY, modifiers)
    }
    function consoleMouseButtonRequested(x, y, button, down, modifiers) {
        panel.consoleMouseButtonRequested(x, y, button, down, modifiers)
    }
    function traceBenchmarkStage(stage, metadata) {
        panel.traceBenchmarkStage(stage, metadata)
    }
    function publishMetadataVisibleRange() {
        panel.publishMetadataVisibleRange()
    }
    function resetGridPageLattice() {
        panel.resetGridPageLattice()
    }
    function resetMasonryPageSequence() {
        panel.resetMasonryPageSequence()
    }
    function cancelCursorChromeTransition() {
        panel.cancelCursorChromeTransition()
    }
    function ensureCurrentVisible(animate, direction) {
        panel.ensureCurrentVisible(animate, direction)
    }
    function resetCurrentItemCenter(index) {
        panel.resetCurrentItemCenter(index)
    }

    function nativePresentationMode() {
        switch (presentationMode) {
        case "columns": return GalleryViewportItem.Columns
        case "details": return GalleryViewportItem.Details
        case "grid": return GalleryViewportItem.Grid
        case "icons": return GalleryViewportItem.Icons
        default: return GalleryViewportItem.Masonry
        }
    }

    function minimumDensity() {
        if (presentationMode === "columns" || presentationMode === "details")
            return 22
        if (presentationMode === "grid")
            return 96
        if (presentationMode === "icons")
            return 18
        return 30
    }

    function maximumDensity() {
        if (presentationMode === "columns" || presentationMode === "details")
            return 216
        if (presentationMode === "grid")
            return 320
        if (presentationMode === "icons")
            return 256
        return 500
    }

    function noteDensityChanged(finalChange) {
        resetGridPageLattice()
        resetMasonryPageSequence()
        densityChangeRequested(presentationMode, galleryLayout.density,
                               Boolean(finalChange))
        if (finalChange)
            densityCommitTimer.stop()
        else
            densityCommitTimer.restart()
    }

    function changeDensity(change) {
        viewportUpdateTimer.stop()
        viewportUpdatePendingAfterScroll = false
        viewportUpdateEnsuresCursor = false
        viewportUpdateSuppressAnimation = false
        densityViewportTransaction = true
        try {
            change()
        } finally {
            densityViewportTransaction = false
        }
        if (controller) {
            controller.panelScrollOffset = galleryLayout.contentY
            controller.panelViewportCursorEntryId =
                    controller.cursorEntryId
        }
    }


    function keyboardAlignedContentY(value, direction) {
        const revealDirection = Number(direction)
        const target = Number(value)
        if (!Number.isFinite(target)
                || !Number.isFinite(revealDirection)
                || revealDirection === 0)
            return value

        const epsilon = 0.000001
        if (presentationMode === "columns") {
            const columnWidth = Number(galleryLayout.columnStride())
            if (!(columnWidth > 0))
                return value
            const coordinate = target / columnWidth
            const column = revealDirection < 0
                    ? Math.floor(coordinate + epsilon)
                    : Math.ceil(coordinate - epsilon)
            return column * columnWidth
        }

        if (presentationMode === "details")
            return galleryLayout.alignedDetailsOffset(target, revealDirection)
        return value
    }

    function animatePanelScrollTo(targetY, quickScroll, keyboardReveal,
                                  keyboardRevealDirection, page) {
        cancelScrollGesture()
        if (!keyboardReveal)
            cancelCursorChromeTransition()
        // An embedded session can queue a zero-delay offset restoration while
        // its initial catalog/layout settles.  Once the user scrolls, that
        // stale restore must not stop the original MasonryMode animation and
        // snap back to the pre-gesture offset.
        viewportUpdateTimer.stop()
        viewportUpdateEnsuresCursor = false
        viewportUpdateSuppressAnimation = false
        viewportUpdatePendingAfterScroll = false
        const viewportExtent = presentationMode === "columns"
                ? galleryLayout.width : galleryLayout.height
        const maximum = Math.max(
                    0, galleryLayout.contentHeight - viewportExtent)
        let target = Number(targetY)
        if (keyboardReveal)
            target = keyboardAlignedContentY(target,
                                              keyboardRevealDirection)
        target = Math.max(0, Math.min(maximum, target))
        const compactRows = presentationMode === "columns"
                || presentationMode === "details"
        if (quickScroll || (compactRows && keyboardReveal)) {
            // Keyboard/path placement in compact rows remains an immediate
            // reveal. Precision trackpad deltas already include OS momentum:
            // apply them without restarting a sub-frame animation. At reduced
            // frame rates repeated restarts otherwise postpone visible motion.
            setPanelContentY(target, true)
            return target
        }
        panel.motionController.retargetingScroll = panelScrollAnimation.running
        try {
            panelScrollAnimation.from = galleryLayout.contentY
            panelScrollAnimation.to = target
            panelScrollAnimation.duration = 150
            if (page)
                panel.motionController.restartPageScroll()
            else
                panel.motionController.restartScroll()
        } finally {
            panel.motionController.retargetingScroll = false
        }
        return target
    }

    function scrollBy(deltaY, quickScroll, keyboardReveal,
                      keyboardRevealDirection) {
        const plannedContentY = !quickScroll && panelScrollAnimation.running
                ? panelScrollAnimation.to : galleryLayout.contentY
        return animatePanelScrollTo(plannedContentY + deltaY,
                                    quickScroll, keyboardReveal,
                                    keyboardRevealDirection)
    }

    function handlePanelMiddlePress(x, y, modifiers) {
        cancelOverscroll()
        if (mouseWheelMode === "console") {
            consoleMouseButtonRequested(x, y, Qt.MiddleButton, true,
                                        modifiers)
            return
        }
        if (scrollingMode) {
            pointerLayer.endAutoScroll()
        } else {
            resetGridPageLattice()
            resetMasonryPageSequence()
            cancelCursorChromeTransition()
            // A wheel step may still be easing toward its endpoint. The
            // middle gesture owns contentY exclusively once it starts.
            panelScrollAnimation.stop()
            pointerLayer.startAutoScroll()
        }
    }

    function stepDensity(zoomIn) {
        if (!densityAdjustmentEnabled)
            return false
        const previousDensity = galleryLayout.density
        cancelCursorChromeTransition()
        changeDensity(function() {
            if (zoomIn)
                galleryLayout.zoomIn()
            else
                galleryLayout.zoomOut()
        })
        if (previousDensity === galleryLayout.density)
            return false
        noteDensityChanged(false)
        return true
    }

    function resetDensity(value) {
        if (!densityAdjustmentEnabled)
            return false
        const target = Math.min(maximumDensity(), Math.max(minimumDensity(),
            Number(value)))
        if (!Number.isFinite(target) || target === galleryLayout.density)
            return false
        cancelCursorChromeTransition()
        changeDensity(function() { galleryLayout.density = target })
        galleryLayout.reReadAndDecodeThumbnails()
        noteDensityChanged(true)
        return true
    }

    function handlePanelMiddleRelease(x, y, modifiers) {
        if (mouseWheelMode === "console") {
            consoleMouseButtonRequested(x, y, Qt.MiddleButton, false,
                                        modifiers)
            return
        }
        // A release after the pointer actually moved ends the gesture. A
        // stationary middle click deliberately leaves auto-scroll armed,
        // exactly like the original MasonryMode toggle.
        if (scrollingStarted)
            pointerLayer.endAutoScroll()
    }

    function handlePanelWheel(pixelDeltaY, angleDeltaY, modifiers,
                              pixelDeltaX, angleDeltaX, phase) {
        const macPlatform = Qt.platform.os === "osx"
        if (macPlatform) {
            if (phase === Qt.ScrollUpdate) {
                suppressTouchpadMomentum = false
                // Direct finger ownership starts even on a zero-delta update.
                // Stop without clamping: the next delta uses the visible pose.
                overscrollReturnAnimation.stop()
                overscrollIdleTimer.interval = 500
                overscrollIdleTimer.restart()
            }
            if (phase === Qt.ScrollBegin) {
                // Freeze immediately on contact. Cocoa also emits Begin for
                // momentum, so retain the old stream's suppression until the
                // following Update/Momentum resolves ownership. Pause/resume
                // preserves the spring's progress for an inertial Begin.
                if (overscrollReturnAnimation.running
                        && !overscrollReturnAnimation.paused)
                    overscrollReturnAnimation.pause()
                overscrollIdleTimer.interval = 500
                overscrollIdleTimer.restart()
                if (suppressTouchpadMomentum)
                    return true
                overscrollReturnAnimation.stop()
            }
            if (phase === Qt.ScrollEnd && galleryLayout.overscrollLimit > 0) {
                releaseOverscroll()
                return true
            }
            if (phase === Qt.ScrollMomentum) {
                if (suppressTouchpadMomentum) {
                    if (overscrollReturnAnimation.paused)
                        overscrollReturnAnimation.resume()
                    return true
                }
                // Some native sequences go straight from finger updates to
                // momentum without a separate Qt ScrollEnd. Do not let that
                // first inertial packet pull an already-stretched edge again.
                if (galleryLayout.contentY < 0
                        || galleryLayout.contentY > maximumScrollOffset()) {
                    releaseOverscroll()
                    return true
                }
            }
        }
        const preciseScroll = macPlatform
                && (Number(pixelDeltaY || 0) !== 0
                    || Number(pixelDeltaX || 0) !== 0)
        const verticalDelta = preciseScroll
                ? Number(pixelDeltaY || 0) : Number(angleDeltaY || 0)
        const horizontalDelta = preciseScroll
                ? Number(pixelDeltaX || 0) : Number(angleDeltaX || 0)
        // Trackpads report a real horizontal axis. In Columns it is the
        // authoritative gesture; Y remains a fallback for mouse wheels that
        // have no horizontal wheel. Do not add both axes for diagonal input.
        const delta = presentationMode === "columns" && horizontalDelta !== 0
                ? horizontalDelta : verticalDelta
        if (delta === 0)
            return macPlatform && phase === Qt.ScrollBegin
        if (scrollingMode)
            pointerLayer.endAutoScroll()
        if (modifiers & Qt.ControlModifier) {
            if (densityAdjustmentEnabled)
                stepDensity(delta > 0)
        } else {
            cancelCursorChromeTransition()
            // Columns consumes the vertical wheel/trackpad gesture as
            // horizontal movement through its column-major strip.
            if (preciseScroll && phase !== Qt.NoScrollPhase)
                scrollTouchpadBy(-delta, phase)
            else
                scrollBy(-delta, preciseScroll)
            if (panel.benchmarkTracingEnabled)
                traceBenchmarkStage("[FIX:precise-trackpad-scroll]", {
                    precise: preciseScroll, delta: delta,
                    contentY: galleryLayout.contentY
                })
        }
        return true
    }

    onMouseWheelModeChanged: {
        cancelOverscroll()
        if (mouseWheelMode !== "gui" && scrollingMode)
            pointerLayer.endAutoScroll()
    }

    onScrollingModeChanged: {
        if (scrollingMode) {
            // The pointer gesture supersedes any queued initial restoration.
            viewportUpdateTimer.stop()
            viewportUpdateEnsuresCursor = false
            viewportUpdateSuppressAnimation = false
            viewportUpdatePendingAfterScroll = false
        } else if (controller) {
            controller.panelScrollOffset = galleryLayout.contentY
            controller.panelViewportCursorEntryId = controller.cursorEntryId
            if (viewportUpdatePendingAfterScroll) {
                const ensureCursor = viewportUpdateEnsuresCursor
                viewportUpdatePendingAfterScroll = false
                viewportUpdateEnsuresCursor = false
                scheduleViewportUpdate(ensureCursor)
            }
        }
    }

    function beginThumbnailPinch() {
        if (!densityAdjustmentEnabled)
            return false
        cancelCursorChromeTransition()
        thumbnailPinchStartHeight = galleryLayout.density
        return true
    }

    function updateThumbnailPinch(scale) {
        if (!densityAdjustmentEnabled)
            return false
        if (thumbnailPinchStartHeight <= 0)
            beginThumbnailPinch()
        changeDensity(function() {
            galleryLayout.density = Math.min(
                        maximumDensity(), Math.max(minimumDensity(),
                        thumbnailPinchStartHeight * scale))
        })
        noteDensityChanged(false)
        return true
    }

    function finishThumbnailPinch() {
        if (!densityAdjustmentEnabled) {
            thumbnailPinchStartHeight = 0
            return false
        }
        if (thumbnailPinchStartHeight > 0
                && thumbnailPinchStartHeight !== galleryLayout.density) {
            galleryLayout.reReadAndDecodeThumbnails()
            noteDensityChanged(true)
        }
        thumbnailPinchStartHeight = 0
        return true
    }

    // Keep the current files and cursor painted until the requested rows
    // exist. A page key also has a cursor to commit at that destination.
    property real pendingScrollOffset: -1
    property var pendingPage: null
    onPendingScrollOffsetChanged: {
        // A cancelled drag can leave the viewport at exactly the old offset,
        // with no visibleIndexesChanged signal to restore its demand.
        if (pendingScrollOffset < 0) {
            pendingPage = null
            Qt.callLater(panel.publishMetadataVisibleRange)
        }
    }
    property Connections pendingScrollRows: Connections {
        target: root.pendingScrollOffset >= 0 ? root.galleryLayout.model : null
        function onDataChanged() {
            // Finish the host's page transaction before reporting a new range.
            Qt.callLater(root.resumeScroll)
        }
        function onModelAboutToBeReset() { root.pendingScrollOffset = -1 }
        function onLayoutAboutToBeChanged() { root.pendingScrollOffset = -1 }
    }

    function resumeScroll() {
        if (pendingScrollOffset < 0)
            return
        if (pendingPage)
            panel.navigationController.presentPage(pendingPage)
        else
            seekScrollBar(pendingScrollOffset)
    }

    function waitForRows(value, page) {
        if (!panel.waitForScrollRows)
            return false
        const missing = galleryLayout.missingScrollRows(value)
        if (missing.x < 0)
            return false
        cancelOverscroll()
        viewportUpdateTimer.stop()
        suppressScrollAnimationPersistence = true
        panelScrollAnimation.stop()
        suppressScrollAnimationPersistence = false
        pendingPage = page
        pendingScrollOffset = value
        panel.metadataVisibleRangeChanged(missing.x, missing.y)
        return true
    }

    function seekScrollBar(value) {
        if (!waitForRows(value, null))
            setPanelContentY(value, true)
    }

    function setPanelContentY(value, persist, allowOverscroll) {
        if (!allowOverscroll)
            cancelOverscroll()
        resetGridPageLattice()
        resetMasonryPageSequence()
        cancelCursorChromeTransition()
        suppressScrollAnimationPersistence = true
        panelScrollAnimation.stop()
        suppressScrollAnimationPersistence = false
        restoringScrollOffset = true
        galleryLayout.contentY = value
        pendingScrollOffset = -1
        restoringScrollOffset = false
        if (persist && controller) {
            controller.panelScrollOffset = Math.max(0, Math.min(
                maximumScrollOffset(), galleryLayout.contentY))
            controller.panelViewportCursorEntryId = controller.cursorEntryId
        }
    }

    function beginPresentationSwitch() {
        // Set this before the native presentationMode binding changes so the
        // very first rewrap cannot inherit an old BrickItem animation.
        if (!presentationSwitchPending && controllerReady
                && controller.currentIndex >= 0) {
            const geometry = galleryLayout.indexGeometry(
                        controller.currentIndex)
            presentationSwitchCursorViewportY =
                    geometry.width > 0 && geometry.height > 0
                    ? geometry.y - galleryLayout.contentY : Number.NaN
        }
        presentationSwitchPending = true
        viewportUpdateTimer.stop()
        viewportUpdatePendingAfterScroll = false
        viewportUpdateEnsuresCursor = false
        viewportUpdateSuppressAnimation = false
        suppressScrollAnimationPersistence = true
        panelScrollAnimation.stop()
        suppressScrollAnimationPersistence = false
        cursorChromeGeometryAnimation.stop()
        cancelCursorChromeTransition()
    }

    // Embedders may own presentation chrome (for example f4's Details
    // header) outside this component. Bracket the complete semantic update so
    // native mode, density, insets and the resulting anchored viewport size
    // produce one layout revision and one paintable state.
    function beginPresentationStateUpdate(switchingMode) {
        if (switchingMode) {
            beginPresentationSwitch()
            presentationStateHidesLayout = true
            presentationLayoutHidden = true
        }
        presentationStateUpdateDepth += 1
        galleryLayout.beginLayoutUpdate()
    }

    function persistCommittedViewport() {
        if (presentationStateUpdateDepth > 0 || presentationSwitchPending
                || pathViewportPlacementPending || !controllerReady)
            return false
        const geometry = galleryLayout.indexGeometry(controller.currentIndex)
        const horizontal = presentationMode === "columns"
        const leading = horizontal ? geometry.x : geometry.y
        const trailing = leading + (horizontal ? geometry.width
                                               : geometry.height)
        const viewportLeading = galleryLayout.contentY
        const viewportTrailing = viewportLeading
                + (horizontal ? galleryLayout.columnViewportWidth() : galleryLayout.height)
        const cursorVisible = geometry.width > 0 && geometry.height > 0
                && leading < viewportTrailing && trailing > viewportLeading
        // A rewrap during Loader construction can precede cursor placement.
        // An off-screen cursor is intentional only if this viewport was
        // saved for that same cursor. Otherwise leave the restore queued.
        if (!cursorVisible && (!controller.panelViewportStateAvailable
                || controller.panelViewportCursorEntryId !== controller.cursorEntryId))
            return false
        // contentYChanged is emitted before densityChanged at the end of a
        // native fixed-layout commit. Cancel the restore queued by that first
        // signal and publish the final semantic viewport instead of letting
        // it snap back to the pre-zoom offset on the next event turn.
        viewportUpdateTimer.stop()
        viewportUpdatePendingAfterScroll = false
        controller.panelScrollOffset = galleryLayout.contentY
        controller.panelViewportCursorEntryId = controller.cursorEntryId
        return true
    }

    function densityLayoutCommitted() {
        persistCommittedViewport()
    }

    function completePresentationSwitch() {
        // This is called only from the closing edge of the same synchronous
        // layout transaction, so there is no stale timer invocation to guard
        // against. Enum bindings can settle after the native setter returns;
        // requiring that redundant comparison left the transaction latched.
        if (!presentationSwitchPending)
            return false
        presentationSwitchPending = false
        viewportUpdateTimer.stop()
        viewportUpdatePendingAfterScroll = false
        viewportUpdateEnsuresCursor = false
        viewportUpdateSuppressAnimation = false
        presentationSwitchCursorViewportY = Number.NaN
        panel.visualCursorIndex = controllerReady
                ? controller.currentIndex : -1
        panel.pendingVisualCursorIndex = -1
        resetCurrentItemCenter(panel.visualCursorIndex)
        return true
    }

    function endPresentationStateUpdate(publishVisibleRange) {
        galleryLayout.endLayoutUpdate()
        if (presentationStateUpdateDepth > 0)
            presentationStateUpdateDepth -= 1
        if (presentationStateUpdateDepth > 0)
            return
        // GalleryViewportItem computes target geometry and the final semantic
        // cursor-aligned offset while its delegate commit is deferred. Finish
        // the transaction synchronously; an event-loop timer here used to
        // expose and materialize an obsolete intermediate viewport.
        completePresentationSwitch()
        if (presentationStateHidesLayout) {
            presentationStateHidesLayout = false
            presentationLayoutHidden = false
        }
        persistCommittedViewport()
        // updateViewportIndexSets() emits visibleIndexesChanged whenever the
        // published range really changes. Its handler above is the one
        // authoritative metadata notification; sending it again here doubled
        // the synchronous QML/C++ work for every presentation switch.
    }

    function restoreScrollOffset() {
        if (!controllerReady || galleryLayout.contentHeight <= 0)
            return false
        const maximum = Math.max(0, galleryLayout.contentHeight
                                 - (presentationMode === "columns"
                                    ? galleryLayout.width
                                    : galleryLayout.height))
        const target = Math.max(
                    0, Math.min(maximum, controller.panelScrollOffset))
        setPanelContentY(target, false)
        return target > 0
    }

    function restoreScrollOrEnsureCursor() {
        if (!controllerReady)
            return
        const viewportCursor = controller.panelViewportCursorEntryId || ""
        if (viewportCursor !== "") {
            if (viewportCursor !== controller.cursorEntryId) {
                // The Gallery Loader is being recreated after the cursor moved
                // in another f4 presentation. Mirror standalone
                // loadSavedState(): reveal the authoritative cursor in the
                // first rendered frame, without making the old viewport
                // animate down to it.
                // As with a search result, restoring a different cursor has
                // no arrow direction. Reveal it at a whole Details row.
                ensureCurrentVisible(false, 0)
            } else {
                // Zero is a real saved viewport, not a sentinel for "missing".
                // In particular, a user may scroll to the top while keeping a
                // cursor farther down, then temporarily hide the panel. Do not
                // replace that deliberate viewport with a cursor reveal when
                // the host makes the same live panel visible again (or an
                // embedder has to recreate it).
                restoreScrollOffset()
            }
            return
        }
        if (!restoreScrollOffset()) {
            // First entry into Gallery has no saved viewport either. Initial
            // positioning is restoration, not user navigation, and therefore
            // must be instantaneous.
            ensureCurrentVisible(false, 0)
        } else if (viewportCursor === "") {
            // Adopt legacy/programmatically supplied offsets so a later
            // cursor change while this Loader is absent can be detected.
            controller.panelViewportCursorEntryId = controller.cursorEntryId
        }
    }

    function centerCurrentForPathChange() {
        traceBenchmarkStage("placement.center.attempt", {})
        if (!pathViewportPlacementPending || !controllerReady) {
            traceBenchmarkStage("placement.center.result", {
                "success": false,
                "reason": !controllerReady
                          ? "missing-controller-backend" : "not-pending"
            })
            return false
        }
        if (galleryLayout.count === 0) {
            pathViewportPlacementTimer.stop()
            pathViewportPlacementPending = false
            traceBenchmarkStage("placement.center.result", {
                "success": true,
                "reason": "empty-catalog"
            })
            return true
        }
        const index = controller.currentIndex
        if (index < 0 || index >= galleryLayout.count
                || galleryLayout.height <= 0) {
            traceBenchmarkStage("placement.center.result", {
                "success": false,
                "reason": "waiting-for-index-or-viewport"
            })
            return false
        }
        const geometry = galleryLayout.indexGeometry(index)
        if (geometry.width <= 0 || geometry.height <= 0) {
            traceBenchmarkStage("placement.center.result", {
                "success": false,
                "reason": "waiting-for-geometry"
            })
            return false
        }
        const horizontal = presentationMode === "columns"
        const viewportExtent = horizontal
                ? galleryLayout.columnViewportWidth() : galleryLayout.height
        const itemCenter = horizontal
                ? geometry.x + geometry.width / 2
                : geometry.y + geometry.height / 2
        const target = galleryLayout.pathViewportOffset(itemCenter - viewportExtent / 2, index)
        setPanelContentY(target, true)
        pathViewportPlacementTimer.stop()
        pathViewportPlacementPending = false
        panel.visualCursorIndex = index
        panel.pendingVisualCursorIndex = -1
        resetCurrentItemCenter(index)
        traceBenchmarkStage("placement.center.result", {
            "success": Math.abs(galleryLayout.contentY - target) <= 0.51,
            "reason": "centered",
            "requestedContentY": target,
            "appliedContentY": galleryLayout.contentY
        })
        return true
    }

    function restoreRememberedViewportForPathChange() {
        if (!pathViewportPlacementPending || !controllerReady
                || !pathViewportCatalogReady
                || !controller.panelViewportStateAvailable)
            return false
        if (galleryLayout.height <= 0)
            return false
        const target = galleryLayout.pathViewportOffset(controller.panelScrollOffset, controller.currentIndex)
        setPanelContentY(target, false)
        // A subsequent layout reset restores the stored offset again. Keep
        // its cursor identity until that pass has checked for a new cursor.
        if (presentationMode === "details")
            controller.panelScrollOffset = target
        pathViewportPlacementTimer.stop()
        pathViewportPlacementPending = false
        panel.visualCursorIndex = controller.currentIndex
        panel.pendingVisualCursorIndex = -1
        resetCurrentItemCenter(panel.visualCursorIndex)
        traceBenchmarkStage("placement.center.result", {
            "success": true,
            "reason": "restored-path-viewport",
            "requestedContentY": target,
            "appliedContentY": galleryLayout.contentY
        })
        return true
    }

    function placeViewportForPathChange() {
        // Catalog/path signals may arrive inside the host's atomic
        // presentation transaction. Geometry is intentionally not committed
        // until endPresentationStateUpdate(), so placing against it here would
        // materialize an obsolete delegate window and then do the work again.
        if (presentationStateUpdateDepth > 0)
            return false
        if (!pathViewportCatalogReady)
            return false
        if (restoreRememberedViewportForPathChange())
            return true
        return centerCurrentForPathChange()
    }

    function schedulePathViewportPlacement(reason) {
        if (pathViewportPlacementPending) {
            traceBenchmarkStage("placement.timer.scheduled", {
                "reason": String(reason || "unspecified")
            })
            pathViewportPlacementTimer.restart()
        } else {
            traceBenchmarkStage("placement.timer.skipped", {
                "reason": String(reason || "not-pending")
            })
        }
    }


    function scheduleViewportUpdate(ensureCursor) {
        if (ensureCursor)
            viewportUpdateEnsuresCursor = true
        // Catalog metadata may settle during wheel or middle-button motion.
        // Defer the resulting restore/ensure pass until the animation has
        // persisted its destination; running it now would call
        // setPanelContentY(), stop the animation, and snap to the old offset.
        if (panelScrollAnimation.running || scrollingMode) {
            viewportUpdatePendingAfterScroll = true
            return
        }
        viewportUpdateTimer.restart()
    }
}
