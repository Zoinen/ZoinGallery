pragma ComponentBehavior: Bound

import QtQuick
import ZoinGallery.PixelGrid 1.0
import QtQuick.Controls

import ZoinGallery.Native 1.0

PixelGridScope {
    id: root

    required property Item viewer

    function alignedCenter(item) {
        const dpr = Math.max(0.5, root.viewer.devicePixelRatio)
        return Qt.point(Math.floor((root.width - item.width) * dpr / 2) / dpr,
                        Math.floor((root.height - item.height) * dpr / 2) / dpr)
    }

    readonly property alias viewport: viewportItem
    readonly property alias transitionFrame: frame
    readonly property alias navigationNeighborImage: neighborImage
    readonly property alias sphericLoader: sphereLoader
    readonly property alias backgroundItem: background
    readonly property alias wheelArea: wheelInput

    function hdrStillIndex(index) {
        const session = viewportItem.hdrImageSession
        if (index < 0 || !session || viewportItem.hdrImageRevision === ""
                || root.viewer.sphericViewerMode
                || typeof session.isImageAt !== "function" || !session.isImageAt(index)
                || (typeof session.isVideoAt === "function" && session.isVideoAt(index))
                || (typeof session.isVectorAt === "function" && session.isVectorAt(index))
                || (typeof session.isPdfAt === "function" && session.isPdfAt(index)))
            return -1
        return index
    }

    Rectangle {
        id: background
        objectName: "galleryViewerBackground"
        anchors.fill: parent
        readonly property bool docked: root.viewer.managedPresentation && root.viewer.previewEntryId !== ""
        color: !docked && root.Window.visibility === Window.FullScreen
               ? "#000000" : root.viewer.backgroundColor
        opacity: root.viewer.surfaceProgress
        visible: !root.viewer.customContent && opacity > 0
        Behavior on color {
            enabled: !background.docked
            ColorAnimation {
                duration: root.viewer.animationDuration
                easing.type: Easing.OutSine
            }
        }
    }

    Item {
        id: frame
        objectName: "galleryViewerTransitionFrame"
        visible: !root.viewer.customContent
                 && root.viewer.viewerContentVisible
                 && (viewportItem.hdrImageIndex >= 0
                     || root.viewer.pagePresentation.active
                     || root.viewer.currentViewerRequestState !== "failed"
                     || root.viewer.currentSourceValue.toString() !== "")
        clip: true
        anchors.fill: parent
        opacity: root.viewer.transitionHasGeometry
                 ? 1 : root.viewer.transitionProgress

        Item {
            anchors.fill: parent
            opacity: neighborImage.presentationPending
                     ? 1 : root.viewer.viewerNavigationCurrentOpacity
            transform: Translate {
                id: navigationTranslation
                x: neighborImage.presentationPending
                   ? 0 : root.viewer.viewerNavigationCurrentOffsetX
            }

            FlickableZoomable {
                id: viewportItem
                objectName: "galleryViewerViewport"
                nearestNeighbor: root.viewer.nearestNeighbor
                // Keep fit/crop/layout in the final viewport. A uniform scene
                // transform fits its image into the flying rectangle without
                // running resizeViewport()/zoomToFit() twice on every tick.
                readonly property bool geometryFlight:
                    root.viewer.transitionHasGeometry
                    && !root.viewer.pinchCloseActive
                    && root.viewer.transitionProgress < 1
                    && image.width > 1 && image.height > 1
                readonly property real flightWidth: root.viewer.lerp(
                    root.viewer.transitionSourceGeometry.width, width,
                    root.viewer.transitionProgress)
                readonly property real flightHeight: root.viewer.lerp(
                    root.viewer.transitionSourceGeometry.height, height,
                    root.viewer.transitionProgress)
                width: root.viewer.width
                height: root.viewer.height
                transformOrigin: Item.TopLeft
                scale: geometryFlight
                       ? Math.min(flightWidth / image.width,
                                  flightHeight / image.height) : 1
                x: geometryFlight
                   ? root.viewer.lerp(root.viewer.transitionSourceGeometry.x, 0,
                                      root.viewer.transitionProgress)
                     + (flightWidth - image.width * scale) / 2 - image.x * scale
                   : 0
                y: geometryFlight
                   ? root.viewer.lerp(root.viewer.transitionSourceGeometry.y, 0,
                                      root.viewer.transitionProgress)
                     + (flightHeight - image.height * scale) / 2 - image.y * scale
                   : 0
                onGeometryFlightChanged: {
                    if (Qt.application.arguments.indexOf("--debug-viewer-transition") >= 0)
                        console.debug("[FIX:viewer-flight] geometryFlight=", geometryFlight,
                                      "innerViewport=", width, height,
                                      "source=", root.viewer.transitionSourceGeometry,
                                      "progress=", root.viewer.transitionProgress)
                }
                active: !root.viewer.customContent
                        && !root.viewer.completingClose
                visible: !root.viewer.customContent
                videoMode: root.viewer.currentIsVideo
                imageHdrEnabled: root.viewer.imageHdrEnabled
                hdrImageSession: Qt.platform.os === "osx" && !root.viewer.customContent
                                 ? root.viewer.session : null
                hdrImageIndex: root.viewer.pagePresentation.active
                               ? -1 : root.hdrStillIndex(root.viewer.presentedIndex)
                hdrNeighborIndex: root.viewer.viewerNavigationActive && imageHdrEnabled
                                  ? root.hdrStillIndex(root.viewer.viewerNavigationTargetIndex) : -1
                hdrFitPrefetchRows: {
                    if (!active || !imageHdrEnabled || !hdrImageSession)
                        return []
                    const rows = hdrImageSession.viewerFitPrefetchRows ?? []
                    return rows.filter((row, position) => position > 0 && row !== root.viewer.presentedIndex
                                       && row !== hdrNeighborIndex && root.hdrStillIndex(row) >= 0)
                }
                hdrImageRevision: hdrImageSession ? String(hdrImageSession.catalogRevision) : ""
                videoFrameSource: videoPlaybackLoader.item
                    ? videoPlaybackLoader.item.presentedFrameSource : null
                videoPosterImage: videoPlaybackLoader.item
                    ? videoPlaybackLoader.item.posterImageSource : null
                videoDisplayFailed: videoPlaybackLoader.item
                    ? videoPlaybackLoader.item.playbackFailed : false
                animationDuration: root.viewer.animationDuration
                devicePixelRatio: root.viewer.devicePixelRatio
                pixelAlignmentRevision: navigationTranslation.x
                hardwareSampling: root.viewer.transitioning
                    || root.viewer.externalPresentationMoving
                externalTransformMoving:
                    root.viewer.viewerNavigationActive
                    || root.viewer.viewerNavigationAnimationRunning
                    || root.viewer.viewerNavigationCommitAfterAnimation
                    || hardwareSampling
                sphericTextureMipmapsEnabled: root.viewer.sphericViewerMode
                topInset: 0
                checkerboardEnabled: root.viewer.checkerboardEnabled
                scrollBarTheme: root.viewer.theme
                scrollBarsRightMargin: root.viewer.scrollBarsRightMargin
                pinchZoomEnabled: !root.viewer.sphericViewerMode
                hideVerticalScrollBar:
                    root.viewer.viewerNavigationActive
                    || root.viewer.viewerNavigationAnimationRunning
                    || root.viewer.viewerNavigationCommitAfterAnimation
                    || Math.abs(root.viewer.viewerNavigationOffsetX) > 0.1

                onZoomScaleChanged: {
                    if (!root.viewer.currentIsVideo && !root.viewer.currentIsVector)
                        root.viewer.scheduleDecodeRequest()
                }
                onVectorLoadFailed: source => {
                    const row = root.viewer.presentedIndex
                    Qt.callLater(() => {
                        if (root.viewer.session) root.viewer.session.reportVectorFailure(row, source)
                    })
                }
                onCloseRequested: root.viewer.handleViewportDoubleClick()
                onMiddleClickRequested:
                    root.viewer.fullscreenToggleRequested()
                onPinchZoomOutToThumbnailsProgressed:
                    progress => root.viewer.updatePinchClose(progress)
                onPinchZoomOutToThumbnailsFinished:
                    commit => root.viewer.finishPinchClose(commit)
            }

            Loader {
                id: sphereLoader
                objectName: "gallerySphericViewerLoader"
                parent: viewportItem
                anchors.fill: parent
                active: root.viewer.sphericViewerMode
                        && !root.viewer.currentIsVideo && !root.viewer.currentIsVector
                opacity: root.viewer.transitionHasGeometry
                         ? root.viewer.transitionProgress : 1

                sourceComponent: Component {
                    SphericViewer {
                        objectName: "gallerySphericViewer"
                        source: viewportItem.textureSource
                        originalSize: viewportItem.originalSize
                        easingType: Easing.OutSine

                        onCloseRequested: root.viewer.handleViewportDoubleClick()
                        onSphereScrollingMouseCursorRequested:
                            (set, idle, rotation) =>
                                root.viewer.sphereScrollingMouseCursorRequested(
                                    set, idle, rotation)
                    }
                }
            }

            Loader {
                id: videoPlaybackLoader
                objectName: "galleryVideoPlaybackLoader"
                asynchronous: true
                // Native text/icons must not inherit the image's flight scale.
                anchors.fill: parent
                opacity: root.viewer.transitionHasGeometry
                         ? root.viewer.transitionProgress : 1
                z: 2
                active: !root.viewer.customContent
                        && root.viewer.currentIsVideo
                        && root.viewer.videoPlaybackInitializationAllowed
                        && root.viewer.session
                        && root.viewer.session.videoPlaybackAvailable === true
                source: active ? Qt.resolvedUrl("GalleryVideoPlaybackSurface.qml") : ""
            }

            Connections {
                target: videoPlaybackLoader.item
                function onNavigationRequested(direction) { root.viewer.navigate(direction) }
            }

            Binding {
                target: videoPlaybackLoader.item
                property: "viewerHasFocus"
                value: root.viewer.activeFocus
                when: videoPlaybackLoader.item !== null
            }

            Binding {
                target: videoPlaybackLoader.item
                property: "pixelAlignmentRevision"
                value: navigationTranslation.x
                when: videoPlaybackLoader.item !== null
            }

            Binding {
                target: videoPlaybackLoader.item
                property: "posterSource"
                value: root.viewer.currentVideoPosterSourceValue
                when: videoPlaybackLoader.item !== null
            }

            Binding {
                target: videoPlaybackLoader.item
                property: "videoIdentity"
                value: root.viewer.currentVideoIdentityValue
                when: videoPlaybackLoader.item !== null
            }

            Connections {
                target: videoPlaybackLoader.item
                function onDisplaySizeChanged() {
                    root.applyVideoDisplaySize()
                }
                function onVideoIdentityChanged() {
                    Qt.callLater(root.applyVideoDisplaySize)
                }
            }
        }

        Item {
            id: swipeNeighbor
            readonly property var photo: viewportItem.image.hdrNeighbor
            anchors.fill: parent
            z: root.viewer.viewerNavigationDirection < 0 ? 1 : -1
            opacity: root.viewer.viewerNavigationTargetOpacity
            visible: opacity > 0
                     && root.viewer.viewerNavigationActive
                     && root.viewer.viewerNavigationTargetIndex !== -1
                     && !neighborImage.presentationPending
                     && (photo || root.viewer.viewerNavigationTargetSource.toString() !== "")
                     && !(root.viewer.session
                          && typeof root.viewer.session.isVideoAt === "function"
                          && root.viewer.session.isVideoAt(
                              root.viewer.viewerNavigationTargetIndex))

            Item {
                x: root.viewer.viewerNavigationTargetImageX
                y: root.viewer.viewerNavigationTargetImageY
                width: root.viewer.viewerNavigationTargetDisplayWidth
                height: root.viewer.viewerNavigationTargetDisplayHeight

                Item {
                    readonly property point alignedOrigin:
                        viewportItem.image.alignedPosition(parent,
                            (parent.width - width) / 2,
                            (parent.height - height) / 2,
                            width, height, rotation)
                    x: alignedOrigin.x
                    y: alignedOrigin.y
                    width: viewportItem.image.snapExtent(
                           root.viewer.viewerNavigationTargetHasSize
                           ? root.viewer.viewerNavigationTargetDisplayOriginalSize.width
                             * root.viewer.viewerNavigationTargetScale
                           : parent.width)
                    height: viewportItem.image.snapExtent(
                            root.viewer.viewerNavigationTargetHasSize
                            ? root.viewer.viewerNavigationTargetDisplayOriginalSize.height
                              * root.viewer.viewerNavigationTargetScale
                            : parent.height)
                    rotation: viewportItem.rotationMode * 90

                    readonly property bool vectorNeighbor: root.viewer.session
                        && root.viewer.viewerNavigationTargetIndex >= 0
                        && typeof root.viewer.session.isVectorAt === "function"
                        && root.viewer.session.isVectorAt(root.viewer.viewerNavigationTargetIndex)
                    GalleryVectorImage {
                        anchors.fill: parent
                        source: parent.vectorNeighbor ? root.viewer.viewerNavigationTargetSource : ""
                        visible: parent.vectorNeighbor
                        devicePixelRatio: root.viewer.devicePixelRatio
                        showCheckerboard: viewportItem.checkerboardEnabled
                    }
                    Image {
                        id: neighborImage
                        objectName: "galleryViewerNavigationNeighborImage"
                        readonly property bool presentationPending: viewportItem.image.hdrNeighborPending
                            || (viewportItem.hdrNeighborIndex >= 0 && viewportItem.image.hdrNeighborAwaited && !swipeNeighbor.photo
                                && status !== Image.Ready)
                        anchors.fill: parent
                        source: parent.vectorNeighbor ? "" : root.viewer.viewerNavigationTargetSource
                        fillMode: Image.PreserveAspectFit
                        asynchronous: true
                        cache: false
                        visible: false
                        mipmap: false
                    }

                    ViewerResample {
                        objectName: "galleryViewerNavigationNeighborShader"
                        visible: !parent.vectorNeighbor
                        anchors.fill: parent

                        imageSource: neighborImage.presentationPending
                                     ? null : (swipeNeighbor.photo ?? neighborImage)
                        hdrStill: swipeNeighbor.photo !== null
                        hdrStillHeadroom: Qt.vector2d(swipeNeighbor.photo?.displayHeadroom ?? 1,
                                                     swipeNeighbor.photo?.contentHeadroom ?? 1)
                        stillTextureSize: swipeNeighbor.photo?.textureSize ?? Qt.size(0, 0)
                        nearestNeighbor: viewportItem.nearestNeighbor
                        hardwareSampling: viewportItem.hardwareSampling
                        pixelAligned: !viewportItem.image.moving
                        viewportSize: Qt.size(
                            width * root.viewer.devicePixelRatio,
                            height * root.viewer.devicePixelRatio)
                        showCheckerboard:
                            viewportItem.checkerboardEnabled
                            && (swipeNeighbor.photo || neighborImage.status === Image.Ready)
                        checkerboardSize:
                            4 * root.viewer.devicePixelRatio
                        borderRadius: 0
                    }
                }
            }
        }

        Binding {
            target: videoPlaybackLoader.item
            property: "controller"
            value: root.viewer.session
                   ? root.viewer.session.videoPlaybackController : null
            when: videoPlaybackLoader.item !== null
        }
        Binding {
            target: videoPlaybackLoader.item
            property: "devicePixelRatio"
            value: root.viewer.devicePixelRatio
            when: videoPlaybackLoader.item !== null
        }
        Binding {
            target: videoPlaybackLoader.item
            property: "viewerBackground"
            value: background.color
            when: videoPlaybackLoader.item !== null
        }
        Binding {
            target: videoPlaybackLoader.item
            property: "foregroundColor"
            value: root.viewer.foregroundColor
            when: videoPlaybackLoader.item !== null
        }
        Binding {
            target: videoPlaybackLoader.item
            property: "mutedColor"
            value: root.viewer.theme.mutedText
            when: videoPlaybackLoader.item !== null
        }
        Binding {
            target: videoPlaybackLoader.item
            property: "iconSources"
            value: root.viewer.videoIconSources
            when: videoPlaybackLoader.item !== null
        }
    }

    function applyVideoDisplaySize() {
        const video = videoPlaybackLoader.item
        if (!video || !root.viewer.currentIsVideo)
            return
        const size = video.displaySize
        if (size.width <= 1 || size.height <= 1)
            return
        viewportItem.sourceSizeFallbackPending = false
        viewportItem.applyOriginalSize(Qt.size(
            size.width / root.viewer.devicePixelRatio,
            size.height / root.viewer.devicePixelRatio))
    }

    BusyIndicator {
        id: imageLoading
        objectName: "galleryViewerBusyIndicator"
        readonly property point alignedPosition: root.alignedCenter(imageLoading)
        x: alignedPosition.x
        y: alignedPosition.y
        readonly property bool waitingForVideo: videoPlaybackLoader.active
                 && (videoPlaybackLoader.status === Loader.Loading
                     || (videoPlaybackLoader.status === Loader.Ready
                         && videoPlaybackLoader.item.playbackPending))
        readonly property string waitingEntry: !root.viewer.customContent
                 && root.viewer.visible
                 && root.viewer.viewerContentVisible
                 && !root.viewer.completingClose
                 && root.viewer.transitionProgress > 0.5
                 && root.viewer.session
                 && root.viewer.presentedIndex >= 0
                 && (root.viewer.currentIsVideo ? waitingForVideo
                     : root.viewer.pagePresentation.active
                       ? (!root.viewer.pagePresentation.hasFrame && root.viewer.pagePresentation.error === "")
                       : (viewportItem.image.hdrPresentationPending
                          ? !viewportItem.image.hdrSource && !viewportItem.imageTextureReady
                          : (!viewportItem.image.hdrActive
                             && root.viewer.currentViewerRequestState === "pending"
                             && root.viewer.currentSourceValue.toString() === "")))
                 ? root.viewer.presentedEntryId : ""
        property bool showAfterGrace: false
        onWaitingEntryChanged: {
            previewGrace.stop()
            showAfterGrace = false
            if (waitingEntry !== "")
                previewGrace.start()
        }
        Timer {
            id: previewGrace
            interval: 300
            onTriggered: imageLoading.showAfterGrace = true
        }
        running: showAfterGrace && waitingEntry !== ""
        visible: running
    }

    Label {
        id: loadFailure
        objectName: "galleryViewerLoadFailure"
        readonly property point alignedPosition: root.alignedCenter(loadFailure)
        x: alignedPosition.x
        y: alignedPosition.y
        visible: !root.viewer.customContent && !root.viewer.currentIsVideo
                 && !root.viewer.pagePresentation.active
                 && !viewportItem.image.hdrPresentationPending
                 && !viewportItem.image.hdrActive
                 && root.viewer.session
                 && (root.viewer.presentedIndex < 0
                     || (root.viewer.currentViewerRequestState === "failed"
                         && root.viewer.currentSourceValue.toString() === ""))
        text: qsTr("Unable to load image")
        color: root.viewer.foregroundColor
    }

    ViewerWheelArea {
        directTouchTarget: viewportItem.pinchZoomEnabled && viewportItem.active && viewportItem.visible ? viewportItem : null
        id: wheelInput
        anchors.fill: parent
        enabled: !root.viewer.customContent
                 && !root.viewer.completingClose
        z: 3

        onWheelReceived:
            (pixelDeltaX, pixelDeltaY, angleDeltaX, angleDeltaY, phase,
             modifiers, buttons, hasPixelDelta, inverted, source, deviceType,
             nativeMomentum, nativePhase, nativeMomentumPhase) => {
                root.viewer.handleViewerWheel(
                            pixelDeltaX, pixelDeltaY,
                            angleDeltaX, angleDeltaY, phase, modifiers,
                            buttons, hasPixelDelta, inverted, source,
                            deviceType, nativeMomentum, nativePhase,
                            nativeMomentumPhase)
            }
        onWheelForwarded: root.viewer.finishViewerNavigation()
        onZoomWheelReceived: (angleDeltaY, modifiers, buttons) => {
            if (root.viewer.sphericViewerMode && sphereLoader.item) {
                sphereLoader.item.handleZoomWheel(
                            angleDeltaY, modifiers, buttons)
            } else {
                viewportItem.handleZoomWheel(
                            angleDeltaY, modifiers, buttons)
            }
        }
    }
}
