pragma ComponentBehavior: Bound

import QtQuick

Item {
    id: root

    required property var viewport
    required property Item imageItem
    required property var viewportAnimation
    required property var zoomAnimation
    required property var xAnimation
    required property var yAnimation

    readonly property alias pressed: mouseArea.pressed
    readonly property alias mouseX: mouseArea.mouseX
    readonly property alias mouseY: mouseArea.mouseY

    // Keep the gesture entry points on the pointer layer itself.  Besides
    // making the extracted layer independently testable, this preserves the
    // public surface that callers reached through the pointer area's parent
    // before the layer was split out of FlickableZoomable.
    function beginPinchZoom(centerX, centerY) {
        root.viewport.beginPinchZoom(centerX, centerY)
    }

    function updatePinchZoom(scale) {
        root.viewport.updatePinchZoom(scale)
    }

    function finishPinchZoom() {
        root.viewport.finishPinchZoom()
    }

    PinchHandler {
        id: pinch
        target: null
        enabled: !root.viewport.directTouchActive && root.viewport.pinchZoomEnabled && root.viewport.active
        maximumPointCount: 2
        rotationAxis.enabled: false
        property point previousCenter

        onActiveChanged: {
            if (active) {
                previousCenter = centroid.position
                root.beginPinchZoom(previousCenter.x, previousCenter.y)
            } else if (!root.viewport.directTouchActive) {
                root.finishPinchZoom()
            }
        }
        onUpdated: {
            if (!active)
                return
            const center = centroid.position
            root.viewport.pinchStartCenterX += center.x - previousCenter.x
            root.viewport.pinchStartCenterY += center.y - previousCenter.y
            previousCenter = center
            root.updatePinchZoom(activeScale)
        }
    }

    MouseArea {
        id: mouseArea
        objectName: "galleryViewerPointerArea"
        anchors.fill: parent
        enabled: root.viewport.active && !root.viewport.directTouchActive
        acceptedButtons: Qt.AllButtons

        property real mousePressedX: 0
        property real mousePressedY: 0
        property point lastPosition
        property real lastTime: 0
        property var samples: []

        function sample(x, y, now) {
            // Use displacement over a recent time window. Coalesced events
            // with the same timestamp must not produce a velocity spike.
            while (samples.length && samples[0].time < now - 100)
                samples.shift()
            samples.push({x: x, y: y, time: now})
        }

        onPressed: mouse => {
            mousePressedX = mouse.x
            mousePressedY = mouse.y
            root.viewport.imagePressedX =
                    (mouse.x - root.imageItem.x) / root.viewport.zoomScale
            root.viewport.imagePressedY =
                    (mouse.y - root.imageItem.y) / root.viewport.zoomScale

            if (mouse.button === Qt.LeftButton) {
                lastPosition = Qt.point(mouse.x, mouse.y)
                lastTime = Date.now()
                samples = []
                sample(mouse.x, mouse.y, lastTime)
                root.viewportAnimation.stop()
                if (root.zoomAnimation.to === root.viewport.zoomScale) {
                    root.xAnimation.to = root.imageItem.x
                    root.yAnimation.to = root.imageItem.y
                }
            } else if (mouse.button === Qt.RightButton) {
                root.viewport.toggleZoomToFit(true)
            } else if (mouse.button === Qt.MiddleButton) {
                root.viewport.middleClickRequested()
            }
        }

        onPositionChanged: mouse => {
            if (!(mouse.buttons & Qt.LeftButton))
                return

            const deltaX = mouseX - lastPosition.x
            const deltaY = mouseY - lastPosition.y
            const oldX = root.imageItem.x
            const oldY = root.imageItem.y
            root.imageItem.x = root.viewport.resistantPanPosition(oldX, deltaX, true)
            root.imageItem.y = root.viewport.resistantPanPosition(oldY, deltaY, false)
            root.xAnimation.to = root.viewport.resistantPanPosition(
                        root.xAnimation.to, deltaX, true, root.zoomAnimation.to)
            root.yAnimation.to = root.viewport.resistantPanPosition(
                        root.yAnimation.to, deltaY, false, root.zoomAnimation.to)
            root.viewport.imagePressedX = (mouseX - root.imageItem.x) / root.viewport.zoomScale
            root.viewport.imagePressedY = (mouseY - root.imageItem.y) / root.viewport.zoomScale
            root.viewportAnimation.restart()

            const currentTime = Date.now()
            sample(mouseX, mouseY, currentTime)
            lastPosition = Qt.point(mouseX, mouseY)
            lastTime = currentTime
        }

        onReleased: mouse => {
            if (mouse.button !== Qt.LeftButton)
                return

            const now = Date.now()
            const paused = now - lastTime > 100
            const first = samples[0]
            const elapsed = first ? now - first.time : 0
            const velocityX = !paused && elapsed > 0 ? (lastPosition.x - first.x) * 1000 / elapsed : 0
            const velocityY = !paused && elapsed > 0 ? (lastPosition.y - first.y) * 1000 / elapsed : 0
            if (Qt.platform.os === "osx" && !root.viewport.zoomFitView &&
                    Math.hypot(velocityX, velocityY) > 20) {
                root.viewport.startTouchCoast(velocityX, velocityY)
                return
            }
            const outsideBounds = root.imageItem.x > 0
                    || root.imageItem.y > 0
                    || root.imageItem.x + root.imageItem.width
                       < root.viewport.width
                    || root.imageItem.y + root.imageItem.height
                       < root.viewport.height
            const targetX = root.imageItem.x
                    + (paused && !outsideBounds ? 0 : velocityX * 0.1)
            const targetY = root.imageItem.y
                    + (paused && !outsideBounds ? 0 : velocityY * 0.1)

            root.xAnimation.to =
                    root.viewport.fitViewerImageInViewportBoundsX(targetX)
            root.yAnimation.to =
                    root.viewport.fitViewerImageInViewportBoundsY(targetY)
            root.zoomAnimation.to = root.viewport.zoomScale
            root.xAnimation.duration = 500
            root.yAnimation.duration = 500
            root.zoomAnimation.duration = 0
            root.viewportAnimation.easing = Easing.OutCirc
            root.viewportAnimation.restart()
        }

        onWheel: wheel => root.viewport.handleZoomWheel(
                     wheel.angleDelta.y !== 0 ? wheel.angleDelta.y
                         : (wheel.modifiers & Qt.AltModifier) ? wheel.angleDelta.x : 0,
                     wheel.modifiers, wheel.buttons)

        onDoubleClicked: mouse => {
            if (mouse.button === Qt.LeftButton)
                root.viewport.closeRequested()
            if (mouse.button === Qt.LeftButton
                    && mousePressedX === mouse.x
                    && mousePressedY === mouse.y)
                root.viewport.clicked()
        }

        onClicked: mouse => {
            if (mouse.button === Qt.LeftButton
                    && mousePressedX === mouse.x
                    && mousePressedY === mouse.y)
                root.viewport.clicked()
        }
    }
}
