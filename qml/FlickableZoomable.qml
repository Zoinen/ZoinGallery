pragma ComponentBehavior: Bound
import QtQuick

import QtQuick.Layouts
import QtQuick.Controls

ViewerViewportGestures {
    id: flickableArea

    viewport: flickableArea
    gestureImage: viewerImage
    viewportFrameAnimation: frameAnimation

    property var viewerModel: null
    property var sourceMasonry: null

    // All application state is explicit, so embedders need no dynamic root.
    property bool active: true
    property real devicePixelRatio: 1.0
    // Host-owned transform values invalidate the final scene-space correction.
    property real pixelAlignmentRevision: 0
    property bool externalTransformMoving: false
    // Presentation flights only; pan/zoom must retain the quality filter.
    property bool hardwareSampling: false
    property bool sphericTextureMipmapsEnabled: false
    property real topInset: 0
    property bool checkerboardEnabled: false
    property GalleryThemePalette scrollBarTheme: GalleryThemePalette {}
    signal vectorLoadFailed(url source)
    signal vectorSourcePrepared(url source)
    signal vectorSourcePresented(url source)
    property bool vectorMode: false
    property bool simpleSourceIsVector: false
    property url simpleSource: ""
    property int simpleSourceIndex: -1
    property size simpleSourceOriginalSize: Qt.size(0, 0)
    property int appliedSimpleSourceIndex: -1
    property bool simpleSourceMetadataKnown: false
    property bool sourceSizeFallbackPending: false
    // Gallery video is presented by the same image layer and transform as
    // still images. The player supplies only its current frame texture and
    // poster Image; input, zoom, pan, rotation, and resampling stay here.
    property bool nearestNeighbor: false
    property bool videoMode: false
    property bool imageHdrEnabled: true
    property QtObject hdrImageSession: null
    property int hdrImageIndex: -1
    property int hdrNeighborIndex: -1
    property list<int> hdrFitPrefetchRows
    property string hdrImageRevision: ""
    property bool pagedImage: false
    property var videoFrameSource: null
    property var videoPosterImage: null
    property bool videoDisplayFailed: false

    property alias image: viewerImage
    readonly property alias viewerImageBase: viewerImage.baseImage
    readonly property alias viewerImage2: viewerImage.nativeImage
    readonly property alias viewerImageCrop: viewerImage.cropImage
    readonly property alias viewerImageShader: viewerImage.shader
    readonly property alias unrotatedContent: viewerImage.unrotatedContent
    readonly property alias vbar: viewportMotion.verticalBar
    readonly property alias hbar: viewportMotion.horizontalBar
    readonly property alias viewportAnimation: viewportMotion.animation
    readonly property alias zoomAnimation: viewportMotion.zoomAnimation
    readonly property alias xAnimation: viewportMotion.xAnimation
    readonly property alias yAnimation: viewportMotion.yAnimation
    property var textureSource: sphericTextureMipmapsEnabled
                                && viewerImage2.status === Image.Ready
                                ? viewerImage2 : viewerImageShader.imageSource
    property size originalSize
    property int rotationMode: 0
    property bool animateRotation: false
    property size effectiveOriginalSize: (rotationMode % 2 === 1) ? Qt.size(originalSize.height, originalSize.width) : originalSize

    property real animatedEffectiveWidth: effectiveOriginalSize.width
    onAnimatedEffectiveWidthChanged: {
        if (isRotating) updatePinnedPosition()
    }
    Behavior on animatedEffectiveWidth {
        enabled: animateRotation && zoomFitView
        NumberAnimation { duration: animationDuration; easing.type: Easing.InOutQuad }
    }

    property real animatedEffectiveHeight: effectiveOriginalSize.height
    onAnimatedEffectiveHeightChanged: {
        if (isRotating) updatePinnedPosition()
    }
    Behavior on animatedEffectiveHeight {
        enabled: animateRotation && zoomFitView
        NumberAnimation { duration: animationDuration; easing.type: Easing.InOutQuad }
    }

    onZoomScaleChanged: {
        if (isRotating) updatePinnedPosition()
    }

    NumberAnimation {
        id: rotationZoomAnimation
        target: flickableArea
        property: "zoomScale"
        easing.type: Easing.InOutQuad
    }

    property bool zoomFitView: true
    readonly property bool panCoasting: viewportAnimation.panRunning
    readonly property bool viewportAnimationRunning: viewportAnimation.running
    property bool pinchZoomEnabled: true
    property real pinchZoomOutToThumbnailsStartScaleDistanceRatio: 0.36
    property real pinchZoomOutToThumbnailsScaleDistanceRatio: 0.90

    property bool imageTextureReady: vectorMode ? image.vectorReady : videoMode
        ? ((videoFrameSource && videoFrameSource.hasFrame)
           || (videoPosterImage && videoPosterImage.status === Image.Ready)
           || (!videoDisplayFailed && viewerImageBase.status === Image.Ready
               && viewerImageBase.implicitWidth > 1
               && viewerImageBase.implicitHeight > 1))
        : ((viewerImage2.status === Image.Ready && viewerImage2.implicitWidth > 1 && viewerImage2.implicitHeight > 1)
           || (viewerImage2.status !== Image.Ready && viewerImageBase.status === Image.Ready
               && viewerImageBase.implicitWidth > 1 && viewerImageBase.implicitHeight > 1))

    property real zoomScale: 1.5
    readonly property real targetZoomScale: zoomAnimation.to
    readonly property bool zoomScrollingAnimationRunning: frameAnimation.running
    readonly property real minZoomScale: 0.005
    readonly property real maxZoomScale: 128
    property int animationDuration
    property bool debugWheelZoom: false

    property real imagePressedX: 0
    property real imagePressedY: 0

    property bool forceShowScrollBars: false
    property bool hideVerticalScrollBar: false
    property bool directPanActive: false
    property bool directPinchActive: false
    readonly property bool directTouchActive: directPanActive || directPinchActive
    function directPanBy(delta: point) {
        directPanActive = true
        panBy(delta.x, delta.y, false)
    }

    property real directPinchStartDistance: 0

    function directPinchSample(first: point, second: point) {
        const centerX = (first.x + second.x) / 2
        const centerY = (first.y + second.y) / 2
        const distance = Math.hypot(first.x - second.x, first.y - second.y)
        if (!directPinchActive) {
            if (distance < 1)
                return
            directPinchActive = true
            if (wheelPanActive)
                cancelWheelPan()
            directPanActive = false
            directPinchStartDistance = distance
            beginPinchZoom(centerX, centerY)
        } else {
            pinchStartCenterX = centerX
            pinchStartCenterY = centerY
            updatePinchZoom(distance / directPinchStartDistance)
        }
    }

    function endDirectTouch(velocity: point) {
        if (directPinchActive) {
            directPinchActive = false
            finishPinchZoom()
        } else if (directPanActive) {
            directPanActive = false
            cancelWheelPan()
            if (Math.hypot(velocity.x, velocity.y) > 20)
                startTouchCoast(velocity.x, velocity.y)
            else
                settlePan()
        }
    }

    property bool pinchZoomActive: false
    readonly property bool directManipulationActive: pinchZoomActive
                                                     || wheelPanActive
                                                     || hbar.pressed
                                                     || vbar.pressed
    property bool dragZoomActive: directManipulationActive
                                  || viewportAnimation.running
    property bool scrollBarsVisible: (hbar.hovered || hbar.pressed ||
            (!hideVerticalScrollBar && (vbar.hovered || vbar.pressed)) ||
            dragZoomActive || frameAnimation.running || forceShowScrollBars) && !zoomFitView

    property bool fitToHeight: effectiveOriginalSize.width / effectiveOriginalSize.height <= flickableArea.width / flickableArea.height
    property real scrollBarsRightMargin: 0

    signal clicked
    signal closeRequested
    signal middleClickRequested

    onScrollBarsVisibleChanged: {
        if (scrollBarsVisible) {
            delayedScrollbarHiding.stop()
            scrollBarHidingAnimation.stop()
            hbar.opacity = 1
            if (!hideVerticalScrollBar) {
                vbar.opacity = 1
            }
        }
        else {
            delayedScrollbarHiding.start()
        }
    }

    onHideVerticalScrollBarChanged: {
        if (hideVerticalScrollBar) {
            vbar.opacity = 0
        }
    }

    Timer {
        id: delayedScrollbarHiding

        interval: 500

        onTriggered: scrollBarHidingAnimation.start()
    }

    NumberAnimation {
        id: scrollBarHidingAnimation
        targets: [hbar, vbar]
        property: "opacity"
        to: 0
        duration: 500
        easing.type: Easing.OutSine
    }


    property var wheelPanVelocityHistoryX: []
    property var wheelPanVelocityHistoryY: []
    property int wheelPanHistorySize: 5
    property real wheelPanLastTime: 0
    property bool wheelPanActive: false

    property real infiniteMoveSpeed: 1.4
    property real infiniteZoomSpeed: 2.5
    property real pinchStartZoomScale: 1
    property real pinchStartImagePointX: 0
    property real pinchStartImagePointY: 0
    property real pinchStartCenterX: 0
    property real pinchStartCenterY: 0
    property bool pinchZoomOutToThumbnailsActive: false
    property real pinchZoomOutToThumbnailsProgress: 0

    signal pinchZoomOutToThumbnailsProgressed(real progress)
    signal pinchZoomOutToThumbnailsFinished(bool commit)

    property size previousViewportSize: Qt.size(0, 0)
    function resizeViewport() {
        const oldWidth = previousViewportSize.width
        const oldHeight = previousViewportSize.height
        previousViewportSize = Qt.size(width, height)
        if (zoomFitView) {
            zoomToFit(true)
        } else if (oldWidth > 0 && oldHeight > 0 && width > 0 && height > 0) {
            // Preserve the image point underneath the viewport center. Bounds
            // still win when a larger window exposes an entire image axis.
            setViewport(zoomScale, viewerImage.x + (width - oldWidth) / 2,
                        viewerImage.y + (height - oldHeight) / 2)
        }
    }
    onWidthChanged: resizeViewport()
    onHeightChanged: resizeViewport()

    FrameAnimation {
        id: frameAnimation
        running: false

        property real x: 0
        property real y: 0
        property real scale: 0

        onTriggered: {
            let sourceZoom = zoomScale
            let targetZoom = Math.max(minZoomScale, Math.min(maxZoomScale, zoomScale * (1 + scale * frameTime * infiniteZoomSpeed)))
            let targetX = flickableArea.width / 2 - ((flickableArea.width / 2 - viewerImage.x) / sourceZoom) * targetZoom +
                          x * infiniteMoveSpeed * frameTime * 1000
            let targetY = flickableArea.height / 2 - ((flickableArea.height / 2 - viewerImage.y) / sourceZoom) * targetZoom +
                          y * infiniteMoveSpeed * frameTime * 1000

            zoomScale = targetZoom
            zoomAnimation.to = zoomScale

            targetX = fitViewerImageInViewportBoundsX(targetX)
            targetY = fitViewerImageInViewportBoundsY(targetY)

            imagePressedX = imagePressedX / zoomScale * sourceZoom + (viewerImage.x - targetX) / zoomScale
            imagePressedY = imagePressedY / zoomScale * sourceZoom + (viewerImage.y - targetY) / zoomScale

            viewerImage.x = targetX
            viewerImage.y = targetY

            // console.log(frameTime)
        }
    }

    function startZoomScrollingAnimation(x, y, scale) {
        // Releasing a key (or changing modifiers with no motion key held)
        // ends continuous motion, not an independent discrete zoom transition.
        if (!x && !y && !scale) {
            stopZoomScrollingAnimation()
            return
        }
        zoomFitView = false
        viewportAnimation.stop()

        frameAnimation.x = x
        frameAnimation.y = y
        frameAnimation.scale = scale
        frameAnimation.running = x || y || scale
    }

    function stopZoomScrollingAnimation() {
        frameAnimation.x = 0
        frameAnimation.y = 0
        frameAnimation.scale = 0
        frameAnimation.stop()
    }

    onActiveChanged: {
        if (!active) {
            pinchZoomActive = false
            cancelWheelPan()
            viewportAnimation.stop()
            stopZoomScrollingAnimation()
        }
    }
    onVisibleChanged: {
        if (!visible) {
            pinchZoomActive = false
            cancelWheelPan()
            viewportAnimation.stop()
            stopZoomScrollingAnimation()
        }
    }
    Component.onDestruction: stopZoomScrollingAnimation()

    // ViewerWheelArea sits above this item so it can normalize trackpad
    // navigation. An ignored wheel event is not guaranteed to continue to a
    // lower sibling on every Qt Quick backend, so both input paths call this
    // single copy of ViewerMode's original zoom-wheel implementation.
    function handleZoomWheel(angleDeltaY, modifiers, buttons) {
        if (modifiers & Qt.AltModifier) {
            if (angleDeltaY !== 0)
                stepZoom(angleDeltaY > 0 ? 1 : -1, Boolean(buttons & Qt.LeftButton))
            return
        }
        if (modifiers !== Qt.ControlModifier && !(buttons & Qt.LeftButton))
            return

        let angleDelta = angleDeltaY * 1.1
        let delta = Math.abs(angleDelta / 100)
        if (angleDelta < 0)
            delta = 1 / delta

        zoomFitView = false

        zoomAnimation.to *= delta
        if (debugWheelZoom)
            console.debug("[FIX:wheel-zoom] delta", angleDeltaY,
                          "current", zoomScale, "target", targetZoomScale)
        if (modifiers === Qt.ControlModifier && !(buttons & Qt.LeftButton)) {
            xAnimation.to = flickableArea.width / 2
                    - ((flickableArea.width / 2 - viewerImage.x) / zoomScale)
                    * zoomAnimation.to
            yAnimation.to = flickableArea.height / 2
                    - ((flickableArea.height / 2 - viewerImage.y) / zoomScale)
                    * zoomAnimation.to
        } else {
            xAnimation.to = pointerLayer.mouseX
                    - imagePressedX * zoomAnimation.to
            yAnimation.to = pointerLayer.mouseY
                    - imagePressedY * zoomAnimation.to
        }

        xAnimation.duration = 100
        yAnimation.duration = 100
        zoomAnimation.duration = 100

        viewportAnimation.easing = Easing.OutSine
        viewportAnimation.restart()
    }

    function fitZoomScale() {
        if (effectiveOriginalSize.width <= 1 || effectiveOriginalSize.height <= 1) {
            return 1
        }

        return fitToHeight ? flickableArea.height / effectiveOriginalSize.height :
                             flickableArea.width / effectiveOriginalSize.width
    }

    function clampZoomScale(targetScale) {
        return Math.max(minZoomScale, Math.min(maxZoomScale, targetScale))
    }

    readonly property var discreteZoomLevels: [
        0x200, 0x300, 0x400, 0x600, 0x800, 0xC00, 0x1000,
        0x1800, 0x2000, 0x3000, 0x4000, 0x6000, 0x8000, 0xC000,
        0x10000, 0x18000, 0x20000, 0x30000, 0x40000, 0x60000,
        0x80000, 0xC0000, 0x100000, 0x180000, 0x200000,
        0x300000, 0x400000, 0x600000, 0x800000
    ]

    function stepZoom(direction, keepMousePosition) {
        const current = viewportAnimation.running ? targetZoomScale : zoomScale
        const levels = discreteZoomLevels
        for (let i = direction > 0 ? 0 : levels.length - 1;
             i >= 0 && i < levels.length; i += direction > 0 ? 1 : -1) {
            const scale = levels[i] / 65536
            if (direction > 0 ? scale > current + 1e-9 : scale < current - 1e-9) {
                zoomToScale(scale, keepMousePosition)
                return
            }
        }
    }

    function imageRectFittedInRect(targetRect) {
        if (effectiveOriginalSize.width <= 1 || effectiveOriginalSize.height <= 1 ||
                targetRect === undefined || targetRect.width <= 1 || targetRect.height <= 1) {
            return Qt.rect(0, 0, 0, 0)
        }

        let targetScale = effectiveOriginalSize.width / effectiveOriginalSize.height <= targetRect.width / targetRect.height ?
                targetRect.height / effectiveOriginalSize.height :
                targetRect.width / effectiveOriginalSize.width
        let targetWidth = effectiveOriginalSize.width * targetScale
        let targetHeight = effectiveOriginalSize.height * targetScale
        return Qt.rect(targetRect.x + (targetRect.width - targetWidth) / 2,
                       targetRect.y + (targetRect.height - targetHeight) / 2,
                       targetWidth,
                       targetHeight)
    }

    function setImageRect(targetRect) {
        if (effectiveOriginalSize.width <= 1 || effectiveOriginalSize.height <= 1 ||
                targetRect === undefined || targetRect.width <= 1 || targetRect.height <= 1) {
            return
        }

        viewportAnimation.stop()
        frameAnimation.running = false

        let targetScale = clampZoomScale(targetRect.width / effectiveOriginalSize.width)
        zoomFitView = false
        zoomScale = targetScale
        viewerImage.x = targetRect.x
        viewerImage.y = targetRect.y
        zoomAnimation.to = targetScale
        xAnimation.to = targetRect.x
        yAnimation.to = targetRect.y
    }

    function setViewport(targetScale, targetX, targetY) {
        if (effectiveOriginalSize.width <= 1 || effectiveOriginalSize.height <= 1) {
            return
        }

        viewportAnimation.stop()
        frameAnimation.running = false

        targetScale = clampZoomScale(targetScale)
        targetX = fitViewerImageInViewportBoundsX(targetX, targetScale)
        targetY = fitViewerImageInViewportBoundsY(targetY, targetScale)

        zoomFitView = false
        zoomScale = targetScale
        viewerImage.x = targetX
        viewerImage.y = targetY
        zoomAnimation.to = targetScale
        xAnimation.to = targetX
        yAnimation.to = targetY

        forceShowScrollBars = true
        forceShowScrollBars = false
    }

    function setZoomScaleAt(targetScale, centerX, centerY) {
        if (effectiveOriginalSize.width <= 1 || effectiveOriginalSize.height <= 1) {
            return
        }

        viewportAnimation.stop()
        frameAnimation.running = false

        targetScale = clampZoomScale(targetScale)
        let imagePointX = (centerX - viewerImage.x) / zoomScale
        let imagePointY = (centerY - viewerImage.y) / zoomScale
        let targetX = fitViewerImageInViewportBoundsX(centerX - imagePointX * targetScale, targetScale)
        let targetY = fitViewerImageInViewportBoundsY(centerY - imagePointY * targetScale, targetScale)

        zoomFitView = false
        zoomScale = targetScale
        viewerImage.x = targetX
        viewerImage.y = targetY
        zoomAnimation.to = targetScale
        xAnimation.to = targetX
        yAnimation.to = targetY

        forceShowScrollBars = true
        forceShowScrollBars = false
    }

    function zoomToScale(targetScale, keepMousePosition) {
        targetScale = clampZoomScale(targetScale)
        zoomAnimation.to = targetScale
        let targetX
        let targetY
        if (keepMousePosition) {
            targetX = pointerLayer.mouseX - (imagePressedX) * targetScale
            targetY = pointerLayer.mouseY - (imagePressedY) * targetScale
        }
        else {
            if (!viewportAnimation.running || viewportAnimation.panRunning) {
                imagePressedX = (flickableArea.width / 2 - viewerImage.x) / zoomScale
                imagePressedY = (flickableArea.height / 2 - viewerImage.y) / zoomScale
            }
            targetX = flickableArea.width / 2 - (imagePressedX) * targetScale
            targetY = flickableArea.height / 2 - (imagePressedY) * targetScale
        }

        xAnimation.to = fitViewerImageInViewportBoundsX(targetX, targetScale)
        yAnimation.to = fitViewerImageInViewportBoundsY(targetY, targetScale)

        xAnimation.duration = animationDuration
        yAnimation.duration = animationDuration
        zoomAnimation.duration = animationDuration

        viewportAnimation.easing = Easing.InOutQuad
        viewportAnimation.restart()

        zoomFitView = false
    }

    function zoomTo100(keepMousePosition) {
        zoomToScale(1, keepMousePosition)
    }

    function zoomToFit(skipAnimation) {
        // Preserve a Fit request made before metadata/base texture readiness.
        // The explicit tier handoff will apply it as soon as a usable source
        // size arrives.
        zoomFitView = true
        if (effectiveOriginalSize.width <= 1 || effectiveOriginalSize.height <= 1) {
            return
        }

        // Show scrollbars
        delayedScrollbarHiding.stop()
        scrollBarHidingAnimation.stop()
        hbar.opacity = 1
        vbar.opacity = 1

        let targetWidth = fitToHeight ? flickableArea.height * (effectiveOriginalSize.width / effectiveOriginalSize.height) :
                                                    flickableArea.width
        let targetHeight = fitToHeight ? flickableArea.height :
                                                     flickableArea.width / (effectiveOriginalSize.width / effectiveOriginalSize.height)

        const targetScale = fitToHeight
                ? flickableArea.height / effectiveOriginalSize.height
                : flickableArea.width / effectiveOriginalSize.width
        const targetX = flickableArea.width / 2 - targetWidth / 2
        const targetY = flickableArea.height / 2 - targetHeight / 2

        if (skipAnimation) {
            // A zero-duration ParallelAnimation still commits on an animation
            // tick. During a cold viewer open the viewport geometry and the
            // decoded source tier can both change in that interval, leaving
            // the image with the previous tier's scale/offset for a frame (or
            // until the viewer is reopened). Apply the fitted viewport as one
            // synchronous state change instead.
            viewportAnimation.stop()
            frameAnimation.running = false
            zoomScale = targetScale
            viewerImage.x = targetX
            viewerImage.y = targetY
            zoomAnimation.to = targetScale
            xAnimation.to = targetX
            yAnimation.to = targetY
            return
        } else {
            xAnimation.duration = animationDuration
            yAnimation.duration = animationDuration
            zoomAnimation.duration = animationDuration
        }

        zoomAnimation.to = targetScale
        xAnimation.to = targetX
        yAnimation.to = targetY

        viewportAnimation.easing = Easing.InOutQuad
        viewportAnimation.restart()
    }

    function toggleZoomToFit(keepMousePosition) {
        if (!zoomFitView) {
            zoomToFit()
        }
        else {
            zoomTo100(keepMousePosition)
        }
    }

    property real pinnedVx: 0
    property real pinnedVy: 0
    property bool isRotating: false

    Timer {
        id: rotationTimer
        interval: animationDuration
        onTriggered: {
            isRotating = false
            onControlReleased()
        }
    }

    function updatePinnedPosition() {
        let rad = unrotatedContent.rotation * Math.PI / 180
        let vpx = pinnedVx * Math.cos(rad) - pinnedVy * Math.sin(rad)
        let vpy = pinnedVx * Math.sin(rad) + pinnedVy * Math.cos(rad)
        
        viewerImage.x = flickableArea.width / 2 - viewerImage.width / 2 - vpx
        viewerImage.y = flickableArea.height / 2 - viewerImage.height / 2 - vpy
    }

    function rotate(direction) {
        animateRotation = true
        viewerImageCrop.source = ""

        if (viewportAnimation.running) {
            viewportAnimation.stop()
        }
        
        let currentVx = (flickableArea.width / 2 - viewerImage.x) - viewerImage.width / 2
        let currentVy = (flickableArea.height / 2 - viewerImage.y) - viewerImage.height / 2
        
        let rad = -unrotatedContent.rotation * Math.PI / 180
        pinnedVx = currentVx * Math.cos(rad) - currentVy * Math.sin(rad)
        pinnedVy = currentVx * Math.sin(rad) + currentVy * Math.cos(rad)
        
        isRotating = true
        rotationTimer.restart()
        
        rotationMode = (rotationMode + direction) % 4
        
        if (zoomFitView) {
            let targetZoom = fitToHeight ? flickableArea.height / effectiveOriginalSize.height : flickableArea.width / effectiveOriginalSize.width
            rotationZoomAnimation.to = targetZoom
            rotationZoomAnimation.duration = animationDuration
            rotationZoomAnimation.restart()
        }
        
        updatePinnedPosition()
    }

    function fitViewerImageInViewportBounds() {
        viewerImage.x = fitViewerImageInViewportBoundsX(viewerImage.x)
        viewerImage.y = fitViewerImageInViewportBoundsY(viewerImage.y)
    }

    function canPanHorizontally() {
        return !zoomFitView && viewerImage.width > flickableArea.width + 0.5
    }

    function canPanVertically() {
        return !zoomFitView && viewerImage.height > flickableArea.height + 0.5
    }

    function onControlReleased() {
        if (pinchZoomActive || wheelPanActive || viewportAnimation.panRunning)
            return
        // Keep a wheel/step zoom's destination when Ctrl is released before
        // the animation reaches it. Its position targets are already bounded.
        if (viewportAnimation.running && Math.abs(targetZoomScale - zoomScale) > 1e-9)
            return
        xAnimation.to = fitViewerImageInViewportBoundsX(viewerImage.x)
        yAnimation.to = fitViewerImageInViewportBoundsY(viewerImage.y)
        zoomAnimation.to = flickableArea.zoomScale

        xAnimation.duration = 500
        yAnimation.duration = 500
        zoomAnimation.duration = 0

        viewportAnimation.easing = Easing.OutCirc
        viewportAnimation.restart();
    }

    function resetViewerImages() {
        if (!image.hdrPresentationPending)
            sourceController.resetViewerImages()
    }

    function remapImageIndex(oldIndex, newIndex) {
        sourceController.remapImageIndex(oldIndex, newIndex)
    }

    function applyOriginalSize(nextOriginalSize) {
        sourceController.applyOriginalSize(nextOriginalSize)
    }

    function setVectorImage(url, originalSize, fromIndex) {
        sourceController.setVectorImage(url, originalSize, fromIndex)
    }
    onSimpleSourceIsVectorChanged: sourceController.applySimpleSource()

    function setImage(imageIdUrl, originalSize_, fromIndex, level) {
        if (!image.hdrPresentationPending || fromIndex !== hdrImageIndex)
            sourceController.setImage(imageIdUrl, originalSize_, fromIndex, level)
    }

    function setPageImage(url, size, index) {
        sourceController.setPageImage(url, size, index)
    }

    function applySimpleSource() {
        sourceController.applySimpleSource()
    }

    onSimpleSourceChanged: applySimpleSource()
    onSimpleSourceIndexChanged: applySimpleSource()
    onSimpleSourceOriginalSizeChanged: applySimpleSource()

    ViewerSourceController {
        id: sourceController
        viewport: flickableArea
    }

    ViewerViewportMotion {
        id: viewportMotion
        anchors.fill: parent
        // Preserve the original scrollbar stacking above both the image and
        // its gesture area after extracting them into separate parent items.
        z: 1
        viewport: flickableArea
        imageItem: viewerImage
    }

    ViewerImageLayer {
        id: viewerImage
        viewport: flickableArea
    }

    ViewerViewportPointerLayer {
        id: pointerLayer
        anchors.fill: parent
        viewport: flickableArea
        imageItem: viewerImage
        viewportAnimation: viewportMotion.animation
        zoomAnimation: viewportMotion.zoomAnimation
        xAnimation: viewportMotion.xAnimation
        yAnimation: viewportMotion.yAnimation
    }

}
