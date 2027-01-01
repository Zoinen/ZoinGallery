#include <ZoinGallery/GalleryRuntime.h>
#include <ZoinGallery/GallerySession.h>

#include <QFileInfo>
#include <QImage>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickView>
#include <QScreen>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest>

#include <utility>

namespace {

QVariantMap imageEntry(const QString &id, int index, const QString &path) {
    const QFileInfo file(path);
    return {
        {QStringLiteral("entryId"), id},
        {QStringLiteral("index"), index},
        {QStringLiteral("name"), file.fileName()},
        {QStringLiteral("localPath"), path},
        {QStringLiteral("isDir"), false},
        {QStringLiteral("isImage"), true},
        {QStringLiteral("selected"), false},
        {QStringLiteral("mtimeNs"),
         file.lastModified().toMSecsSinceEpoch() * 1'000'000 + index + 1},
        {QStringLiteral("size"), file.size()},
    };
}

QVariantMap folderEntry(const QString &id, int index, const QString &path) {
    return {
        {QStringLiteral("entryId"), id},
        {QStringLiteral("index"), index},
        {QStringLiteral("name"), QFileInfo(path).fileName()},
        {QStringLiteral("localPath"), path},
        {QStringLiteral("isDir"), true},
        {QStringLiteral("isImage"), false},
        {QStringLiteral("selected"), false},
        {QStringLiteral("mtimeNs"), qint64(0)},
        {QStringLiteral("size"), qint64(0)},
    };
}

bool indexIsVisible(QObject *layout, int index) {
    QRectF geometry;
    if (!QMetaObject::invokeMethod(layout, "indexGeometry",
                                  Q_RETURN_ARG(QRectF, geometry),
                                  Q_ARG(int, index)) ||
        geometry.width() <= 0 || geometry.height() <= 0) {
        return false;
    }
    const qreal contentY = layout->property("contentY").toReal();
    const qreal viewportBottom = contentY + layout->property("height").toReal();
    return geometry.top() >= contentY - 0.5 &&
           geometry.bottom() <= viewportBottom + 0.5;
}

QRectF indexGeometry(QObject *layout, int index) {
    QRectF geometry;
    const bool invoked = QMetaObject::invokeMethod(
        layout, "indexGeometry", Q_RETURN_ARG(QRectF, geometry),
        Q_ARG(int, index));
    return invoked ? geometry : QRectF{};
}

int firstRowColumnCount(QObject *layout) {
    if (!layout) {
        return 0;
    }
    const int count = layout->property("count").toInt();
    if (count <= 0) {
        return 0;
    }
    const QRectF first = indexGeometry(layout, 0);
    if (!first.isValid()) {
        return 0;
    }
    int columns = 0;
    for (int index = 0; index < count; ++index) {
        const QRectF geometry = indexGeometry(layout, index);
        if (!geometry.isValid() || qAbs(geometry.top() - first.top()) > 0.5) {
            break;
        }
        ++columns;
    }
    return columns;
}

void verifyCenteredDetails(QQuickView &view, QQuickItem *layout, int cursor) {
    const qreal dpr = view.devicePixelRatio();
    const qreal offset = layout->property("contentY").toReal();
    const QRectF rect = indexGeometry(layout, cursor);
    QVERIFY(rect.isValid());
    const qreal centerError = rect.center().y() - offset - layout->height() / 2;
    QVERIFY(qAbs(centerError) <= rect.height() / 2 + .01);
    const int top = qRound(offset / rect.height());
    const qreal topPx = (indexGeometry(layout, top).top() - offset) * dpr;
    QVERIFY2(qAbs(topPx) < .01, qPrintable(QString("first row offset %1 physical px").arg(topPx)));
    auto *item = layout->findChild<QQuickItem *>(QString("galleryBaseName-%1").arg(top));
    QVERIFY(item);
    const auto origin = item->mapToItem(view.contentItem(), QPointF());
    const auto physical = origin * dpr;
    QVERIFY2(qAbs(physical.x() - qRound(physical.x())) < .01,
             qPrintable(QString("first name x=%1 physical px").arg(physical.x())));
    QVERIFY2(qAbs(physical.y() - qRound(physical.y())) < .01,
             qPrintable(QString("first name y=%1 physical px").arg(physical.y())));
    QCOMPARE(item->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
    QCOMPARE(item->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
}

bool animationEverRan(const QSignalSpy &spy) {
    for (const QList<QVariant> &arguments : spy) {
        if (!arguments.isEmpty() && arguments.constFirst().toBool()) {
            return true;
        }
    }
    return false;
}

QObject *createPanel(QQuickView &view) {
    auto *component = new QQmlComponent(view.engine(), &view);
    component->setData(R"QML(
        import QtQuick
        import ZoinGallery 1.0
        GalleryPanel {
            objectName: "panel"
            width: 340
            height: 230
            thumbnailHeight: 90
            session: testSession
        }
    )QML", QUrl(QStringLiteral("inline:GalleryPanelGesture.qml")));
    if (component->isLoading()) {
        QSignalSpy statusSpy(component, &QQmlComponent::statusChanged);
        statusSpy.wait(5000);
    }
    if (!component->isReady()) {
        qWarning().noquote() << component->errorString();
        return nullptr;
    }
    QObject *root = component->create();
    if (!root) {
        qWarning().noquote() << component->errorString();
        return nullptr;
    }
    view.setContent(QUrl(QStringLiteral("inline:GalleryPanelGesture.qml")),
                    component, root);
    return root;
}

bool invoke(QObject *target, const char *method,
            const QVariant &first = {}, const QVariant &second = {},
            const QVariant &third = {}) {
    if (!first.isValid()) {
        return QMetaObject::invokeMethod(target, method);
    }
    if (!second.isValid()) {
        return QMetaObject::invokeMethod(target, method,
                                         Q_ARG(QVariant, first));
    }
    if (!third.isValid()) {
        return QMetaObject::invokeMethod(target, method,
                                         Q_ARG(QVariant, first),
                                         Q_ARG(QVariant, second));
    }
    return QMetaObject::invokeMethod(target, method,
                                     Q_ARG(QVariant, first),
                                     Q_ARG(QVariant, second),
                                     Q_ARG(QVariant, third));
}

bool invokeWheel(QObject *target, qreal pixelY, qreal angleY,
                 int modifiers, qreal pixelX, qreal angleX) {
    QVariant handled;
    return QMetaObject::invokeMethod(
        target, "handlePanelWheel", Qt::DirectConnection,
        Q_RETURN_ARG(QVariant, handled),
        Q_ARG(QVariant, pixelY), Q_ARG(QVariant, angleY),
        Q_ARG(QVariant, modifiers), Q_ARG(QVariant, pixelX),
        Q_ARG(QVariant, angleX)) && handled.toBool();
}

bool invokeTouchpad(QObject *target, qreal pixelY, Qt::ScrollPhase phase,
                    qreal pixelX = 0) {
    QVariant handled;
    return QMetaObject::invokeMethod(
        target, "handlePanelWheelEvent", Qt::DirectConnection,
        Q_RETURN_ARG(QVariant, handled),
        Q_ARG(QVariant, pixelY), Q_ARG(QVariant, 0),
        Q_ARG(QVariant, int(Qt::NoModifier)), Q_ARG(QVariant, pixelX),
        Q_ARG(QVariant, 0), Q_ARG(QVariant, int(phase))) && handled.toBool();
}

} // namespace

class GalleryPanelGestureTest : public QObject {
    Q_OBJECT

private slots:
    void touchpadOverscrollReturnsToBounds_data() {
        preciseTrackpadPacketsMoveImmediately_data();
    }

    void touchpadOverscrollReturnsToBounds() {
#if !defined(Q_OS_MACOS)
        QSKIP("macOS touchpad gesture contract");
#endif
        QFETCH(QString, mode);
        QVariantList catalog;
        for (int index = 0; index < 120; ++index)
            catalog.append(folderEntry(QString::number(index), index,
                                       QStringLiteral("/tmp/folder-%1").arg(index)));
        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("touchpad-overscroll"));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        view.engine()->rootContext()->setContextProperty(QStringLiteral("testSession"), session);
        QObject *panel = createPanel(view);
        QVERIFY(panel);
        panel->setProperty("presentationMode", mode);
        auto *layout = panel->findChild<QQuickItem *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        const auto maximum = [&] {
            return qMax(qreal(0), layout->property("contentHeight").toReal()
                        - (mode == "columns" ? layout->width() : layout->height()));
        };
        QTRY_VERIFY(maximum() > 400);
        QVERIFY(invoke(panel, "setPanelContentY", 0.0, true));
        view.show();
        QTest::qWait(30);
        // Exercise the real QWheelEvent -> MouseArea -> phase-aware facade
        // route too, not just direct calls into the gesture implementation.
        const QPointF pointer = layout->mapToScene(QPointF(30, 30));
        const QPointF globalPointer = view.mapToGlobal(pointer.toPoint());
        QWheelEvent update(pointer, globalPointer,
                           mode == "columns" ? QPoint(25, 0) : QPoint(0, 25),
                           QPoint(), Qt::NoButton, Qt::NoModifier,
                           Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(&view, &update);
        QVERIFY(layout->property("contentY").toReal() < 0);
        QWheelEvent end(pointer, globalPointer, QPoint(), QPoint(),
                        Qt::NoButton, Qt::NoModifier, Qt::ScrollEnd, false);
        QCoreApplication::sendEvent(&view, &end);
        QTRY_COMPARE_WITH_TIMEOUT(layout->property("overscrollLimit").toReal(), qreal(0), 1000);
        QCOMPARE(layout->property("contentY").toReal(), qreal(0));
        // Column strips rubber-band on X; other modes use Y.
        const auto gesture = [&](qreal delta, Qt::ScrollPhase phase) {
            return mode == "columns" ? invokeTouchpad(panel, 0, phase, delta)
                                     : invokeTouchpad(panel, delta, phase);
        };
        QVERIFY(gesture(80, Qt::ScrollUpdate));
        const qreal first = layout->property("contentY").toReal();
        // Like the viewer edge, resist immediately (at most 1/4 of the
        // finger distance), not only after stretching nearly to the limit.
        QVERIFY(first < 0 && first > -20);
        QCOMPARE(session->panelScrollOffset(), qreal(0));
        auto *scrollBar = panel->findChild<QObject *>(mode == "columns"
            ? QStringLiteral("galleryPanelColumnsScrollBar")
            : QStringLiteral("galleryPanelScrollBar"));
        QVERIFY(scrollBar);
        QCOMPARE(scrollBar->property("position").toReal(), qreal(0));
        QVERIFY(gesture(80, Qt::ScrollUpdate));
        const qreal second = layout->property("contentY").toReal();
        QVERIFY(second < first && first - second < -first);
        // Reversal must unwind immediately, before any timer/animation tick.
        QVERIFY(gesture(-40, Qt::ScrollUpdate));
        QVERIFY(layout->property("contentY").toReal() > second);
        QVERIFY(gesture(0, Qt::ScrollEnd));
        auto *restore = panel->findChild<QObject *>(QStringLiteral("galleryOverscrollReturnAnimation"));
        QVERIFY(restore);
        QVERIFY(restore->property("running").toBool());
        const qreal released = layout->property("contentY").toReal();
        // Cocoa can introduce its old momentum stream with another Begin.
        QVERIFY(gesture(120, Qt::ScrollBegin));
        QCOMPARE(layout->property("contentY").toReal(), released);
        QVERIFY(gesture(120, Qt::ScrollMomentum));
        QCOMPARE(layout->property("contentY").toReal(), released);
        QVERIFY(restore->property("running").toBool());
        QTest::qWait(35);
        QVERIFY(layout->property("contentY").toReal() > released);
        // Touching the trackpad again owns the visible position immediately,
        // even when Begin and the first Update carry no movement yet.
        const qreal grabbed = layout->property("contentY").toReal();
        QVERIFY(gesture(0, Qt::ScrollBegin));
        QTest::qWait(40);
        QCOMPARE(layout->property("contentY").toReal(), grabbed);
        gesture(0, Qt::ScrollUpdate);
        QVERIFY(!restore->property("running").toBool());
        QVERIFY(gesture(40, Qt::ScrollUpdate));
        QVERIFY(layout->property("contentY").toReal() < grabbed);
        QVERIFY(gesture(0, Qt::ScrollEnd));
        QVERIFY(restore->property("running").toBool());
        QTRY_COMPARE_WITH_TIMEOUT(layout->property("overscrollLimit").toReal(), qreal(0), 1000);
        QCOMPARE(layout->property("contentY").toReal(), qreal(0));
        // Late momentum must not start a fresh stretch after the spring ends.
        QVERIFY(gesture(120, Qt::ScrollMomentum));
        QCOMPARE(layout->property("contentY").toReal(), qreal(0));

        QVERIFY(invoke(panel, "setPanelContentY", maximum() - 10, true));
        QVERIFY(gesture(0, Qt::ScrollBegin));
        QVERIFY(gesture(-1, Qt::ScrollUpdate));
        QVERIFY(gesture(-80, Qt::ScrollMomentum));
        QVERIFY(layout->property("contentY").toReal() > maximum());
        QCOMPARE(session->panelScrollOffset(), maximum());
        QVERIFY(qAbs(scrollBar->property("position").toReal()
                     - (1 - scrollBar->property("size").toReal())) < 0.001);
        // Momentum reaching an edge starts restoring immediately too.
        QVERIFY(restore->property("running").toBool());
        QTRY_COMPARE_WITH_TIMEOUT(layout->property("overscrollLimit").toReal(), qreal(0), 1000);
        QCOMPARE(layout->property("contentY").toReal(), maximum());

        QVERIFY(invoke(panel, "setPanelContentY", 0.0, true));
        QVERIFY(gesture(80, Qt::ScrollUpdate));
        // Keyboard/programmatic placement owns the viewport immediately and
        // must not be overwritten later by the old spring animation.
        QVERIFY(invoke(panel, "setPanelContentY", 100.0, true));
        QTRY_COMPARE_WITH_TIMEOUT(layout->property("contentY").toReal(), qreal(100), 1000);
        QCOMPARE(layout->property("overscrollLimit").toReal(), qreal(0));
        QTest::qWait(400);
        QCOMPARE(layout->property("contentY").toReal(), qreal(100));
    }

    void preciseTrackpadPacketsMoveImmediately_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "icons", "grid", "details", "columns"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void preciseTrackpadPacketsMoveImmediately() {
#if !defined(Q_OS_MACOS)
        QSKIP("macOS pixel-delta scrolling contract");
#endif
        QFETCH(QString, mode);
        QVariantList catalog;
        for (int index = 0; index < 120; ++index)
            catalog.append(folderEntry(QString::number(index), index,
                                       QStringLiteral("/tmp/folder-%1").arg(index)));
        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("trackpad-packets"));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        view.engine()->rootContext()->setContextProperty(QStringLiteral("testSession"), session);
        QObject *panel = createPanel(view);
        QVERIFY(panel);
        panel->setProperty("presentationMode", mode);
        auto *layout = panel->findChild<QQuickItem *>(QStringLiteral("galleryViewportItem"));
        auto *animation = panel->findChild<QObject *>(QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(layout);
        QVERIFY(animation);
        const auto maximum = [&] {
            return qMax(qreal(0), layout->property("contentHeight").toReal()
                        - (mode == "columns" ? layout->width() : layout->height()));
        };
        QTRY_VERIFY(maximum() > 400);
        QVERIFY(invoke(panel, "setPanelContentY", 100.0, true));
        // Simulate a packet of precision/momentum deltas delivered before the
        // next animation tick. No processing events or waits between deltas:
        // position must already reflect all of them, even at a low frame rate.
        qreal expected = 100;
        for (qreal delta : {-17.25, -9.5, -4.25, 6.0}) {
            QVERIFY(invokeWheel(panel, delta, -120, int(Qt::NoModifier), 0, 0));
            expected -= delta;
            QCOMPARE(layout->property("contentY").toReal(), expected);
            QVERIFY(!animation->property("running").toBool());
            QCOMPARE(session->panelScrollOffset(), expected);
        }
        QVERIFY(invokeWheel(panel, 100000, 120, int(Qt::NoModifier), 0, 0));
        QCOMPARE(layout->property("contentY").toReal(), qreal(0));
        QVERIFY(invokeWheel(panel, -100000, -120, int(Qt::NoModifier), 0, 0));
        QCOMPARE(layout->property("contentY").toReal(), maximum());
        // A new trackpad gesture cancels an unfinished discrete-wheel ease;
        // it must start at the visible offset, not jump to its old endpoint.
        QVERIFY(invoke(panel, "setPanelContentY", 100.0, true));
        QVERIFY(invokeWheel(panel, 0, -120, int(Qt::NoModifier), 0, 0));
        QVERIFY(animation->property("running").toBool());
        const qreal visibleOffset = layout->property("contentY").toReal();
        QVERIFY(invokeWheel(panel, -5, -120, int(Qt::NoModifier), 0, 0));
        QCOMPARE(layout->property("contentY").toReal(), visibleOffset + 5);
        QVERIFY(!animation->property("running").toBool());
        QTest::qWait(200);
        QCOMPARE(layout->property("contentY").toReal(), visibleOffset + 5);
    }

    void gridAndIconsWheelZoomChangesCellCountAndCompactModesUseRowSteps() {
        QVariantList catalog;
        for (int index = 0; index < 120; ++index) {
            catalog.append(folderEntry(
                QStringLiteral("folder-%1").arg(index), index,
                QStringLiteral("/tmp/folder-%1").arg(index)));
        }

        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("discrete-wheel-zoom"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState(
            QStringLiteral("folder-0"), 0, {}, 1));
        view.engine()->rootContext()->setContextProperty(
            QStringLiteral("testSession"), session);

        QObject *panel = createPanel(view);
        QVERIFY(panel);
        auto *layout = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        view.show();

        // Grid starts with three 96px cells at the 340px test width. Every
        // Ctrl-wheel step must cross one actual cell-count boundary rather
        // than merely adding a fixed number of density pixels.
        panel->setProperty("presentationMode", QStringLiteral("grid"));
        QTRY_COMPARE(panel->property("presentationMode").toString(),
                     QStringLiteral("grid"));
        QTRY_COMPARE(layout->property("presentationMode").toInt(), 3);
        layout->setProperty("density", 96.0);
        QTRY_COMPARE(firstRowColumnCount(layout), 3);
        QVERIFY(invokeWheel(panel, 120, 120, int(Qt::ControlModifier), 0, 0));
        QTRY_COMPARE(firstRowColumnCount(layout), 2);
        QVERIFY(invokeWheel(panel, -120, -120, int(Qt::ControlModifier), 0, 0));
        QTRY_COMPARE(firstRowColumnCount(layout), 3);

        // Icons follows the same rule, but begins at five smaller cells.
        panel->setProperty("presentationMode", QStringLiteral("icons"));
        QTRY_COMPARE(panel->property("presentationMode").toString(),
                     QStringLiteral("icons"));
        QTRY_COMPARE(layout->property("presentationMode").toInt(), 4);
        layout->setProperty("density", 64.0);
        QTRY_COMPARE(firstRowColumnCount(layout), 5);
        QVERIFY(invokeWheel(panel, 120, 120, int(Qt::ControlModifier), 0, 0));
        QTRY_COMPARE(firstRowColumnCount(layout), 4);
        QVERIFY(invokeWheel(panel, -120, -120, int(Qt::ControlModifier), 0, 0));
        QTRY_COMPARE(firstRowColumnCount(layout), 5);

        // Columns and Details share the compact two-pixel zoom step across
        // wheel and +/- paths.
        for (const QString &mode : {QStringLiteral("columns"),
                                    QStringLiteral("details")}) {
            panel->setProperty("presentationMode", mode);
            QTRY_COMPARE(panel->property("presentationMode").toString(),
                         mode);
            QTRY_COMPARE(layout->property("presentationMode").toInt(),
                         mode == QStringLiteral("columns") ? 1 : 2);
            layout->setProperty("density", 31.0);
            QTRY_VERIFY(qAbs(layout->property("density").toReal() - 31.0)
                        < 0.001);
            QVERIFY(panel->property("densityAdjustmentEnabled").toBool());
            QVERIFY(invokeWheel(panel, 120, 120, int(Qt::ControlModifier),
                                0, 0));
            QCOMPARE(layout->property("density").toReal(), qreal(33.0));
            QVERIFY(invoke(panel, "stepDensity", true));
            QCOMPARE(layout->property("density").toReal(), qreal(35.0));
            QVERIFY(invoke(panel, "stepDensity", false));
            QCOMPARE(layout->property("density").toReal(), qreal(33.0));
        }

        runtime->shutdown();
    }

    void gridPinchKeepsTopBrickAndFractionalOffset() {
        QVariantList catalog;
        for (int index = 0; index < 120; ++index) {
            catalog.append(folderEntry(
                QStringLiteral("folder-%1").arg(index), index,
                QStringLiteral("/tmp/folder-%1").arg(index)));
        }

        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("grid-pinch-anchor"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState(
            QStringLiteral("folder-0"), 0, {}, 1));
        view.engine()->rootContext()->setContextProperty(
            QStringLiteral("testSession"), session);

        QObject *panel = createPanel(view);
        QVERIFY(panel);
        panel->setProperty("presentationMode", QStringLiteral("grid"));
        auto *layout = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(layout);
        QVERIFY(scrollAnimation);
        view.show();
        QTRY_VERIFY(!panel->property("presentationSwitchPending").toBool());

        layout->setProperty("density", 96.0);
        QTRY_COMPARE(layout->property("density").toReal(), qreal(96));
        QTRY_VERIFY(indexGeometry(layout, 21).top() >
                    indexGeometry(layout, 18).top());
        QCOMPARE(indexGeometry(layout, 18).top(),
                 indexGeometry(layout, 20).top());

        constexpr int anchorIndex = 18;
        constexpr qreal clippedOffset = 23.75;
        const QRectF beforeGeometry = indexGeometry(layout, anchorIndex);
        QVERIFY(beforeGeometry.isValid());
        QVERIFY(invoke(panel, "setPanelContentY",
                       beforeGeometry.top() + clippedOffset, true));
        const qreal beforeViewportY = beforeGeometry.top() -
            layout->property("contentY").toReal();
        QVERIFY(qAbs(beforeViewportY + clippedOffset) < 0.001);

        QVERIFY(invoke(panel, "beginThumbnailPinch"));
        QVERIFY(invoke(panel, "updateThumbnailPinch", 1.5));
        QCOMPARE(layout->property("density").toReal(), qreal(144));
        // 340 logical pixels fit three 96px cells but only two 144px cells.
        // Index 18 starts a row in both lattices, making its identity and
        // fractional viewport position an unambiguous visual anchor.
        QCOMPARE(indexGeometry(layout, 18).top(),
                 indexGeometry(layout, 19).top());
        QVERIFY(indexGeometry(layout, 20).top() >
                indexGeometry(layout, 18).top());
        const auto assertAnchor = [&] {
            const QRectF geometry = indexGeometry(layout, anchorIndex);
            QVERIFY(geometry.isValid());
            const qreal currentContentY =
                layout->property("contentY").toReal();
            const qreal currentViewportY = geometry.top() - currentContentY;
            QVERIFY2(qAbs(currentViewportY - beforeViewportY) < 0.01,
                     qPrintable(QStringLiteral(
                         "density=%1 geometryTop=%2 contentY=%3 "
                         "viewportY=%4 expected=%5")
                         .arg(layout->property("density").toReal())
                         .arg(geometry.top())
                         .arg(currentContentY)
                         .arg(currentViewportY)
                         .arg(beforeViewportY)));
            QVERIFY(!scrollAnimation->property("running").toBool());
            QVERIFY(qAbs(session->panelScrollOffset() -
                         layout->property("contentY").toReal()) < 0.01);
        };
        assertAnchor();
        QCoreApplication::processEvents();
        QTest::qWait(20);
        assertAnchor();
        QVERIFY(invoke(panel, "finishThumbnailPinch"));
        QCoreApplication::processEvents();
        QTest::qWait(20);
        assertAnchor();

        // Reversing the gesture must restore the three-column lattice around
        // the very same semantic brick, without accumulating phase drift.
        QVERIFY(invoke(panel, "beginThumbnailPinch"));
        QVERIFY(invoke(panel, "updateThumbnailPinch", 2.0 / 3.0));
        QCOMPARE(layout->property("density").toReal(), qreal(96));
        assertAnchor();
        QVERIFY(invoke(panel, "finishThumbnailPinch"));
        QCoreApplication::processEvents();
        QTest::qWait(20);
        assertAnchor();

        // The upper endpoint is a real clamp: zooming at the first row must
        // remain exactly at zero rather than manufacturing a negative offset.
        layout->setProperty("density", 96.0);
        QVERIFY(invoke(panel, "setPanelContentY", 0.0, true));
        QVERIFY(invoke(panel, "beginThumbnailPinch"));
        QVERIFY(invoke(panel, "updateThumbnailPinch", 1.5));
        QCOMPARE(layout->property("contentY").toReal(), qreal(0));
        QCOMPARE(indexGeometry(layout, 0).top(),
                 layout->property("paddingTop").toReal());
        QVERIFY(invoke(panel, "finishThumbnailPinch"));
        QCoreApplication::processEvents();
        QCOMPARE(layout->property("contentY").toReal(), qreal(0));

        runtime->shutdown();
    }

    void columnsPreferHorizontalTrackpadGestureAndKeepVerticalWheelFallback() {
        QVariantList catalog;
        for (int index = 0; index < 120; ++index) {
            catalog.append(folderEntry(QStringLiteral("folder-%1").arg(index),
                                       index, QStringLiteral("/tmp/folder-%1").arg(index)));
        }
        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("columns-wheel-axis"));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        view.engine()->rootContext()->setContextProperty(QStringLiteral("testSession"), session);
        QObject *panel = createPanel(view);
        QVERIFY(panel);
        panel->setProperty("presentationMode", QStringLiteral("columns"));
        auto *layout = panel->findChild<QQuickItem *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_VERIFY(layout->property("contentHeight").toReal() > layout->width());

        const qreal start = layout->property("contentY").toReal();
        // Feed both physical-pixel and angle deltas. GalleryPanel selects the
        // physical axis on macOS and the angle axis on desktop mouse input,
        // so the test remains about the gesture contract on every platform.
        QVERIFY(invokeWheel(panel, 7, 7, int(Qt::NoModifier), -53, -53));
        auto *scrollAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(scrollAnimation);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(layout->property("contentY").toReal() - (start + 53)) < 0.5,
            1000);
        QTRY_VERIFY_WITH_TIMEOUT(!scrollAnimation->property("running").toBool(),
                                 1000);

        QVERIFY(invokeWheel(panel, -31, -31, int(Qt::NoModifier), 0, 0));
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(layout->property("contentY").toReal() - (start + 84)) < 0.5,
            1000);
        QTRY_VERIFY_WITH_TIMEOUT(!scrollAnimation->property("running").toBool(),
                                 1000);
    }

    void wheelKeepsOffscreenCursorAfterReflow_data() {
        QTest::addColumn<int>("cursor");
        QTest::newRow("below") << 55;
        QTest::newRow("above") << 0;
    }

    void wheelKeepsOffscreenCursorAfterReflow() {
        QFETCH(int, cursor);
        QVariantList catalog;
        for (int i = 0; i < 100; ++i)
            catalog.append(folderEntry(QString::number(i), i,
                                       QStringLiteral("/tmp/folder-%1").arg(i)));
        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("wheel-cursor"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState(QString::number(cursor), cursor, {}, 1));
        view.engine()->rootContext()->setContextProperty(QStringLiteral("testSession"), session);
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("presentationMode", QStringLiteral("details"));
        auto *layout = panel->findChild<QQuickItem *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_VERIFY(indexIsVisible(layout, cursor));
        QTRY_COMPARE(panel->property("visualCursorIndex").toInt(), cursor);

        // Leave the cursor outside the viewport, then force a layout reset
        // as can happen during panel resize or a directory refresh.
        const qreal initial = layout->property("contentY").toReal();
        const qreal delta = cursor == 0 ? -120 : 120;
        QSignalSpy changes(panel, SIGNAL(visualCursorIndexChanged()));
        QVERIFY(changes.isValid());
        QVERIFY(invokeWheel(panel, 0, delta * 5, Qt::NoModifier, 0, 0));
        QTRY_VERIFY(!panel->property("panelScrollAnimationRunning").toBool());
        QVERIFY(!indexIsVisible(layout, cursor));
        QSignalSpy resets(layout, SIGNAL(layoutReset()));
        panel->setWidth(panel->width() + 12);
        QTRY_VERIFY(!resets.isEmpty());
        const qreal start = layout->property("contentY").toReal();
        QVERIFY(invokeWheel(panel, 0, -delta, Qt::NoModifier, 0, 0));
        QTRY_VERIFY(!panel->property("panelScrollAnimationRunning").toBool());
        QVERIFY(qAbs(layout->property("contentY").toReal() - start - delta) < 0.5);
        QVERIFY(!indexIsVisible(layout, cursor));
        QCOMPARE(session->currentIndex(), cursor);
        QCOMPARE(panel->property("visualCursorIndex").toInt(), cursor);
        QCOMPARE(panel->property("pendingVisualCursorIndex").toInt(), -1);
        const qreal back = layout->property("contentY").toReal() - initial;
        QVERIFY(invokeWheel(panel, 0, back, Qt::NoModifier, 0, 0));
        QTRY_VERIFY(!panel->property("panelScrollAnimationRunning").toBool());
        QVERIFY(indexIsVisible(layout, cursor));
        QCOMPARE(panel->property("visualCursorIndex").toInt(), session->currentIndex());
        QVERIFY(changes.isEmpty());
    }

    void positionsInitialAndRecreatedAuthoritativeCursorInstantly_data() {
        QTest::addColumn<bool>("rememberViewport");
        QTest::newRow("anonymous") << false;
        QTest::newRow("remembered-path") << true;
    }

    void positionsInitialAndRecreatedAuthoritativeCursorInstantly() {
        QFETCH(bool, rememberViewport);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        QVariantList catalog;
        for (int index = 0; index < 60; ++index) {
            catalog.append(folderEntry(
                QStringLiteral("folder-%1").arg(index), index,
                directory.filePath(QStringLiteral("folder-%1").arg(index))));
        }

        QQuickView view;
        view.resize(340, 230);
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("qml-panel-instant-restore"));
        QVERIFY(session);
        QVariantMap metadata;
        if (rememberViewport)
            metadata.insert(QStringLiteral("currentPath"), directory.path());
        QVERIFY(session->applyExternalCatalog(catalog, 1, metadata));
        QVERIFY(session->applyExternalState(
            QStringLiteral("folder-55"), 55, {}, 1));
        view.engine()->rootContext()->setContextProperty(
            QStringLiteral("testSession"), session);

        QQmlComponent component(view.engine());
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryPanel {
                width: 340
                height: 230
                thumbnailHeight: 90
                session: testSession
            }
        )QML", QUrl(QStringLiteral("inline:GalleryPanelInstantRestore.qml")));
        if (component.isLoading()) {
            QSignalSpy statusSpy(&component, &QQmlComponent::statusChanged);
            statusSpy.wait(5000);
        }
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));

        auto createTrackedPanel = [&]() {
            QObject *created = component.beginCreate(
                view.engine()->rootContext());
            auto *panel = qobject_cast<QQuickItem *>(created);
            if (!panel) {
                component.completeCreate();
                return std::pair<QQuickItem *, QSignalSpy *>(nullptr, nullptr);
            }
            panel->setParentItem(view.contentItem());
            panel->setParent(&view);
            auto *animation = panel->findChild<QObject *>(
                QStringLiteral("galleryPanelScrollAnimation"));
            auto *spy = animation
                ? new QSignalSpy(animation, SIGNAL(runningChanged(bool)))
                : nullptr;
            component.completeCreate();
            return std::pair<QQuickItem *, QSignalSpy *>(panel, spy);
        };

        auto [initialPanel, initialAnimationSpy] = createTrackedPanel();
        QVERIFY(initialPanel);
        QVERIFY(initialAnimationSpy);
        QVERIFY(initialAnimationSpy->isValid());
        auto *initialLayout = initialPanel->findChild<QObject *>(
            QStringLiteral("galleryViewportItem"));
        auto *initialAnimation = initialPanel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(initialLayout);
        QVERIFY(initialAnimation);
        QVERIFY(!initialAnimation->property("running").toBool());

        view.show();
        QTRY_VERIFY_WITH_TIMEOUT(indexIsVisible(initialLayout, 55), 5000);
        QTest::qWait(250);
        QVERIFY(indexIsVisible(initialLayout, 55));
        QVERIFY(!initialAnimation->property("running").toBool());
        QVERIFY(!animationEverRan(*initialAnimationSpy));
        QVERIFY(session->panelScrollOffset() > 0);
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("folder-55"));

        // A top offset is still an explicitly saved viewport. Recreating an
        // embedder's Loader must not interpret zero as "no saved position"
        // and jump back down to a cursor which the user intentionally left
        // outside the viewport.
        QVERIFY(invoke(initialPanel, "setPanelContentY", qreal(0), true));
        QTRY_COMPARE(initialLayout->property("contentY").toReal(), qreal(0));
        QCOMPARE(session->panelScrollOffset(), qreal(0));
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("folder-55"));

        delete initialAnimationSpy;
        delete initialPanel;

        auto [topPanel, topAnimationSpy] = createTrackedPanel();
        QVERIFY(topPanel);
        QVERIFY(topAnimationSpy);
        QVERIFY(topAnimationSpy->isValid());
        auto *topLayout = topPanel->findChild<QObject *>(
            QStringLiteral("galleryViewportItem"));
        auto *topAnimation = topPanel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(topLayout);
        QVERIFY(topAnimation);
        QTRY_COMPARE(topLayout->property("count").toInt(), 60);
        QTRY_COMPARE(topLayout->property("contentY").toReal(), qreal(0));
        QTest::qWait(250);
        QCOMPARE(topLayout->property("contentY").toReal(), qreal(0));
        QVERIFY(!indexIsVisible(topLayout, 55));
        QCOMPARE(topPanel->property("visualCursorIndex").toInt(), 55);
        QCOMPARE(topPanel->property("pendingVisualCursorIndex").toInt(), -1);
        QVERIFY(!topAnimation->property("running").toBool());
        QVERIFY(!animationEverRan(*topAnimationSpy));

        delete topAnimationSpy;
        delete topPanel;
        QVERIFY(session->applyExternalState(
            QStringLiteral("folder-0"), 0, {}, 2));

        auto [recreatedPanel, recreatedAnimationSpy] = createTrackedPanel();
        QVERIFY(recreatedPanel);
        QVERIFY(recreatedAnimationSpy);
        QVERIFY(recreatedAnimationSpy->isValid());
        auto *recreatedLayout = recreatedPanel->findChild<QObject *>(
            QStringLiteral("galleryViewportItem"));
        auto *recreatedAnimation = recreatedPanel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(recreatedLayout);
        QVERIFY(recreatedAnimation);
        QVERIFY(!recreatedAnimation->property("running").toBool());

        QTRY_VERIFY_WITH_TIMEOUT(indexIsVisible(recreatedLayout, 0), 5000);
        QTest::qWait(250);
        QVERIFY(indexIsVisible(recreatedLayout, 0));
        QVERIFY(!recreatedAnimation->property("running").toBool());
        QVERIFY(!animationEverRan(*recreatedAnimationSpy));
        QCOMPARE(session->panelScrollOffset(), qreal(0));
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("folder-0"));

        delete recreatedAnimationSpy;
        delete recreatedPanel;
        // The cursor can move in another presentation while this panel is
        // detached. A rewrap during construction must not adopt the old top
        // offset as the saved viewport for the new, off-screen cursor.
        QVERIFY(session->applyExternalState(
            QStringLiteral("folder-50"), 50, {}, 3));
        QCOMPARE(session->panelViewportStateAvailable(), rememberViewport);
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("folder-0"));
        auto [movedPanel, movedAnimationSpy] = createTrackedPanel();
        QVERIFY(movedPanel);
        QVERIFY(movedAnimationSpy);
        movedPanel->setWidth(360);
        auto *movedLayout = movedPanel->findChild<QObject *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(movedLayout);
        QTRY_VERIFY_WITH_TIMEOUT(indexIsVisible(movedLayout, 50), 1000);
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("folder-50"));
        QVERIFY(!animationEverRan(*movedAnimationSpy));
        delete movedAnimationSpy;
        runtime->shutdown();
    }

    void detailsPathChangeCentersCursorBeforePaintingCatalog() {
        QVariantList firstCatalog;
        QVariantList secondCatalog;
        for (int index = 0; index < 80; ++index) {
            firstCatalog.append(folderEntry(
                QStringLiteral("first-%1").arg(index), index,
                QStringLiteral("/first/folder-%1").arg(index)));
            secondCatalog.append(folderEntry(
                QStringLiteral("second-%1").arg(index), index,
                QStringLiteral("/second/folder-%1").arg(index)));
        }

        QQuickView view;
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        view.resize(340, 230);
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-path-centered-restore"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(firstCatalog, 1, {
            {QStringLiteral("currentPath"), QStringLiteral("/first")},
        }));
        QVERIFY(session->applyExternalState(
            QStringLiteral("first-0"), 0, {}, 1));
        view.engine()->rootContext()->setContextProperty(
            QStringLiteral("testSession"), session);

        QObject *panel = createPanel(view);
        QVERIFY(panel);
        QVERIFY(panel->setProperty("devicePixelRatio", view.devicePixelRatio()));
        panel->setProperty("presentationMode", QStringLiteral("details"));
        panel->setProperty("density", 30.0);
        auto *layout = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(layout);
        QVERIFY(scrollAnimation);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(panel->property("devicePixelRatio").toReal(), view.devicePixelRatio());
        QTRY_VERIFY(!panel->property("presentationSwitchPending").toBool());
        QTRY_COMPARE(layout->property("count").toInt(), 80);

        const qreal rememberedFirstContentY = indexGeometry(layout, 6).top() + 3;
        layout->setProperty("contentY", rememberedFirstContentY);
        session->setPanelScrollOffset(rememberedFirstContentY);
        session->setPanelViewportCursorEntryId(QStringLiteral("first-0"));

        // A cache miss publishes a small provisional catalog while the VFS
        // read is in flight. It must remain hidden instead of flashing an
        // almost-empty panel.
        QVERIFY(session->applyExternalCatalog(
            QVariantList{secondCatalog.constFirst()}, 2, {
            {QStringLiteral("currentPath"), QStringLiteral("/second")},
            {QStringLiteral("catalogProvisional"), true},
        }));
        QVERIFY(panel->property("pathViewportPlacementPending").toBool());
        QCOMPARE(layout->opacity(), qreal(0));

        QVERIFY(session->applyExternalCatalog(secondCatalog, 3, {
            {QStringLiteral("currentPath"), QStringLiteral("/second")},
            {QStringLiteral("deferCatalogReady"), true},
        }));
        QVERIFY(session->applyExternalState(
            QStringLiteral("second-50"), 50, {}, 3));
        session->setExternalCatalogReady(true);

        // The Details layout already has valid geometry, so the authoritative
        // index completes placement synchronously without an extra event-loop
        // or frame boundary.
        QVERIFY(!panel->property("pathViewportPlacementPending").toBool());
        auto *placementTimer = panel->findChild<QObject *>(
            QStringLiteral("galleryPathViewportPlacementTimer"));
        QVERIFY(placementTimer);
        QVERIFY(!placementTimer->property("running").toBool());
        QCOMPARE(layout->opacity(), qreal(1));
        QVERIFY(!scrollAnimation->property("running").toBool());
        verifyCenteredDetails(view, layout, 50);
        QVERIFY(qAbs(session->panelScrollOffset()
                     - layout->property("contentY").toReal()) < 0.51);
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("second-50"));

        // A remembered viewport keeps the same top row, even with a different
        // cursor. A partial offset from wheel scrolling snaps to its edge.
        QVERIFY(session->applyExternalCatalog(firstCatalog, 4, {
            {QStringLiteral("currentPath"), QStringLiteral("/first")},
            {QStringLiteral("deferCatalogReady"), true},
        }));
        QVERIFY(session->applyExternalState(
            QStringLiteral("first-40"), 40, {}, 4));
        session->setExternalCatalogReady(true);
        QVERIFY(!panel->property("pathViewportPlacementPending").toBool());
        QCOMPARE(layout->opacity(), qreal(1));
        QVERIFY(qAbs(layout->property("contentY").toReal()
                     - indexGeometry(layout, 6).top()) < 0.01);
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("first-0"));
        QCOMPARE(session->panelScrollOffset(), layout->property("contentY").toReal());

        // A layout reset can queue a second reveal of the new cursor after
        // path placement. A bottom-edge reveal must not clip the first row.
        QVERIFY(invoke(panel, "restoreScrollOrEnsureCursor"));
        const qreal offset = layout->property("contentY").toReal();
        const QRectF cursor = indexGeometry(layout, 40);
        QVERIFY(cursor.bottom() <= offset + layout->height() + .01);
        QVERIFY(cursor.top() >= offset - .01);
        const int first = qFloor((offset + .001) / cursor.height());
        const qreal clipped = (offset - indexGeometry(layout, first).top()) * view.devicePixelRatio();
        QVERIFY2(qAbs(clipped) < .01, qPrintable(QString("top clipped by %1 physical px").arg(clipped)));
        QCOMPARE(session->panelViewportCursorEntryId(), QStringLiteral("first-40"));
        QSignalSpy swaps(&view, &QQuickWindow::frameSwapped);
        view.update();
        QTRY_VERIFY(!swaps.isEmpty());
        QVERIFY(qAbs(layout->property("contentY").toReal() - offset) < .01);
        QVERIFY(!view.grabWindow().isNull());

        runtime->shutdown();
    }

    void tilesPathChangeKeepsCompleteTopRow_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("label");
        QTest::newRow("grid") << QStringLiteral("grid") << QStringLiteral("galleryGridLabel-");
        QTest::newRow("masonry") << QStringLiteral("masonry") << QStringLiteral("galleryMasonryLabel-");
        QTest::newRow("icons") << QStringLiteral("icons") << QStringLiteral("galleryIconsLabel-");
    }

    void tilesPathChangeKeepsCompleteTopRow() {
        QFETCH(QString, mode);
        QFETCH(QString, label);
        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("tiles-path-") + mode);
        QVERIFY(session);
        QVariantList catalog;
        for (int i = 0; i < 180; ++i)
            catalog.append(folderEntry(QString::number(i), i, QStringLiteral("/parent/folder-%1").arg(i)));
        const auto up = folderEntry(QStringLiteral("up"), 0, QStringLiteral("/parent/child/.."));
        QVERIFY(session->applyExternalCatalog({up}, 1, {
            {QStringLiteral("currentPath"), QStringLiteral("/parent/child")},
        }));
        QVERIFY(session->applyExternalState(QStringLiteral("up"), 0, {}, 1));
        view.engine()->rootContext()->setContextProperty(QStringLiteral("testSession"), session);
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view));
        QVERIFY(panel);
        panel->setSize({560, 484});
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("presentationMode", mode);
        panel->setProperty("density", 93);
        auto *layout = panel->findChild<QQuickItem *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_VERIFY(!panel->property("presentationSwitchPending").toBool());
        QVERIFY(invoke(panel, "beginPresentationStateUpdate", false));
        QVERIFY(session->applyExternalCatalog(catalog, 2, {
            {QStringLiteral("currentPath"), QStringLiteral("/parent")},
            {QStringLiteral("deferCatalogReady"), true},
        }));
        QVERIFY(session->applyExternalState(QStringLiteral("93"), 93, {}, 2));
        session->setExternalCatalogReady(true);
        QVERIFY(invoke(panel, "endPresentationStateUpdate", false));
        QVERIFY(invoke(panel, "ensureCurrentVisible", false, 0));
        QVERIFY(!panel->property("pathViewportPlacementPending").toBool());
        const auto verifyRow = [&] {
            const auto offset = layout->property("contentY").toReal();
            QVERIFY(offset > 0);
            const auto cursor = indexGeometry(layout, 93);
            QCOMPARE(layout->property("currentIndex").toInt(), 93);
            QVERIFY(cursor.top() >= offset - .01);
            QVERIFY(cursor.bottom() <= offset + layout->height() + .01);
            const auto rows = layout->property("visibleIndexes").toList();
            QVERIFY(!rows.isEmpty());
            // Masonry requests touching bands too. A row ending on the
            // clip edge contributes no pixels inside the viewport.
            int first = -1;
            for (const auto &row : rows) {
                if (indexGeometry(layout, row.toInt()).bottom() > offset + .001) {
                    first = row.toInt();
                    break;
                }
            }
            QVERIFY(first >= 0);
            const auto top = indexGeometry(layout, first);
            const auto y = (top.top() - offset) * view.devicePixelRatio();
            QVERIFY2(qAbs(y) < .01, qPrintable(QString("tile row %1 at %2 physical px").arg(first).arg(y)));
            QVERIFY(layout->findChild<QQuickItem *>(label + QString::number(first)));
        };
        verifyRow();
        if (mode == QStringLiteral("icons")) {
            // Wait for the worker to replace the four-line placeholders far
            // above the viewport, then cover the queued offset restore too.
            const auto rowHeight = indexGeometry(layout, 93).height();
            QVERIFY(rowHeight < indexGeometry(layout, 0).height());
            QTRY_COMPARE(indexGeometry(layout, 0).height(), rowHeight);
        }
        QSignalSpy swaps(&view, &QQuickWindow::frameSwapped);
        view.update();
        QTRY_VERIFY(!swaps.isEmpty());
        verifyRow();
        const auto capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        const auto prefix = qEnvironmentVariable("ZOIN_TEST_PATH_CAPTURE");
        if (!prefix.isEmpty())
            QVERIFY(capture.save(prefix + mode + ".png"));
        int captions = 0, icons = 0;
        for (auto *leaf : layout->findChildren<QQuickItem *>()) {
            if (!leaf->isVisible())
                continue;
            // With native culling a retained delegate can be visible to
            // QQuickItem while its entire subtree is outside the scene.
            bool culled = false;
            for (auto *item = leaf; item && item != layout; item = item->parentItem()) {
                const auto sceneVisible = item->property("sceneVisible");
                if (sceneVisible.isValid() && !sceneVisible.toBool()) {
                    culled = true;
                    break;
                }
            }
            if (culled)
                continue;
            const auto name = leaf->objectName();
            if (name.startsWith(label))
                ++captions;
            else if (name.startsWith("galleryFallbackIcon-")
                    || name.startsWith("gallerySourceColorIcon-")
                    || name.startsWith("galleryFallbackMarker-"))
                ++icons;
            else
                continue;
            const auto origin = leaf->mapToItem(view.contentItem(), QPointF());
            const auto px = origin * view.devicePixelRatio();
            QVERIFY2(qAbs(px.x() - qRound(px.x())) < .01 && qAbs(px.y() - qRound(px.y())) < .01,
                qPrintable(QString("%1 at physical %2, %3").arg(name).arg(px.x()).arg(px.y())));
            QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
        }
        QVERIFY(captions > 0);
        QVERIFY(icons > 0);
        runtime->shutdown();
    }

    void detailsPathChangeWaitsThroughOverlappingIdRemap() {
        QVariantList firstCatalog;
        QVariantList secondCatalog;
        for (int index = 0; index < 80; ++index) {
            firstCatalog.append(folderEntry(
                QStringLiteral("shared-%1").arg(index), index,
                QStringLiteral("/first/folder-%1").arg(index)));
            const int reorderedId = index == 5 ? 50
                                  : index == 50 ? 5 : index;
            secondCatalog.append(folderEntry(
                QStringLiteral("shared-%1").arg(reorderedId), index,
                QStringLiteral("/second/folder-%1").arg(reorderedId)));
        }

        QQuickView view;
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        view.resize(340, 230);
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-overlapping-id-remap"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(firstCatalog, 1, {
            {QStringLiteral("currentPath"), QStringLiteral("/first")},
        }));
        QVERIFY(session->applyExternalState(
            QStringLiteral("shared-50"), 50, {}, 1));
        view.engine()->rootContext()->setContextProperty(
            QStringLiteral("testSession"), session);

        QObject *panel = createPanel(view);
        QVERIFY(panel);
        QVERIFY(panel->setProperty("devicePixelRatio", view.devicePixelRatio()));
        panel->setProperty("presentationMode", QStringLiteral("details"));
        panel->setProperty("density", 30.0);
        auto *layout = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryViewportItem"));
        auto *placementTimer = panel->findChild<QObject *>(
            QStringLiteral("galleryPathViewportPlacementTimer"));
        QVERIFY(layout);
        QVERIFY(placementTimer);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(panel->property("devicePixelRatio").toReal(), view.devicePixelRatio());
        QTRY_VERIFY(!panel->property("presentationSwitchPending").toBool());
        QTRY_COMPARE(layout->property("count").toInt(), 80);

        QVERIFY(session->applyExternalCatalog(secondCatalog, 2, {
            {QStringLiteral("currentPath"), QStringLiteral("/second")},
            {QStringLiteral("deferCatalogReady"), true},
        }));
        QCOMPARE(session->currentIndex(), 5);
        QCOMPARE(session->cursorEntryId(), QStringLiteral("shared-50"));
        // The shared ID remaps before catalogRevisionChanged. It is not the
        // host's authoritative destination and must leave the replacement
        // hidden with its zero-delay fallback still armed.
        QVERIFY(panel->property("pathViewportPlacementPending").toBool());
        QVERIFY(!panel->property("pathViewportCatalogReady").toBool());
        QVERIFY(placementTimer->property("running").toBool());
        QCOMPARE(layout->opacity(), qreal(0));

        QVERIFY(session->applyExternalState(
            QStringLiteral("shared-70"), 70, {}, 2));
        session->setExternalCatalogReady(true);
        QVERIFY(!panel->property("pathViewportPlacementPending").toBool());
        QVERIFY(!placementTimer->property("running").toBool());
        QCOMPARE(layout->opacity(), qreal(1));
        verifyCenteredDetails(view, layout, 70);
        QCOMPARE(session->panelViewportCursorEntryId(),
                 QStringLiteral("shared-70"));

        runtime->shutdown();
    }

    void restoresWheelZoomAnimatedScrollAndPinchResize() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        QVariantList catalog;
        for (int index = 0; index < 28; ++index) {
            const QString path = directory.filePath(
                QStringLiteral("image-%1.png").arg(index));
            QImage image(QSize(160 + index, 100 + index),
                         QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor::fromHsv((index * 29) % 360, 180, 220));
            QVERIFY(image.save(path));
            catalog.append(imageEntry(
                QStringLiteral("image-%1").arg(index), index, path));
        }

        QQuickView view;
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("qml-panel-gestures"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState(
            QStringLiteral("image-0"), 0, {}, 1));
        view.engine()->rootContext()->setContextProperty(
            QStringLiteral("testSession"), session);

        QObject *panel = createPanel(view);
        QVERIFY(panel);
        view.show();

        auto *layout = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        auto *pinchArea = panel->findChild<QObject *>(
            QStringLiteral("galleryPinchArea"));
        QVERIFY(layout);
        QVERIFY(scrollAnimation);
        QVERIFY(pinchArea);
        QSignalSpy layoutReset(layout, SIGNAL(layoutReset()));
        QVERIFY(layoutReset.isValid());

        QTRY_VERIFY_WITH_TIMEOUT(
            layout->property("contentHeight").toReal() > layout->height(),
            5000);

        // Discrete mouse-wheel input still eases toward its destination;
        // precision trackpad packets have a separate immediate contract.
        const qreal beforeScroll = layout->property("contentY").toReal();
        QVERIFY(invokeWheel(panel, 0, -120, int(Qt::NoModifier), 0, 0));
        QCOMPARE(layout->property("contentY").toReal(), beforeScroll);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->property("contentY").toReal() > beforeScroll, 1000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !scrollAnimation->property("running").toBool(), 1000);
        // Metadata/layout completion may land in the same event-loop turn as
        // the animation's final frame. The panel immediately reconciles that
        // final clamped offset, but the two notify signals are not ordered.
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(session->panelScrollOffset()
                 - layout->property("contentY").toReal()) < 0.5, 1000);

        // Ctrl-wheel keeps its original role: change masonry density rather
        // than scrolling the viewport, with MasonryLayout selecting the next
        // useful column count and scheduling new thumbnail decodes.
        const int beforeWheelZoom = layout->property("targetHeight").toInt();
        const int resetsBeforeWheelZoom = layoutReset.size();
        QVERIFY(invokeWheel(panel, 120, 120, int(Qt::ControlModifier), 0, 0));
        QVERIFY(layout->property("targetHeight").toInt() > beforeWheelZoom);
        QCOMPARE(panel->property("thumbnailHeight").toInt(),
                 layout->property("targetHeight").toInt());
        QVERIFY(layoutReset.size() > resetsBeforeWheelZoom);

        // Pinch follows the original continuous scale with exact 30..500
        // limits, and only asks for new thumbnail decodes when it finishes.
        QVERIFY(invoke(panel, "beginThumbnailPinch"));
        const int pinchStart = layout->property("targetHeight").toInt();
        QVERIFY(invoke(panel, "updateThumbnailPinch", 0.01));
        QCOMPARE(layout->property("targetHeight").toInt(), 30);
        QCOMPARE(panel->property("thumbnailHeight").toInt(), 30);
        const int resetsBeforePinchFinish = layoutReset.size();
        QVERIFY(invoke(panel, "finishThumbnailPinch"));
        QVERIFY(pinchStart != layout->property("targetHeight").toInt());
        QVERIFY(layoutReset.size() > resetsBeforePinchFinish);
        QCOMPARE(panel->property("thumbnailPinchStartHeight").toInt(), 0);

        QVERIFY(invoke(panel, "beginThumbnailPinch"));
        QVERIFY(invoke(panel, "updateThumbnailPinch", 100.0));
        QCOMPARE(layout->property("targetHeight").toInt(), 500);
        QVERIFY(invoke(panel, "finishThumbnailPinch"));

        runtime->shutdown();
    }
};

QTEST_MAIN(GalleryPanelGestureTest)
#include "GalleryPanelGestureTest.moc"
