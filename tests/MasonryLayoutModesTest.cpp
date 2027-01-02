#include <QtQml/private/qabstractanimationjob_p.h>
#include <QQmlPropertyMap>
#include "FileListModel.h"
#include "DecodeManager.h"
#include "PersistentDerivedImageCache.h"
#include "MasonryLayout.h"
#include "GalleryPixelGrid.h"
#include "GalleryIconTextMeasurer.h"
#include "GalleryVectorUploadGate.h"
#include "GalleryThumbnailImage.h"
#include "GalleryViewportMotion.h"
#include "GalleryScrollAnimation.h"
#include "GalleryAnimationClock.h"
#include <ZoinGallery/PixelGrid.h>
#include <QSGTransformNode>
#include <QtQuick/private/qquickitem_p.h>
#include <QtQuick/private/qquickimagebase_p_p.h>
#include "SvgCursor.h"
#include "tests/DirectoryPreviewFixture.h"

#include <ZoinGallery/GalleryRuntime.h>
#include <ZoinGallery/GallerySession.h>

#include "src/embed/DecodeSizePolicy.h"
#include "src/embed/ExternalCatalogModel.h"

#include <QCoreApplication>
#include <QAccessible>
#include <QStandardItemModel>
#include <QColor>
#include <QColorSpace>
#include <QCursor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QImage>
#include <QKeyEvent>
#include <QElapsedTimer>
#include <QEvent>
#include <QParallelAnimationGroup>
#include <QPointer>
#include <QMap>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlProperty>
#include <QQuickImageProvider>
#include <QQuickView>
#include <QScreen>
#include <QScopeGuard>
#include <QSGRendererInterface>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QtTest>
#include <QFontMetricsF>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>

#if defined(Q_OS_MACOS)
#include <CoreGraphics/CoreGraphics.h>
#endif

namespace {

class DelegateBookkeepingObserver final : public QObject {
public:
    int componentChanges = 0;
    int vectorUseChanges = 0;

protected:
    bool eventFilter(QObject *, QEvent *event) override {
        if (event->type() == QEvent::DynamicPropertyChange) {
            const auto *change = static_cast<QDynamicPropertyChangeEvent *>(event);
            componentChanges += change->propertyName() == "_zoinGalleryDelegateComponent";
            vectorUseChanges += change->propertyName() == "_zoinGalleryVectorSceneUse";
        }
        return false;
    }
};

QVariantMap catalogEntry(int index, const QString &path = {}) {
    const QFileInfo info(path);
    return {
        {QStringLiteral("entryId"),
         QStringLiteral("layout-entry-%1").arg(index)},
        {QStringLiteral("index"), index},
        {QStringLiteral("name"), path.isEmpty()
             ? QStringLiteral("entry-%1.txt").arg(index)
             : info.fileName()},
        {QStringLiteral("localPath"), path},
        {QStringLiteral("isDir"), false},
        {QStringLiteral("isImage"), !path.isEmpty()},
        {QStringLiteral("selected"), false},
        {QStringLiteral("mtimeNs"), path.isEmpty()
             ? qint64(index + 1)
             : info.lastModified().toMSecsSinceEpoch() * 1'000'000},
        {QStringLiteral("size"), path.isEmpty()
             ? qint64(index * 17 + 1) : info.size()},
    };
}

QVariantList plainCatalog(int count) {
    QVariantList result;
    result.reserve(count);
    for (int index = 0; index < count; ++index) {
        result.append(catalogEntry(index));
    }
    return result;
}

QVariantList prefixedCatalog(const QString &prefix, int count) {
    QVariantList result;
    result.reserve(count);
    for (int index = 0; index < count; ++index) {
        QVariantMap entry = catalogEntry(index);
        entry[QStringLiteral("entryId")] = QStringLiteral("%1-entry-%2")
            .arg(prefix).arg(index);
        const bool image = index % 4 == 0;
        entry[QStringLiteral("name")] = QStringLiteral("%1-%2.%3")
            .arg(prefix).arg(index).arg(
                image ? QStringLiteral("png") : QStringLiteral("txt"));
        entry[QStringLiteral("localPath")] = QStringLiteral(
            "D:/synthetic/%1/%2.%3").arg(prefix).arg(index).arg(
                image ? QStringLiteral("png") : QStringLiteral("txt"));
        entry[QStringLiteral("isImage")] = image;
        result.append(std::move(entry));
    }
    return result;
}

class CompactIconProvider final : public QQuickImageProvider {
public:
    explicit CompactIconProvider(bool checker = false)
        : QQuickImageProvider(QQuickImageProvider::Image), m_checker(checker) {}
    QSize lastRequestedSize;
    QSize chevronRequestedSize;
    bool recordRequests = false;
    QList<QPair<QString, QSize>> requests;

    QImage requestImage(const QString &id,
                        QSize *size,
                        const QSize &requestedSize) override {
        const QSize imageSize = requestedSize.isValid()
            ? requestedSize : QSize(16, 16);
        if (recordRequests) requests.append({id, requestedSize});
        if (id.contains("chevron-"))
            chevronRequestedSize = requestedSize;
        if (size) {
            *size = imageSize;
        }
        QImage image(imageSize, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::white);
        if (m_checker) {
            lastRequestedSize = requestedSize;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    if ((x + y) % 2)
                        image.setPixel(x, y, 0);
        }
        return image;
    }
private:
    bool m_checker;
};

QObject *createPanel(QQuickView &view, QObject *session,
                     const QString &contextName,
                     const QString &initialPresentationMode =
                         QStringLiteral("masonry"), qreal initialDpr = 1) {
    view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
    view.engine()->rootContext()->setContextProperty(contextName, session);
    auto *component = new QQmlComponent(view.engine(), &view);
    const QByteArray source = QString(R"QML(
        import QtQuick
        import ZoinGallery 1.0
        GalleryPanel {
            objectName: "modesTestPanel"
            width: 640
            height: 360
            session: %1
            presentationMode: "%2"
            autoFocus: false
            devicePixelRatio: %3
            debugLayoutZones: false
        }
    )QML").arg(contextName, initialPresentationMode, QString::number(initialDpr)).toUtf8();
    component->setData(source, QUrl(QStringLiteral("inline:ModesPanel.qml")));
    if (component->isLoading()) {
        QSignalSpy statusSpy(component, &QQmlComponent::statusChanged);
        statusSpy.wait(5000);
    }
    if (!component->isReady()) {
        qWarning().noquote() << component->errorString();
        return nullptr;
    }
    QObject *root = component->create(view.engine()->rootContext());
    if (!root) {
        qWarning().noquote() << component->errorString();
        return nullptr;
    }
    view.setContent(QUrl(QStringLiteral("inline:ModesPanel.qml")),
                    component, root);
    view.show();
    return root;
}

bool viewportAtRest(QObject *panel, MasonryLayout *layout) {
    if (panel->property("cursorPixelAlignmentSuspended").toBool()) return false;
    for (const auto &index : layout->visibleIndexes()) {
        auto *tile = layout->itemForIndex(index.toInt());
        if (tile && tile->property("geometryAnimationRunning").toBool()) return false;
    }
    return true;
}

bool captionHasInk(const QImage &frame, QQuickItem *text) {
    const auto dpr = text->window()->devicePixelRatio();
    const auto target = text->property("color").value<QColor>();
    const auto rect = QRect((text->mapToScene({}) * dpr).toPoint(),
                            (text->size() * dpr).toSize()).intersected(frame.rect());
    for (int y = rect.top(); y <= rect.bottom(); ++y) {
        for (int x = rect.left(); x <= rect.right(); ++x) {
            const auto pixel = frame.pixelColor(x, y);
            if (qAbs(target.red() - pixel.red()) + qAbs(target.green() - pixel.green())
                + qAbs(target.blue() - pixel.blue()) < 80) return true;
        }
    }
    return false;
}

bool configureCaptionFont(QObject *panel) {
#ifdef Q_OS_WIN
    // Windows' empty-family fallback can select the bitmap MS Sans Serif
    // font, which DirectWrite cannot load. Use the same face as the host.
    return QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0
        && QQmlProperty::write(panel, "metrics.panelFontFamily", QStringLiteral("Segoe UI"));
#else
    Q_UNUSED(panel)
    return true;
#endif
}

bool setPanelObjectProperties(QObject *panel, const char *propertyName,
                              const QVariantMap &values) {
    if (!panel) {
        return false;
    }
    QObject *target = panel->property(propertyName).value<QObject *>();
    if (!target) {
        return false;
    }
    for (auto it = values.cbegin(); it != values.cend(); ++it) {
        QQmlProperty property(target, it.key());
        if (!property.isValid() || !property.write(it.value())) {
            return false;
        }
    }
    return true;
}

bool rectInside(const QRectF &outer, const QRectF &inner) {
    constexpr qreal epsilon = 0.51;
    return outer.isValid() && !outer.isEmpty() &&
        inner.isValid() && !inner.isEmpty() &&
        inner.left() >= outer.left() - epsilon &&
        inner.top() >= outer.top() - epsilon &&
        inner.right() <= outer.right() + epsilon &&
        inner.bottom() <= outer.bottom() + epsilon;
}

bool visibleInScene(QQuickItem *item) {
    if (!item || !item->isVisible()) return false;
    for (auto *ancestor = item; ancestor; ancestor = ancestor->parentItem()) {
        if (ancestor->metaObject()->indexOfProperty("sceneVisible") >= 0
            && !ancestor->property("sceneVisible").toBool()) return false;
    }
    return true;
}

QQuickItem *findVisualItem(QQuickItem *root, const QString &objectName) {
    if (!root) {
        return nullptr;
    }
    QQuickItem *hiddenMatch = nullptr;
    QList<QQuickItem *> pending{root};
    while (!pending.isEmpty()) {
        QQuickItem *item = pending.takeLast();
        if (item->objectName() == objectName) {
            if (visibleInScene(item)) {
                return item;
            }
            hiddenMatch = item;
        }
        pending.append(item->childItems());
    }
    return hiddenMatch;
}

QString visualCapturePath(const QString &fileName,
                          const QString &fallbackPath) {
    const QString captureDirectory = qEnvironmentVariable(
        "F4_QT_PIXEL_CAPTURE_DIR").trimmed();
    if (captureDirectory.isEmpty()) {
        return fallbackPath;
    }
    if (!QDir().mkpath(captureDirectory)) {
        return fallbackPath;
    }
    return QDir(captureDirectory).filePath(fileName);
}

bool invokeEnsureCurrentVisible(
        QObject *panel, bool animate = false,
        const QVariant &keyboardRevealDirection = QVariant()) {
    return QMetaObject::invokeMethod(
        panel, "ensureCurrentVisible", Qt::DirectConnection,
        Q_ARG(QVariant, QVariant(animate)),
        Q_ARG(QVariant, keyboardRevealDirection));
}

bool indexIntersectsViewport(const MasonryLayout *layout, int index) {
    const QRectF geometry = layout->indexGeometry(index);
    if (!geometry.isValid() || geometry.isEmpty()) {
        return false;
    }
    constexpr qreal epsilon = 0.51;
    if (layout->presentationMode() == MasonryLayout::Columns) {
        return geometry.right() >= layout->contentY() - epsilon &&
            geometry.left() <= layout->contentY() + layout->columnCount() * geometry.width() + epsilon;
    }
    return geometry.bottom() >= layout->contentY() - epsilon &&
        geometry.top() <= layout->contentY() + layout->height() + epsilon;
}

bool indexHasPaintedAreaInViewport(const MasonryLayout *layout, int index) {
    const QRectF geometry = layout->indexGeometry(index);
    if (!geometry.isValid() || geometry.isEmpty()) {
        return false;
    }
    if (layout->presentationMode() == MasonryLayout::Columns) {
        const qreal left = layout->contentY();
        const qreal right = left + layout->columnCount() * geometry.width();
        return geometry.left() < right - 1e-6 && geometry.right() > left + 1e-6;
    }
    const qreal top = layout->contentY();
    const qreal bottom = top + layout->height();
    return geometry.top() < bottom && geometry.bottom() > top;
}

} // namespace

class MasonryLayoutModesTest : public QObject {
    Q_OBJECT

private slots:
    void pixelGridScopeDefersDirtyLeavesDuringMotionAt175Percent_data();
    void pixelGridScopeDefersDirtyLeavesDuringMotionAt175Percent();
    void unassignedDelegateHasNoHoverOrCursor_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"masonry", "grid", "icons", "details", "columns"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }
    void unassignedDelegateHasNoHoverOrCursor() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("unassigned-delegate-state");
        QVERIFY(session->applyExternalCatalog(plainCatalog(8), 1));
        auto *panel = createPanel(view, session, "unassignedSession", mode);
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(layout->itemForIndex(0));
        auto *entry = layout->itemForIndex(0);
        auto *cursor = panel->property("cursorController").value<QObject *>();
        QVERIFY(cursor);
        QVERIFY(panel->setProperty("hoveredIndex", -1));
        QVERIFY(cursor->setProperty("visualCursorIndex", -1));
        QVERIFY(entry->setProperty("viewIndex", -1));
        QVERIFY2(!entry->property("pointerHovered").toBool(),
                 "Two unassigned indices must not match as a hovered row");
        QVERIFY2(!entry->property("current").toBool(),
                 "Two unassigned indices must not match as a current row");
        QVERIFY(entry->setProperty("viewIndex", 0));
        QVERIFY(panel->setProperty("hoveredIndex", 0));
        QVERIFY(cursor->setProperty("visualCursorIndex", 0));
        QVERIFY(entry->property("pointerHovered").toBool());
        QVERIFY(entry->property("current").toBool());
        // Recycling must also clear both states while the panel still points
        // at the old row, and leave valid matches reactive after reassignment.
        QVERIFY(entry->setProperty("viewIndex", -1));
        QVERIFY(!entry->property("pointerHovered").toBool());
        QVERIFY(!entry->property("current").toBool());
        QVERIFY(panel->setProperty("hoveredIndex", -1));
        QVERIFY(cursor->setProperty("visualCursorIndex", -1));
        QVERIFY(!entry->property("pointerHovered").toBool());
        QVERIFY(!entry->property("current").toBool());
    }
    void previewScalarsPublishOneCommittedRectangle() {
        GalleryDelegateItem item;
        const auto matches = [&]() {
            const QRectF rect = item.previewRect();
            return item.property("previewX").isValid()
                && item.property("previewX").toReal() == rect.x()
                && item.property("previewY").toReal() == rect.y()
                && item.property("previewWidth").toReal() == rect.width()
                && item.property("previewHeight").toReal() == rect.height();
        };
        QVERIFY2(matches(), "Scalar preview geometry must expose the committed rectangle");
        int notifications = 0;
        bool observersSawCommittedGeometry = true;
        connect(&item, &GalleryDelegateItem::previewRectChanged, &item, [&] {
            ++notifications;
            observersSawCommittedGeometry &= matches();
        });
        const QRectF rect(3.0 / 1.75, 7.0 / 1.75, 53.0 / 1.75, 109.0 / 1.75);
        item.setPreviewRect(rect);
        QVERIFY(matches());
        item.setPreviewRect(rect);
        QCOMPARE(notifications, 1);
        item.setPreviewRect(QRectF());
        QCOMPARE(notifications, 2);
        QVERIFY(observersSawCommittedGeometry);
        QVERIFY(matches());
    }
    void groupHeaderPixelGridAndSpacing_data() {
        QTest::addColumn<bool>("checkSpacing");
        QTest::addColumn<bool>("checkRaster");
        QTest::addColumn<QString>("title");
        QTest::addColumn<bool>("collapsed");
        QTest::newRow("spacing-input") << true << false << QString("Folders") << false;
        QTest::newRow("ancestor-pixel-grid") << false << false << QString("Folders") << false;
        QTest::newRow("physical-raster") << false << true << QString("Folders") << false;
        QTest::newRow("descender-center") << false << false << QString("Alpha") << false;
        QTest::newRow("collapsed-center") << false << false << QString("No data") << true;
        QTest::newRow("uppercase-center") << false << false << QString("FOLDERS") << false;
        QTest::newRow("deep-descender-center") << false << false << QString("gypq") << true;
    }

    void groupHeaderPixelGridAndSpacing() {
        QFETCH(bool, checkSpacing);
        QFETCH(bool, checkRaster);
        QFETCH(QString, title);
        QFETCH(bool, collapsed);
        const QFont originalFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([originalFont] {
            QGuiApplication::setFont(originalFont);
        });
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
#endif
        QQuickView view;
        auto *rasterProvider = new CompactIconProvider(true);
        view.engine()->addImageProvider("header-raster", rasterProvider);
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("header-pixel-input");
        QVERIFY(session->applyExternalCatalog(plainCatalog(4), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "headerPixelSession"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        // Use a real SVG so the rendered check includes raster icon pixels,
        // unlike the deliberately unresolved icon URLs in generic fixtures.
        QTemporaryDir iconDirectory;
        QVERIFY(iconDirectory.isValid());
        for (const QString &name : {QStringLiteral("chevron-down"), QStringLiteral("chevron-right")}) {
            QFile svg(iconDirectory.filePath(name + ".svg"));
            QVERIFY(svg.open(QIODevice::WriteOnly));
            const QByteArray points = name.endsWith("down") ? "6 9 12 15 18 9" : "9 6 15 12 9 18";
            QVERIFY(svg.write("<svg xmlns='http://www.w3.org/2000/svg' width='24' height='24' viewBox='0 0 24 24'><polyline points='"
                + points + "' fill='none' stroke='white' stroke-width='2' stroke-linecap='round' stroke-linejoin='round'/></svg>") > 0);
        }
        auto *resolver = panel->property("iconResolver").value<QObject *>();
        QVERIFY(resolver);
        resolver->setProperty("compactPrefix", checkRaster
            ? QStringLiteral("image://header-raster")
            : QUrl::fromLocalFile(iconDirectory.path()).toString());
        panel->setProperty("groupDescriptors", QVariantList{QVariantMap{
            {"key", "alpha"}, {"title", title}, {"startIndex", 1}, {"count", 3}}});
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        if (collapsed)
            QVERIFY(layout->setGroupCollapsed("alpha", true));
        QQuickItem *header = nullptr;
        QTRY_VERIFY((header = findVisualItem(panel, "galleryGroupHeader-gallery-alpha")));
        auto *chevron = findVisualItem(panel, "galleryGroupHeader-gallery-alpha-chevron");
        QVERIFY(chevron);
        QTRY_COMPARE(chevron->property("status").toInt(), 1);
        if (checkRaster) {
            const int physicalExtent = qRound(chevron->width() * view.devicePixelRatio());
            QCOMPARE(rasterProvider->chevronRequestedSize, QSize(physicalExtent, physicalExtent));
        }
        if (checkSpacing) {
            const QPoint gap = header->mapToScene(QPointF(40, 3)).toPoint();
            QTest::mouseMove(&view, QPoint(1, 1));
            QTest::mouseMove(&view, gap);
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, gap);
            QVERIFY2(!layout->isGroupCollapsed("alpha"), "top spacing toggled the group");
            QVERIFY(!header->property("pointerHovered").toBool());
            QCOMPARE(header->property("backgroundColor"),
                     panel->property("headerColor"));
            const QPoint body = header->mapToScene(QPointF(40, 20)).toPoint();
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, body);
            QTRY_VERIFY(layout->isGroupCollapsed("alpha"));
            return;
        }
        // Move an ancestor after construction without changing local header
        // geometry. mapToItem alone does not subscribe to that translation.
        panel->setX(0.2);
        panel->setY(0.3);
        QTest::qWait(30);
        const qreal dpr = view.devicePixelRatio();
        for (const auto &suffix : {"title", "chevron", "count", "separator"}) {
            auto *leaf = findVisualItem(panel, QString("galleryGroupHeader-gallery-alpha-%1").arg(suffix));
            QVERIFY(leaf);
            const auto origin = leaf->mapToItem(view.contentItem(), QPointF());
            for (qreal coordinate : {origin.x() * dpr, origin.y() * dpr})
                QVERIFY2(qAbs(coordinate - qRound(coordinate)) < 0.01,
                    qPrintable(QString("%1 physical coordinate %2").arg(suffix).arg(coordinate, 0, 'f', 6)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        const auto capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        if (!checkRaster) {
            const auto inkCenter = [&](QQuickItem *item) {
                const QPointF origin = item->mapToItem(view.contentItem(), QPointF()) * dpr;
                int top = capture.height(), bottom = -1;
                for (int y = 0; y < qRound(item->height() * dpr); ++y) {
                    for (int x = 0; x < qRound(item->width() * dpr); ++x) {
                        const int py = qRound(origin.y()) + y;
                        const QColor pixel = capture.pixelColor(qRound(origin.x()) + x, py);
                        if (qGray(pixel.rgb()) > 100) {
                            top = std::min(top, py);
                            bottom = std::max(bottom, py);
                        }
                    }
                }
                if (bottom < top)
                    return std::numeric_limits<qreal>::quiet_NaN();
                return (top + bottom) / 2.0;
            };
            const qreal iconCenter = inkCenter(chevron);
            for (const auto &suffix : {"title", "count"}) {
                auto *text = findVisualItem(panel, QString("galleryGroupHeader-gallery-alpha-%1").arg(suffix));
                const qreal textCenter = inkCenter(text);
                qInfo() << "[FIX:header-ink]" << suffix << "DPR" << dpr
                        << "origin" << text->mapToItem(view.contentItem(), QPointF()) * dpr
                        << "rendered center" << textCenter << "chevron" << iconCenter;
                QVERIFY2(qAbs(textCenter - iconCenter) <= 1.0,
                    qPrintable(QString("%1 ink center %2, chevron %3 (physical pixels)")
                        .arg(suffix).arg(textCenter).arg(iconCenter)));
            }
        }
        if (checkRaster) {
            const QPointF origin = chevron->mapToItem(view.contentItem(), QPointF()) * dpr;
            const int extent = qRound(chevron->width() * dpr);
            const QColor background = panel->property("headerColor").value<QColor>();
            // A physical one-pixel checker must reach the framebuffer intact:
            // aligned wrappers alone cannot detect an oversized, resampled texture.
            for (int y = 0; y < extent; ++y) {
                for (int x = 0; x < extent; ++x) {
                    const QColor expected = (x + y) % 2 ? background : QColor(Qt::white);
                    QCOMPARE(capture.pixelColor(qRound(origin.x()) + x,
                                                qRound(origin.y()) + y), expected);
                }
            }
        }
        if (qEnvironmentVariableIsSet("F4_HEADER_PIXEL_CAPTURE"))
            QVERIFY(capture.save(qEnvironmentVariable("F4_HEADER_PIXEL_CAPTURE")));
    }

    void stickyGroupHeaderPinsSeparatorAtViewportTop() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("sticky-header-top-edge");
        QVERIFY(session->applyExternalCatalog(plainCatalog(50), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, "stickyHeaderSession"));
        QVERIFY(panel);
        view.resize(640, 360);
        panel->setSize({640, 360});
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        // The host's default gallery panel color is transparent. Keep that
        // case in this visual regression: a lighter transparent QColor is
        // still transparent, even though isolated Gallery tests use an
        // opaque theme by default.
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("panelBackground"),
             QColor(0, 0, 0, 0)},
            {QStringLiteral("controlHover"),
             QStringLiteral("#2a3745")},
        }));
        panel->setProperty("groupHeaderBackdropColor",
                           QColor(QStringLiteral("#191d23")));
        panel->setProperty("groupDescriptors", QVariantList{
            QVariantMap{{"key", "alpha"}, {"title", "Alpha"},
                        {"startIndex", 1}, {"count", 24}},
            QVariantMap{{"key", "beta"}, {"title", "Beta"},
                        {"startIndex", 25}, {"count", 25}},
        });
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY_WITH_TIMEOUT(layout->contentHeight() > layout->height(), 3000);
        QVariantMap alpha;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (const QVariant &value : layout->visibleGroupHeaders()) {
                const QVariantMap header = value.toMap();
                if (header.value("key").toString() == QStringLiteral("alpha")) {
                    alpha = header;
                    return true;
                }
            }
            return false;
        }(), 3000);
        // Let the panel's initial viewport-placement transaction settle before
        // moving to the separator boundary under test.
        QTest::qWait(100);

        const qreal dpr = view.devicePixelRatio();
        const qreal physicalPixel = 1 / dpr;
        const qreal topSpacing = qRound(8 * dpr) / dpr;
        const qreal sectionOffset = alpha.value("offset").toReal();
        const qreal beforeSeparatorCrosses = sectionOffset + topSpacing
                                               - physicalPixel;
        layout->setContentY(beforeSeparatorCrosses);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(layout->contentY()
                                      - beforeSeparatorCrosses)
                                     < physicalPixel / 4,
                                 3000);

        const QString headerName = QStringLiteral(
            "galleryGroupHeader-gallery-alpha");
        QPointer<QQuickItem> header = findVisualItem(panel, headerName);
        QTRY_VERIFY_WITH_TIMEOUT(header && header->isVisible(), 3000);
        QCOMPARE(header->property("backgroundColor").value<QColor>(),
                 panel->property("headerColor").value<QColor>());
        QPointer<QQuickItem> separator = findVisualItem(
            panel, headerName + QStringLiteral("-separator"));
        QVERIFY(separator);
        QVERIFY2(!header->property("currentSticky").toBool(),
                 qPrintable(QStringLiteral(
                     "header pinned before its separator crossed the top edge: contentY=%1, section=%2")
                     .arg(layout->contentY(), 0, 'f', 3)
                     .arg(sectionOffset, 0, 'f', 3)));

        const qreal viewportTop = layout->mapToItem(
            view.contentItem(), QPointF()).y();
        const qreal lineBefore = separator->mapToItem(
            view.contentItem(), QPointF()).y();
        QVERIFY2(qAbs((lineBefore - viewportTop) * dpr - 1) < 0.01,
                 qPrintable(QStringLiteral("pre-sticky separator is at %1 physical px")
                     .arg((lineBefore - viewportTop) * dpr, 0, 'f', 3)));

        // The panel's startup restore can run after a queued layout commit.
        // Seed the session with the same target so that restore preserves the
        // boundary being inspected instead of snapping back to zero.
        session->setPanelScrollOffset(sectionOffset + topSpacing);
        layout->setContentY(sectionOffset + topSpacing);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(layout->contentY()
                                      - (sectionOffset + topSpacing))
                                     < physicalPixel / 4,
                                 3000);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            header = findVisualItem(panel, headerName);
            separator = findVisualItem(
                panel, headerName + QStringLiteral("-separator"));
            return header && separator
                && header->property("currentSticky").toBool();
        }(), 3000);
        const qreal pinnedTop = header->y();
        QVERIFY2(qAbs((pinnedTop + topSpacing) * dpr) < 0.01,
                 qPrintable(QStringLiteral("sticky header y=%1, separator offset=%2")
                     .arg(pinnedTop, 0, 'f', 3)
                     .arg(topSpacing, 0, 'f', 3)));
        // A contentY notification rebuilds the Repeater's QVariantList model.
        // Never retain a raw delegate pointer across QTRY's event processing.
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            header = findVisualItem(panel, headerName);
            separator = findVisualItem(panel, headerName + QStringLiteral("-separator"));
            return header && header->property("currentSticky").toBool()
                && separator && !separator->isVisible();
        }(), 3000);

        QPointer<QQuickItem> background = header->findChild<QQuickItem *>(
            headerName + QStringLiteral("-background"));
        QPointer<QQuickItem> hoverBackground = header->findChild<QQuickItem *>(
            headerName + QStringLiteral("-hover"));
        QVERIFY(background);
        QVERIFY2(!header->findChild<QObject *>(
                     headerName + QStringLiteral("-gradient-start")),
                 "sticky group header base background should be a solid fill, not a gradient");
        QVERIFY2(!header->findChild<QObject *>(
                     headerName + QStringLiteral("-gradient-end")),
                 "sticky group header base background should not fade to transparent");
        QVERIFY2(!header->findChild<QObject *>(
                     headerName + QStringLiteral("-hover-gradient-start")),
                 "sticky group header hover background should be a solid fill, not a gradient");
        QVERIFY2(!header->findChild<QObject *>(
                     headerName + QStringLiteral("-hover-gradient-end")),
                 "sticky group header hover background should not fade to transparent");
        QVERIFY(hoverBackground);
        const QColor backdropColor = QColor(QStringLiteral("#191d23"));
        const QColor baseBackgroundColor = backdropColor.lighter(120);
        const QColor headerHoverColor =
            panel->property("headerHoverColor").value<QColor>();
        QCOMPARE(header->property("backgroundColor").value<QColor>(),
                 baseBackgroundColor);
        QCOMPARE(header->property("backgroundColor")
                     .value<QColor>().alpha(), 255);
        QCOMPARE(background->property("color").value<QColor>(),
                 baseBackgroundColor);
        QCOMPARE(hoverBackground->property("color").value<QColor>(),
                 headerHoverColor);
        QCOMPARE(hoverBackground->y(), topSpacing);
        QPointer<QQuickItem> title = findVisualItem(panel, headerName + QStringLiteral("-title"));
        QPointer<QQuickItem> chevron = findVisualItem(panel, headerName + QStringLiteral("-chevron"));
        QPointer<QQuickItem> count = findVisualItem(panel, headerName + QStringLiteral("-count"));
        QVERIFY(title);
        QVERIFY(chevron);
        QVERIFY(count);
        for (const auto &leaf : {title, chevron, count}) {
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            for (qreal coordinate : {origin.x() * dpr, origin.y() * dpr})
                QVERIFY2(qAbs(coordinate - qRound(coordinate)) < 0.01,
                         qPrintable(QString("sticky %1 physical coordinate %2")
                             .arg(leaf->objectName()).arg(coordinate)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        const qreal textBandBottom = std::max({
            title->mapToItem(header, QPointF(0, title->height())).y(),
            chevron->mapToItem(header, QPointF(0, chevron->height())).y(),
            count->mapToItem(header, QPointF(0, count->height())).y(),
        });
        QVERIFY2(header->height() >= textBandBottom,
                 "sticky header background must cover all header text");
        header->setVisible(false);
        view.requestUpdate();
        QTest::qWait(50);
        const QImage underlay = view.grabWindow();
        QVERIFY(!underlay.isNull());
        QVERIFY(header);
        header->setVisible(true);
        panel->setProperty("hoverPointerInside", false);
        QTest::mouseMove(&view, QPoint(view.width() - 2, view.height() - 2));
        QVERIFY(!header->property("pointerHovered").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(hoverBackground && !hoverBackground->isVisible(), 3000);
        view.requestUpdate();
        QTest::qWait(50);
        QVERIFY(header && title && count);
        QVERIFY(header->property("currentSticky").toBool());
        QVERIFY2(qAbs(layout->contentY() - (sectionOffset + topSpacing))
                     < physicalPixel / 4,
                 qPrintable(QStringLiteral(
                     "scroll reset before capture: contentY=%1 expected=%2")
                     .arg(layout->contentY(), 0, 'f', 3)
                     .arg(sectionOffset + topSpacing, 0, 'f', 3)));
        const QPointF headerOrigin = header->mapToItem(
            view.contentItem(), QPointF());
        const qreal clearSampleX = header->width() / 2;
        const qreal titleBandSampleY = title->mapToItem(
            header, QPointF(0, title->height() / 2)).y();
        const QImage baseCapture = view.grabWindow();
        QVERIFY(!baseCapture.isNull());
        if (qEnvironmentVariableIsSet(
                "F4_GROUP_HEADER_BASE_SOLID_CAPTURE"))
            QVERIFY(baseCapture.save(qEnvironmentVariable(
                "F4_GROUP_HEADER_BASE_SOLID_CAPTURE")));
        const auto sampleWindowPixelAt = [&](const QImage &image,
                                             qreal localX, qreal localY) {
            return image.pixelColor(
                qRound((headerOrigin.x() + localX) * dpr),
                qRound((headerOrigin.y() + localY) * dpr));
        };
        const auto colorDistance = [](const QColor &left,
                                      const QColor &right) {
            return qAbs(left.red() - right.red())
                + qAbs(left.green() - right.green())
                + qAbs(left.blue() - right.blue());
        };
        const auto renderedTextInkPixels = [&](QQuickItem *textItem) {
            const QRectF sceneInk = textItem->mapRectToItem(
                view.contentItem(),
                QRectF(0, 0, textItem->width(), textItem->height()));
            const int left = qMax(0, qFloor(sceneInk.left() * dpr));
            const int top = qMax(0, qFloor(sceneInk.top() * dpr));
            const int right = qMin(baseCapture.width(),
                                   qCeil(sceneInk.right() * dpr));
            const int bottom = qMin(baseCapture.height(),
                                    qCeil(sceneInk.bottom() * dpr));
            int pixels = 0;
            for (int y = top; y < bottom; ++y) {
                for (int x = left; x < right; ++x) {
                    if (colorDistance(baseCapture.pixelColor(x, y),
                                      baseBackgroundColor) > 80)
                        ++pixels;
                }
            }
            return pixels;
        };
        const auto renderedTargetColorPixels = [&](QQuickItem *textItem) {
            const QColor target = textItem->property("color").value<QColor>();
            const QRectF sceneBounds = textItem->mapRectToItem(
                view.contentItem(),
                QRectF(0, 0, textItem->width(), textItem->height()));
            const int left = qMax(0, qFloor(sceneBounds.left() * dpr));
            const int top = qMax(0, qFloor(sceneBounds.top() * dpr));
            const int right = qMin(baseCapture.width(),
                                   qCeil(sceneBounds.right() * dpr));
            const int bottom = qMin(baseCapture.height(),
                                    qCeil(sceneBounds.bottom() * dpr));
            int pixels = 0;
            for (int y = top; y < bottom; ++y) {
                for (int x = left; x < right; ++x) {
                    if (colorDistance(baseCapture.pixelColor(x, y), target) < 80)
                        ++pixels;
                }
            }
            return pixels;
        };
        const int titleInkPixels = renderedTextInkPixels(title);
        QVERIFY2(titleInkPixels > 0,
                 qPrintable(QStringLiteral(
                     "sticky group title is missing from the no-hover render: visible=%1 text=%2 bounds=%3x%4 color=%5")
                     .arg(title->isVisible())
                     .arg(title->property("text").toString())
                     .arg(title->width()).arg(title->height())
                     .arg(title->property("color").value<QColor>().name())));
        QVERIFY2(renderedTargetColorPixels(title) > 0,
                 "sticky group title color is missing from the no-hover render");
        QVERIFY2(renderedTextInkPixels(count) > 0,
                 "sticky group count is missing from the no-hover render");
        const QColor baseTextBand = sampleWindowPixelAt(
            baseCapture, clearSampleX, titleBandSampleY);
        QVERIFY2(colorDistance(baseTextBand, baseBackgroundColor) < 12,
                 qPrintable(QStringLiteral(
                     "sticky background does not cover content behind its text band: %1 vs %2")
                     .arg(baseTextBand.name(), baseBackgroundColor.name())));
        for (const qreal sampleY : {
                 topSpacing + 2 / dpr,
                 titleBandSampleY,
                 header->height() / 2,
                 header->height() - 2 / dpr,
             }) {
            const QColor rendered = sampleWindowPixelAt(
                baseCapture, clearSampleX, sampleY);
            const QColor obscured = sampleWindowPixelAt(
                underlay, clearSampleX, sampleY);
            QVERIFY2(colorDistance(rendered, baseBackgroundColor) < 12,
                     qPrintable(QStringLiteral(
                         "sticky background is not solid at y=%1: %2 vs %3")
                         .arg(sampleY, 0, 'f', 3)
                         .arg(rendered.name(), baseBackgroundColor.name())));
            QVERIFY2(colorDistance(rendered, obscured) >= 12,
                     qPrintable(QStringLiteral(
                         "sticky background lets underlying content show at y=%1: %2 vs %3")
                         .arg(sampleY, 0, 'f', 3)
                         .arg(rendered.name(), obscured.name())));
        }
        QTest::mouseMove(&view, header->mapToItem(
            view.contentItem(), QPointF(clearSampleX, header->height() / 2))
                                     .toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(hoverBackground && hoverBackground->isVisible(), 3000);
        view.requestUpdate();
        QTest::qWait(50);
        const QImage hoverCapture = view.grabWindow();
        QVERIFY(!hoverCapture.isNull());
        for (const qreal sampleY : {
                 topSpacing + 2 / dpr,
                 header->height() / 2,
                 header->height() - 2 / dpr,
             }) {
            const QColor rendered = sampleWindowPixelAt(
                hoverCapture, clearSampleX, sampleY);
            QVERIFY2(colorDistance(rendered, headerHoverColor) < 12,
                     qPrintable(QStringLiteral(
                         "sticky hover fill is not solid at y=%1: %2 vs %3")
                         .arg(sampleY, 0, 'f', 3)
                         .arg(rendered.name(), headerHoverColor.name())));
        }
    }

    void masonryZoomOutFromMaximumMovesToNextRowCapacity() {
        MasonryLayout layout;
        layout.setWidth(360);
        layout.setHeight(600);
        layout.setPaddingBottom(14);
        layout.setTargetHeight(500);

        QSignalSpy densityChanged(&layout, &MasonryLayout::densityChanged);
        layout.zoomIn();
        QCOMPARE(densityChanged.size(), 0);
        QCOMPARE(layout.targetHeight(), 500);

        // Square reference cells fit strictly inside the canvas. Two fit at
        // heights 120..179 and three at 90..119.
        layout.zoomOut();
        QCOMPARE(layout.targetHeight(), 149);
        layout.zoomOut();
        QCOMPARE(layout.targetHeight(), 104);
        layout.zoomIn();
        QCOMPARE(layout.targetHeight(), 149);
    }

    void masonryOverflowUsesTheCommittedPanelWidth() {
        // The scrollbar overlays the existing gutter. At 640 px two
        // justified rows fit, while laying them out at 656 px overflows.
        QQuickWindow window;
        MasonryLayout layout(window.contentItem());
        layout.setSize(QSizeF(640, 431));
        layout._listView = false;
        layout.setPaddingLeft(0);
        layout.setPaddingRight(0);
        layout.setPaddingTop(0);
        layout.setPaddingBottom(0);
        layout.setSpacing(0);
        layout.setTargetHeight(180);
        layout._bricks.resize(6);
        for (auto &brick : layout._bricks)
            brick.originalSize = QSizeF(100, 100);
        layout.calcLayout(layout._bricks, 640, 180, 0, true, 0, layout.layoutMode());
        const auto &last = layout._bricks.constLast();
        const int extent = int(last.y + last.normalizedSize.height());
        QVERIFY(extent > 420 && extent < layout.height());
        // Arriving from a scrollable directory must give the same result
        // as entering from a short one, including on the first frame.
        layout._needScroll = true;
        QSignalSpy changes(&layout, &MasonryLayout::needScrollChanged);
        layout.setContentHeight(extent);
        QVERIFY(!layout.needScroll());
        QCOMPARE(changes.size(), 1);
        layout.updateNeedScroll();
        QCOMPARE(changes.size(), 1);
    }

    void masonryZoomUsesCurrentThumbnailAspect() {
        MasonryLayout layout;
        layout.setWidth(360);
        layout.setHeight(600);
        layout.setSpacing(0);
        layout.setTargetHeight(500);
        layout._bricks.resize(1);
        layout._bricks[0].originalSize = QSizeF(300, 400);
        layout._currentIndex = 0;

        layout.zoomOut();
        // Two portrait tiles fit at heights 160..239.
        QCOMPARE(layout.targetHeight(), 199);
    }

    void destroyedPreviewModelDetachesLayout() {
        MasonryLayout layout;
        layout.setContainedPreview(true);
        auto *model = new QStandardItemModel;
        layout.setModel(model);
        QSignalSpy changed(&layout, &MasonryLayout::modelChanged);
        delete model;
        QCOMPARE(layout.model(), nullptr);
        QCOMPARE(layout.count(), 0);
        QCOMPARE(changed.size(), 1);
        QTest::qWait(40);
    }

    void folderPreviewKnownAppearanceInFirstFrame() {
        QTemporaryDir dir;
        const QString path = dir.filePath("photo.png");
        QImage image(80, 60, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(path));
        QQuickView view;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = path;
        provider->names = {"photo.png"};
        const auto unblock = qScopeGuard([&] { provider->block = false; });
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-first-frame");
        QVariantList folders;
        for (int i = 0; i < 38; ++i) folders.append(previewFolder(i));
        QVERIFY(session->applyExternalCatalog(folders, 1, {{"currentPath", "/year"}}));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "firstFrameSession"));
        QVERIFY(panel);
        panel->setSize({1400, 1200});
        view.resize(1400, 1200);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("listView", false);
        const auto appearanceCount = [&] {
            int count = 0;
            for (int row = 0; row < 38; ++row) {
                auto *preview = findVisualItem(panel,
                    QStringLiteral("galleryFolderPreview-%1").arg(row));
                if (preview && preview->isVisible()
                    && preview->property("hasUsablePreview").toBool()) ++count;
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(appearanceCount(), 38, 10000);
        QTest::qWait(100);
        QVERIFY(session->applyExternalCatalog({}, 2, {{"currentPath", "/other"}}));
        QTest::qWait(50);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        provider->block = true;
        int firstFrameCount = -1;
        int firstFrameFacades = -1;
        qint64 firstFrameNs = 0;
        QElapsedTimer firstFrameTimer;
        QList<qint64> firstFrameTimes;
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        const auto connection = connect(&view, &QQuickWindow::beforeSynchronizing,
            &view, [&] {
                if (firstFrameCount >= 0 || layout->count() != 38) return;
                firstFrameNs = firstFrameTimer.nsecsElapsed();
                firstFrameCount = appearanceCount();
                firstFrameFacades = 0;
                for (int row = 0; row < 38; ++row) {
                    auto *item = layout->itemForIndex(row);
                    if (item && item->property("model").value<QObject *>())
                        ++firstFrameFacades;
                }
            }, Qt::DirectConnection);
        const auto disconnectFrame = qScopeGuard([&] { disconnect(connection); });
        for (int iteration = 0; iteration < 20; ++iteration) {
            firstFrameCount = firstFrameFacades = -1;
            firstFrameTimer.start();
            QVERIFY(session->applyExternalCatalog(folders, iteration * 2 + 3, {{"currentPath", "/year"}}));
            view.update();
            QTRY_VERIFY_WITH_TIMEOUT(firstFrameCount >= 0, 2000);
            qInfo() << "first frame" << iteration << ": folder appearances" << firstFrameCount
                    << "of 38; ImageFile facades" << firstFrameFacades << "ns" << firstFrameNs;
            QCOMPARE(firstFrameFacades, 0);
            QCOMPARE(firstFrameCount, 38);
            firstFrameTimes.append(firstFrameNs);
            QVERIFY(session->applyExternalCatalog({}, iteration * 2 + 4, {{"currentPath", "/other"}}));
            QTest::qWait(30);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        }
        std::sort(firstFrameTimes.begin(), firstFrameTimes.end());
        qInfo() << "38-folder first frame p95 ns" << firstFrameTimes[18];
        QVERIFY(firstFrameTimes[18] <= 50000000);
    }

    void folderPreviewReturnsWithCachedPixels_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"grid", "icons", "masonry"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void folderPreviewReturnsWithCachedPixels() {
        QFETCH(QString, mode);
        QTemporaryDir dir;
        const auto path = dir.filePath("photo.png");
        QImage image(80, 60, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(path));
        QQuickView view;
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = path;
        provider->names = {"photo.png"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-return");
        const QVariantList folders{previewFolder(0)};
        QVERIFY(session->applyExternalCatalog(folders, 1, {{"currentPath", "/year"}}));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, "returnSession", mode, view.devicePixelRatio()));
        QVERIFY(panel);
        panel->setProperty("listView", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        const auto imageReady = [&] {
            auto *image = findVisualItem(panel, "folderPreviewImage-0");
            return visibleInScene(image) && image->property("status").toInt() == 1
                && image->width() > 0 && image->height() > 0;
        };
        QTRY_VERIFY(imageReady());
        // Reuse the tile for another entry. An empty catalog can leave the
        // complete folder grid in the delegate pool and miss this regression.
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 2, {{"currentPath", "/other"}}));
        QTRY_VERIFY(!findVisualItem(panel, "folderPreviewImage-0"));
        const auto unblock = qScopeGuard([&] { provider->block = false; });
        provider->block = true;
        QVERIFY(session->applyExternalCatalog(folders, 3, {{"currentPath", "/year"}}));
        // Force the first sync before the incubator gets a second event-loop
        // turn. Waiting for exposure here would hide a one-frame empty grid.
        const auto frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        QCOMPARE(layout->count(), 1);
        QVERIFY(imageReady());
        for (const char *name : {"folderPreviewImage-0", "folderPreviewTitle"}) {
            auto *leaf = findVisualItem(panel, QString::fromLatin1(name));
            QVERIFY(visibleInScene(leaf));
            const QPointF origin = leaf->mapToScene({});
            const QPointF px = origin * view.devicePixelRatio();
            QVERIFY2(QLineF(px, px.toPoint()).length() < .001,
                     qPrintable(QString("%1 at %2,%3").arg(name).arg(px.x()).arg(px.y())));
            QCOMPARE(leaf->mapToScene({1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene({0, 1}) - origin, QPointF(0, 1));
        }
        auto *leaf = findVisualItem(panel, "folderPreviewImage-0");
        const auto center = leaf->mapToScene(leaf->boundingRect().center());
        QCOMPARE(frame.pixelColor((center * view.devicePixelRatio()).toPoint()), QColor(Qt::green));
    }

    void folderPreviewReusesLightFrameAcrossImageNavigation() {
        QTemporaryDir dir;
        const QString path = dir.filePath("photo.png");
        QImage image(80, 60, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(path));
        QQuickView view;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = path;
        provider->names = {"photo.png"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-recycled-frame");
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 1, {{"currentPath", "/folders"}}));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "recycledFrameSession"));
        QVERIFY(panel);
        panel->setProperty("listView", false);
        QQuickItem *preview = nullptr;
        QTRY_VERIFY((preview = findVisualItem(panel, "galleryFolderPreview-0")));
        QPointer<QQuickItem> retainedFrame = preview;
        QPointer<MasonryLayout> grid;
        QTRY_VERIFY((grid = preview->findChild<MasonryLayout *>("folderPreviewGrid")));
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 2, {{"currentPath", "/photos"}}));
        QTest::qWait(60);
        QVERIFY2(retainedFrame, "Recycled delegates must retain their lightweight folder frame");
        QVERIFY(!visibleInScene(retainedFrame));
        QTRY_VERIFY(!grid);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        auto *tile = layout->itemForIndex(0);
        QVERIFY(tile);
        view.engine()->rootContext()->setContextProperty("recycledFolderTile", tile);
        QQmlComponent observerComponent(view.engine());
        observerComponent.setData(R"QML(
            import QtQuick
            QtObject {
                id: observer
                property size activatedSize: Qt.size(0, 0)
                property Connections connection: Connections {
                    target: recycledFolderTile
                    function onFolderPreviewActiveChanged() {
                        if (recycledFolderTile.folderPreviewActive)
                            observer.activatedSize = Qt.size(recycledFolderTile.width, recycledFolderTile.height)
                    }
                }
            }
        )QML", QUrl("inline:FolderActivationObserver.qml"));
        QScopedPointer<QObject> observer(observerComponent.create());
        QVERIFY2(observer, qPrintable(observerComponent.errorString()));
        QVERIFY(session->applyExternalCatalog({previewFolder(0, 3)}, 3, {{"currentPath", "/folders"}}));
        QTRY_VERIFY(retainedFrame->isVisible());
        QCOMPARE(findVisualItem(panel, "galleryFolderPreview-0"), retainedFrame.data());
        QCOMPARE(observer->property("activatedSize").toSizeF(), tile->size());
    }

    void resumedPreviewReadsFetchNewlyExposedCells_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("grid") << QString("grid");
        QTest::newRow("masonry") << QString("masonry");
    }

    void resumedPreviewReadsFetchNewlyExposedCells() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage image(180, 120, QImage::Format_RGB32);
        QVariantList catalog;
        QList<int> rows;
        for (int row = 0; row < 16; ++row) {
            image.fill(QColor::fromHsv(row * 20, 200, 220));
            const auto path = directory.filePath(QString("image-%1.png").arg(row));
            QVERIFY(image.save(path));
            catalog.append(catalogEntry(row, path));
            rows.append(row);
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("resumed-preview-viewport");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        model->requestImageMetadata(rows, true);
        const auto dimensionsReady = [&] {
            return std::all_of(rows.cbegin(), rows.cend(), [model, size = image.size()](int row) {
                return model->imageOriginalSizeAt(row) == size;
            });
        };
        QTRY_VERIFY(dimensionsReady());
        model->suspendPreviewReads(true);
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, "resumedPreviewSession", mode));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setHeight(140);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDensity(120);
        view.resize(640, 140);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        QVERIFY(!layout->visibleIndexes().contains(15));
        panel->setHeight(720);
        view.resize(640, 720);
        QTRY_VERIFY(layout->visibleIndexes().contains(15));
        QTest::qWait(100);
        const auto lastThumbnail = [model] {
            return model->data(model->index(15), FileListModel::ImageIdUrlRole).toString();
        };
        QVERIFY(lastThumbnail().isEmpty());
        const QRectF geometry = layout->indexGeometry(15);
        QTRY_VERIFY(!layout->_lightweightRewrapPending);
        if (mode == "masonry") {
            // Reproduce the old readiness payload: it schedules layout work
            // even though all dimensions above are already known and unchanged.
            model->dataChanged(model->index(0), model->index(15),
                               {FileListModel::ImageFullSizeRole});
            QVERIFY(layout->_lightweightRewrapPending);
            QTRY_VERIFY(!layout->_lightweightRewrapPending);
        }
        model->suspendPreviewReads(false);
        QVERIFY2(!layout->_lightweightRewrapPending,
                 "Read resumption must not schedule a size rewrap for unchanged metadata");
        QTRY_VERIFY_WITH_TIMEOUT(!lastThumbnail().isEmpty(), 5000);
        QCOMPARE(model->imageOriginalSizeAt(15), image.size());
        QCOMPARE(layout->indexGeometry(15), geometry);
        runtime->shutdown();
    }

    void folderPreviewRepeatedNavigation() {
        QTemporaryDir dir;
        const QString path = dir.filePath("photo.png");
        QImage image(80, 60, QImage::Format_RGB32);
        image.fill(Qt::green);
        QVERIFY(image.save(path));
        QQuickView view;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = path;
        provider->names = {"photo.png"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-navigation");
        QVariantList folders;
        for (int i = 0; i < 38; ++i) folders.append(previewFolder(i));
        QVariantList parentFolders;
        for (int i = 0; i < 20; ++i) {
            auto folder = previewFolder(i + 100);
            folder["index"] = i;
            parentFolders.append(folder);
        }
        QVERIFY(session->applyExternalCatalog(folders, 1, {{"currentPath", "/year"}}));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "folderNavigationSession"));
        QVERIFY(panel);
        panel->setProperty("presentationMode", "masonry");
        panel->setProperty("listView", false);
        for (int iteration = 0; iteration < 20; ++iteration) {
            QTRY_VERIFY_WITH_TIMEOUT(findVisualItem(panel, "galleryFolderPreview-0"), 5000);
            QTRY_VERIFY_WITH_TIMEOUT(findVisualItem(panel, "galleryFolderPreview-0")->property("hasUsablePreview").toBool(), 5000);
            QTest::qWait(80);
            QVERIFY(session->applyExternalCatalog(parentFolders, iteration * 2 + 2, {{"currentPath", "/parent"}}));
            QTest::qWait(80);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(session->applyExternalCatalog(folders, iteration * 2 + 3, {{"currentPath", "/year"}}));
        }
        QVERIFY(session->applyExternalCatalog({}, 42, {{"currentPath", "/empty"}}));
        QTest::qWait(50);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCOMPARE(provider->leases.load(), 0);
    }

    void folderPreviewsSurviveGroupingChangeWithoutRegeneration() {
        QQuickView view;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.jpg"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("folder-grouping-change"));
        QVERIFY(session);

        QVariantList catalog;
        catalog.append(QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("parent")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("..")},
            {QStringLiteral("isDir"), true},
            {QStringLiteral("isImage"), false},
        });
        for (int index = 0; index < 12; ++index) {
            auto folder = previewFolder(index);
            folder[QStringLiteral("index")] = index + 1;
            catalog.append(folder);
        }
        QVERIFY(session->applyExternalCatalog(
            catalog, 1, {{QStringLiteral("currentPath"),
                          QStringLiteral("/year")}}));

        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        model->setDirectoryCacheMode(1);
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, QStringLiteral("folderGroupingSession")));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        panel->setSize({1400, 1200});
        view.resize(1400, 1200);
        panel->setProperty("listView", false);

        const auto appearanceCount = [&] {
            int count = 0;
            for (int row = 1; row <= 12; ++row) {
                auto *preview = findVisualItem(
                    panel, QStringLiteral("galleryFolderPreview-%1").arg(row));
                if (preview && preview->isVisible()
                    && preview->property("hasUsablePreview").toBool()) {
                    ++count;
                }
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(appearanceCount(), 12, 10000);
        const int enumerations = provider->enumerations.load();
        QVERIFY(enumerations > 0);

        QCOMPARE(provider->enumerations.load(), enumerations);

        const QVariantList groups{
            QVariantMap{
                {QStringLiteral("key"), QStringLiteral("no-data")},
                {QStringLiteral("title"), QStringLiteral("No data")},
                {QStringLiteral("startIndex"), 1},
                {QStringLiteral("count"), 12},
            },
        };
        QVariantList reordered;
        reordered.append(catalog.first());
        for (int index = 11; index >= 0; --index) {
            auto folder = catalog.at(index + 1).toMap();
            folder[QStringLiteral("index")] = 12 - index;
            reordered.append(folder);
        }
        QVERIFY(session->applyExternalCatalog(
            reordered, 2, {{QStringLiteral("currentPath"),
                            QStringLiteral("/year")}}));
        QVERIFY(panel->setProperty("groupDescriptors", groups));
        QVERIFY(panel->setProperty(
            "groupStateKey", QStringLiteral(
                "side=0|path=/year|mode=Modified")));
        QTRY_COMPARE_WITH_TIMEOUT(appearanceCount(), 12, 10000);
        QCOMPARE(provider->enumerations.load(), enumerations);
    }

    void folderPreviewsSurviveLayoutRewrapWithoutRegeneration() {
        QQuickView view;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.jpg"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("folder-layout-rewrap"));
        QVERIFY(session);
        QVariantList catalog;
        for (int index = 0; index < 12; ++index) {
            auto folder = previewFolder(index);
            folder[QStringLiteral("index")] = index;
            catalog.append(folder);
        }
        QVERIFY(session->applyExternalCatalog(
            catalog, 1, {{QStringLiteral("currentPath"),
                          QStringLiteral("/year")}}));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        // This is the configuration in which a transient empty demand would
        // retire the folder models instead of merely preserving them across
        // a parent-layout rewrap.
        model->setDirectoryCacheMode(0);
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, QStringLiteral("folderLayoutRewrapSession")));
        QVERIFY(panel);
        panel->setSize({1400, 1200});
        view.resize(1400, 1200);
        panel->setProperty("listView", false);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);

        const auto appearanceCount = [&] {
            int count = 0;
            for (int row = 0; row < 12; ++row) {
                auto *preview = findVisualItem(
                    panel, QStringLiteral("galleryFolderPreview-%1").arg(row));
                if (preview && preview->isVisible()
                    && preview->property("hasUsablePreview").toBool()) {
                    ++count;
                }
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(appearanceCount(), 12, 10000);
        const int enumerations = provider->enumerations.load();

        // A hidden intermediate layout is equivalent to the disposable
        // geometry pass used while the host applies a presentation update.
        // It must not be interpreted as an explicit preview cancellation.
        layout->setVisible(false);
        layout->setWidth(layout->width() + 1);
        layout->setWidth(layout->width() - 1);
        layout->setVisible(true);
        QTRY_COMPARE_WITH_TIMEOUT(appearanceCount(), 12, 10000);
        QCOMPARE(provider->enumerations.load(), enumerations);
    }

    void folderPreviewIconsToGrid_data() {
        QTest::addColumn<qreal>("iconDensity");
        QTest::newRow("one-cell") << qreal(70);
        QTest::newRow("four-cells") << qreal(160);
    }

    void folderPreviewIconsToGrid() {
        QFETCH(qreal, iconDensity);
        QTemporaryDir dir;
        QImage image(80, 60, QImage::Format_RGB32);
        image.fill(Qt::green);
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = dir.path();
        for (int i = 0; i < 16; ++i) {
            const auto name = QStringLiteral("photo%1.png").arg(i);
            provider->names.append(name);
            QVERIFY(image.save(dir.filePath(name)));
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-mode-transition");
        QVariantList folders;
        for (int i = 0; i < 38; ++i) folders.append(previewFolder(i));
        QVERIFY(session->applyExternalCatalog(folders, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "folderTransitionSession"));
        QVERIFY(panel);
        panel->setProperty("listView", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        for (const auto &mode : {"icons", "grid", "icons", "grid"}) {
            panel->setProperty("presentationMode", mode);
            if (QString::fromLatin1(mode) == "icons")
                panel->findChild<MasonryLayout *>("galleryViewportItem")->setDensity(iconDensity);
            QTest::qWait(500);
            for (int row = 0; row < 6; ++row) {
                QQuickItem *preview = nullptr;
                QTRY_VERIFY((preview = findVisualItem(panel, QStringLiteral("galleryFolderPreview-%1").arg(row))));
                MasonryLayout *grid = nullptr;
                QTRY_VERIFY((grid = preview->findChild<MasonryLayout *>("folderPreviewGrid")));
                const int expected = grid->width() < 80 ? 1 : grid->width() < 150 ? 4 : grid->width() < 300 ? 9 : 16;
                const auto readyCount = [&]() {
                    int ready = 0;
                    for (int i = 0; i < 16; ++i) {
                        auto *leaf = findVisualItem(preview, QStringLiteral("folderPreviewImage-%1").arg(i));
                        if (leaf && leaf->isVisible() && leaf->width() > 0 && leaf->height() > 0
                            && leaf->property("status").toInt() == 1) ++ready;
                    }
                    return ready;
                };
                qInfo() << mode << row << grid->size() << "ready" << readyCount() << "expected" << expected;
                if (readyCount() != expected) {
                    for (int i = 0; i < expected; ++i) {
                        auto *leaf = findVisualItem(preview, QStringLiteral("folderPreviewImage-%1").arg(i));
                        qInfo() << i << grid->indexGeometry(i) << grid->indexOriginalSize(i)
                                << "leaf" << leaf << (leaf ? leaf->property("source") : QVariant())
                                << (leaf ? leaf->isVisible() : false);
                    }
                }
                QTRY_COMPARE_WITH_TIMEOUT(readyCount(), expected, 3000);
            }
        }
    }

    void graphicalCellPaddingIsSharedByFilesAndFolderPreviews_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void graphicalViewportVerticalInsetsMatchLeftInset_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void graphicalViewportVerticalInsetsMatchLeftInset() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("viewport-equal-insets");
        QVERIFY(session->applyExternalCatalog(plainCatalog(100), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "insetsSession", mode));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        const qreal dpr = view.devicePixelRatio();
        for (qreal inset : {0.0, 8.0, 13.0}) {
            panel->setProperty("contentHorizontalInset", inset);
            const qreal expected = qRound((inset + 6) * dpr) / dpr;
            QTRY_COMPARE(layout->paddingLeft(), expected);
            QTRY_COMPARE(layout->paddingTop(), expected);
            QTRY_COMPARE(layout->paddingBottom(), expected);
            auto *entry = layout->itemForIndex(0);
            QVERIFY(entry);
            QTRY_VERIFY2(qAbs(entry->mapToItem(layout, QPointF()).y()
                + layout->contentY() - expected) <= 1 / dpr,
                qPrintable(QString("row top=%1 offset=%2 geometry=%3 expected=%4 revision=%5")
                    .arg(entry->mapToItem(layout, QPointF()).y())
                    .arg(layout->contentY()).arg(layout->indexGeometry(0).top())
                    .arg(expected).arg(layout->layoutRevision())));
            const QString name = mode == "masonry" ? "galleryMasonryLabel-0"
                : mode == "grid" ? "galleryGridLabel-0" : "galleryIconsLabel-0";
            QQuickItem *label = nullptr;
            QTRY_VERIFY((label = findVisualItem(panel, name)));
            const QPointF origin = label->mapToScene({});
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
            QVERIFY(qAbs(label->width() * dpr - qRound(label->width() * dpr)) < .01);
            QVERIFY(qAbs(label->height() * dpr - qRound(label->height() * dpr)) < .01);
            QCOMPARE(label->mapToScene({1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(label->mapToScene({0, 1}) - origin, QPointF(0, 1));
        }
        QVERIFY(!view.grabWindow().isNull());
    }

    void masonryImageCaptionTopSpacingFollowsGap_data() {
        QTest::addColumn<qreal>("gap");
        for (qreal gap : {0.0, 3.0, 17.0, 32.0})
            QTest::newRow(qPrintable(QString::number(gap))) << gap;
    }

    void masonryImageCaptionTopSpacingFollowsGap() {
        QFETCH(qreal, gap);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("photo.png");
        QImage source(73, 41, QImage::Format_RGB32);
        source.fill(Qt::red);
        QVERIFY(source.save(path));
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("masonry-caption-padding");
        auto parent = catalogEntry(0);
        parent["name"] = "..";
        parent["isDir"] = true;
        auto folder = catalogEntry(1);
        folder["name"] = "Folder";
        folder["isDir"] = true;
        QVERIFY(session->applyExternalCatalog({parent, folder, catalogEntry(2, path)}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "captionSession", "masonry"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"cellCaptionSpacing", gap}}));
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        const qreal dpr = view.devicePixelRatio();
        for (int index : {0, 1, 2}) {
            QQuickItem *label = nullptr;
            QTRY_VERIFY((label = findVisualItem(panel, QString("galleryMasonryLabel-%1").arg(index))));
            const qreal expectedHeight = qCeil(label->implicitHeight() * dpr) / dpr;
            const qreal expectedGap = index == 2 ? qRound(gap * dpr) / dpr : 0;
            QTRY_COMPARE(label->height(), expectedHeight);
            QCOMPARE(label->parentItem()->height(), expectedHeight + expectedGap);
            QCOMPARE(label->y(), expectedGap);
            const QPointF origin = label->mapToScene({});
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
            QVERIFY(qAbs(label->width() * dpr - qRound(label->width() * dpr)) < .01);
            QVERIFY(qAbs(label->height() * dpr - qRound(label->height() * dpr)) < .01);
            QCOMPARE(label->mapToScene({1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(label->mapToScene({0, 1}) - origin, QPointF(0, 1));
        }
        QVERIFY(!view.grabWindow().isNull());
    }

    void graphicalCellPaddingIsSharedByFilesAndFolderPreviews() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString name = "A long photo caption with several words.png";
        const QString path = directory.filePath(name);
        QImage source(73, 41, QImage::Format_RGB32);
        source.fill(Qt::red);
        QVERIFY(source.save(path));
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = directory.path();
        provider->names = {name};
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("cell-padding");
        auto folder = previewFolder(1);
        folder["name"] = "Google Play Ready - Sunburst";
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path), folder}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "paddingSession", "masonry"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("density", 120.0);
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontPixelSize", 16}}));
        panel->setProperty("presentationMode", mode);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QQuickItem *folderPreview = nullptr;
        QTRY_VERIFY((folderPreview = findVisualItem(panel, "galleryFolderPreview-1")));
        QTRY_VERIFY(folderPreview->property("hasUsablePreview").toBool());
        const QString labelName = mode == "masonry" ? "galleryMasonryLabel-0"
            : mode == "grid" ? "galleryGridLabel-0" : "galleryIconsLabel-0";
        const qreal dpr = view.devicePixelRatio();
        for (qreal padding : {0.0, 4.0, 13.0, 24.0, 32.0}) {
            QVERIFY(setPanelObjectProperties(panel, "metrics", {{"cellHorizontalPadding", padding}}));
            QTRY_COMPARE(layout->cellHorizontalPadding(), padding);
            for (qreal verticalPadding : {0.0, 4.0, 13.0, 32.0}) {
                const quint64 beforeVerticalChange = layout->iconCaptionMeasurementCount();
                QVERIFY(setPanelObjectProperties(panel, "metrics", {{"cellVerticalPadding", verticalPadding}}));
                QTRY_COMPARE(layout->cellVerticalPadding(), verticalPadding);
                QQuickItem *fileLabel = nullptr;
                QTRY_VERIFY((fileLabel = findVisualItem(panel, labelName)));
                auto *folderLabel = findVisualItem(folderPreview, "folderPreviewTitle");
                auto *frame = findVisualItem(folderPreview, "folderPreviewFrame");
                QVERIFY(folderLabel && frame);
                for (int index : {0, 1}) {
                    auto *entry = layout->itemForIndex(index);
                    QVERIFY(entry);
                    const qreal inset = ZoinGallery::PixelGrid::cellHorizontalInset(entry->width(), padding, dpr);
                    auto *label = index == 0 ? fileLabel : folderLabel;
                    QTRY_COMPARE(label->width(), entry->width() - 2 * inset);
                    if (mode == "icons") {
                        QTRY_VERIFY2(label->height() + 1 / dpr >= label->property("contentHeight").toReal(),
                            qPrintable(QString("%1 padding=%2 width=%3 height=%4 contentHeight=%5 lines=%6 text=%7 font=%8 native=%9 equal=%10 spacing=%11")
                                .arg(label->objectName()).arg(padding).arg(label->width()).arg(label->height())
                                .arg(label->property("contentHeight").toReal()).arg(label->property("lineCount").toInt())
                                .arg(label->property("text").toString()).arg(label->property("font").value<QFont>().toString())
                                .arg(layout->iconLabelFont().toString())
                                .arg(label->property("font").value<QFont>() == layout->iconLabelFont())
                                .arg(QFontMetricsF(layout->iconLabelFont()).lineSpacing())));
                        QVERIFY2(label->mapToItem(entry, QPointF(0, label->height())).y() <= entry->height() + .001,
                            qPrintable(QString("padding=%1 vertical=%2 label=%3 y=%4 h=%5 row=%6")
                                .arg(padding).arg(verticalPadding).arg(label->objectName())
                                .arg(label->mapToItem(entry, QPointF()).y()).arg(label->height()).arg(entry->height())));
                    }
                    const QPointF origin = label->mapToItem(entry, QPointF());
                    QVERIFY(qAbs(origin.x() - inset) <= 1 / dpr);
                    const QRectF preview = entry->property("effectivePreviewRect").toRectF();
                    QCOMPARE(preview.left(), inset);
                    QCOMPARE(preview.width(), label->width());
                    const qreal verticalInset = ZoinGallery::PixelGrid::cellVerticalInset(entry->height(), verticalPadding, dpr);
                    QVERIFY(qAbs(preview.top() - verticalInset) <= 1 / dpr);
                    QVERIFY(label->mapToItem(entry, {0, label->height()}).y()
                        <= entry->height() - verticalInset + 1 / dpr);
                    const QPointF frameOrigin = frame->mapToItem(layout->itemForIndex(1), QPointF());
                    QVERIFY(frameOrigin.y() >= verticalInset);
                    const QPointF sceneOrigin = label->mapToItem(view.contentItem(), QPointF());
                    QVERIFY(qAbs(sceneOrigin.x() * dpr - qRound(sceneOrigin.x() * dpr)) < .01);
                    QVERIFY(qAbs(sceneOrigin.y() * dpr - qRound(sceneOrigin.y() * dpr)) < .01);
                    QVERIFY(qAbs(label->width() * dpr - qRound(label->width() * dpr)) < .01);
                    QCOMPARE(label->mapToItem(view.contentItem(), {1, 0}) - sceneOrigin, QPointF(1, 0));
                    QCOMPARE(label->mapToItem(view.contentItem(), {0, 1}) - sceneOrigin, QPointF(0, 1));
                }
                QCOMPARE(frame->width(), folderLabel->width());
                QVERIFY(qAbs(frame->mapToItem(layout->itemForIndex(1), QPointF()).x()
                    - folderLabel->mapToItem(layout->itemForIndex(1), QPointF()).x()) < .01);
                const quint64 measurements = layout->iconCaptionMeasurementCount();
                layout->setCellHorizontalPadding(padding);
                QTest::qWait(30);
                QCOMPARE(layout->iconCaptionMeasurementCount(), measurements);
                QCOMPARE(layout->iconCaptionMeasurementCount(), beforeVerticalChange);
                QQuickItem *imageLeaf = nullptr;
                const QString imageName = mode == "icons"
                    ? "galleryThumbnailImage-0" : "galleryThumbnailShader-0";
                QTRY_VERIFY((imageLeaf = findVisualItem(panel, imageName)));
                for (auto *leaf : {imageLeaf, frame}) {
                    const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
                    const QString dimensions = QString("%1 padding=%2 vertical=%3 origin=%4,%5 size=%6,%7")
                        .arg(leaf->objectName()).arg(padding).arg(verticalPadding)
                        .arg(origin.x()).arg(origin.y()).arg(leaf->width()).arg(leaf->height());
                    QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01, qPrintable(dimensions));
                    QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01, qPrintable(dimensions));
                    QVERIFY2(qAbs(leaf->width() * dpr - qRound(leaf->width() * dpr)) < .01, qPrintable(dimensions));
                    QVERIFY2(qAbs(leaf->height() * dpr - qRound(leaf->height() * dpr)) < .01, qPrintable(dimensions));
                    QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
                    QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
                }
            }
        }
        // Gap-only changes must update both real caption leaves without
        // remeasuring wrapped text. Masonry image captions stay overlays.
        QVERIFY(setPanelObjectProperties(panel, "metrics", {
            {"cellHorizontalPadding", 4}, {"cellVerticalPadding", 4}}));
        for (qreal gap : {0.0, 3.0, 17.0, 32.0}) {
            const quint64 measurements = layout->iconCaptionMeasurementCount();
            QVERIFY(setPanelObjectProperties(panel, "metrics", {{"cellCaptionSpacing", gap}}));
            QTRY_COMPARE(layout->cellCaptionSpacing(), gap);
            auto *fileLabel = findVisualItem(panel, labelName);
            auto *folderLabel = findVisualItem(folderPreview, "folderPreviewTitle");
            auto *frame = findVisualItem(folderPreview, "folderPreviewFrame");
            QVERIFY(fileLabel && folderLabel && frame);
            const qreal snappedGap = qRound(gap * dpr) / dpr;
            if (mode != "masonry") {
                for (int index : {0, 1}) {
                    auto *entry = layout->itemForIndex(index);
                    auto *label = index == 0 ? fileLabel : folderLabel;
                    const QRectF preview = entry->property("effectivePreviewRect").toRectF();
                    QTRY_VERIFY(qAbs(label->mapToItem(entry, QPointF()).y()
                        - preview.bottom() - snappedGap) <= 1 / dpr);
                }
            } else {
                QTRY_VERIFY(qAbs(folderLabel->mapToScene({}).y()
                    - frame->mapToScene({0, frame->height()}).y()
                    - snappedGap) <= 1 / dpr);
            }
            QCOMPARE(layout->iconCaptionMeasurementCount(), measurements);
            for (auto *leaf : {fileLabel, folderLabel, frame}) {
                const QPointF origin = leaf->mapToScene({});
                QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
                QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
                QVERIFY(qAbs(leaf->width() * dpr - qRound(leaf->width() * dpr)) < .01);
                QVERIFY(qAbs(leaf->height() * dpr - qRound(leaf->height() * dpr)) < .01);
                QCOMPARE(leaf->mapToScene({1, 0}) - origin, QPointF(1, 0));
                QCOMPARE(leaf->mapToScene({0, 1}) - origin, QPointF(0, 1));
            }
        }
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"cellCaptionSpacing", 3}}));
        if (mode == "icons") {
            auto *entry = layout->itemForIndex(1);
            auto *title = findVisualItem(folderPreview, "folderPreviewTitle");
            const qreal height = title->height();
            // During a mode switch the Loader can still have its outgoing
            // extent. Caption space belongs to the committed row geometry.
            folderPreview->setHeight(entry->height() - 16);
            QTRY_COMPARE(title->height(), height);
            QVERIFY(title->height() + 1 / dpr >= title->property("contentHeight").toReal());
        }
        // At minimum zoom the native plan may clamp large padding to leave
        // usable content. Captions and folder frames must use that same inset.
        QVERIFY(setPanelObjectProperties(panel, "metrics", {
            {"cellHorizontalPadding", 4}, {"cellVerticalPadding", 32}}));
        panel->setProperty("density", mode == "grid" ? 96.0 : mode == "icons" ? 18.0 : 30.0);
        QCoreApplication::processEvents();
        for (int index : {0, 1}) {
            auto *entry = layout->itemForIndex(index);
            QVERIFY(entry);
            const QRectF preview = entry->property("effectivePreviewRect").toRectF();
            QVERIFY(preview.height() > 0);
            QCOMPARE(entry->property("cellVerticalInset").toReal(), preview.top());
        }
        QVERIFY(!view.grabWindow().isNull());
        runtime->shutdown();
    }

    void thumbnailTextureResidencyIsBounded() {
        GalleryThumbnailTextureCache cache(nullptr, 8192);
        QImage pixels(32, 32, QImage::Format_RGB32);
        pixels.fill(Qt::red);
        QQuickPixmap first(QUrl("image://residency/zg-thumb-first-v1"), pixels);
        QQuickPixmap second(QUrl("image://residency/zg-thumb-second-v1"), pixels);
        QQuickPixmap third(QUrl("image://residency/zg-thumb-third-v1"), pixels);
        QPointer<QQuickTextureFactory> firstFactory = first.textureFactory();
        QPointer<QQuickTextureFactory> secondFactory = second.textureFactory();
        QPointer<QQuickTextureFactory> thirdFactory = third.textureFactory();
        QVERIFY(cache.retain(first));
        QVERIFY(cache.retain(second));
        QCOMPARE(cache.count(), 2);
        QCOMPARE(cache.retainedBytes(), 8192);
        QVERIFY(cache.retain(first)); // first is most recently used.
        QCOMPARE(cache.count(), 2);
        QVERIFY(cache.retain(third));
        QVERIFY(cache.contains(firstFactory));
        QVERIFY(!cache.contains(secondFactory));
        QVERIFY(cache.contains(thirdFactory));
        QCOMPARE(cache.retainedBytes(), 8192);
        first.clear();
        second.clear();
        third.clear();
        QQuickPixmap::purgeCache();
        QVERIFY(firstFactory && thirdFactory);
        QVERIFY(!secondFactory);

        QQuickPixmap mutableFile(QUrl::fromLocalFile("/mutable-thumbnail.png"), pixels);
        QVERIFY(!cache.retain(mutableFile));
        QQuickPixmap unrelated(QUrl("image://residency/other-image"), pixels);
        QVERIFY(!cache.retain(unrelated));
        QQuickPixmap empty;
        QVERIFY(!cache.retain(empty));
        QImage large(64, 64, QImage::Format_RGB32);
        large.fill(Qt::blue);
        QQuickPixmap oversized(QUrl("image://residency/zg-thumb-oversized"), large);
        QVERIFY(!cache.retain(oversized));
        QCOMPARE(cache.retainedBytes(), 8192);
        cache.shutdown();
        QCOMPARE(cache.count(), 0);
        QCOMPARE(cache.retainedBytes(), 0);
        QQuickPixmap::purgeCache();
        QVERIFY(!firstFactory && !thirdFactory);
        QQuickPixmap afterShutdown(QUrl("image://residency/zg-thumb-after-shutdown"), pixels);
        QVERIFY(!cache.retain(afterShutdown));
        GalleryThumbnailTextureCache disabled(nullptr, 0);
        QVERIFY(!disabled.retain(afterShutdown));
        QCOMPARE(disabled.retainedBytes(), 0);

        QPointer<GalleryThumbnailTextureCache> engineCache;
        {
            QQmlEngine engine;
            engineCache = GalleryThumbnailTextureCache::forEngine(&engine);
            QCOMPARE(GalleryThumbnailTextureCache::forEngine(&engine), engineCache.data());
            QQmlEngine otherEngine;
            QVERIFY(GalleryThumbnailTextureCache::forEngine(&otherEngine) != engineCache);
            QQuickPixmap revision1(QUrl("image://residency/zg-thumb-revision-v1"), pixels);
            QQuickPixmap revision2(QUrl("image://residency/zg-thumb-revision-v2"), pixels);
            QVERIFY(engineCache->retain(revision1));
            QVERIFY(engineCache->retain(revision2));
            QCOMPARE(engineCache->count(), 2);
            QVERIFY(revision1.textureFactory() != revision2.textureFactory());
        }
        QVERIFY(!engineCache);
    }

    void folderPreviewGridAndPixels_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void folderThumbnailCornersAndScroll_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"masonry", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void folderThumbnailCornersAndScroll() {
        QFETCH(QString, mode);
        const bool benchmark = qEnvironmentVariableIsSet("ZOIN_FOLDER_THUMBNAIL_BENCHMARK");
        if (benchmark && mode != QStringLiteral("masonry"))
            QSKIP("The folder scroll benchmark uses Masonry");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = directory.path();
        const QColor imageColor("#17a654");
        const QColor folderColor("#f79f57");
        for (int index = 0; index < 9; ++index) {
            const QString name = QStringLiteral("tile-%1.png").arg(index);
            provider->names.append(name);
            QImage image(QSize(192 + 8 * index, 152), QImage::Format_RGB32);
            image.fill(imageColor);
            QVERIFY(image.save(directory.filePath(name)));
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-thumbnail-corners");
        QVariantList folders;
        for (int index = 0; index < (benchmark ? 64 : 1); ++index)
            folders.append(previewFolder(index));
        QVERIFY(session->applyExternalCatalog(folders, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "folderCornersSession", mode));
        QVERIFY(panel);
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(900, 570);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const qreal dpr = view.devicePixelRatio();
        panel->setProperty("devicePixelRatio", dpr);
        panel->setProperty("folderPreviewColor", folderColor);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);

        const auto folderPreview = [panel] {
            return findVisualItem(panel, "galleryFolderPreview-0");
        };
        const auto imageAt = [&](int index) -> QQuickItem * {
            auto *folder = folderPreview();
            return folder ? findVisualItem(folder, QStringLiteral("folderPreviewImage-%1").arg(index)) : nullptr;
        };
        const auto visibleIndexes = [&]() -> QVariantList {
            auto *folder = folderPreview();
            auto *grid = folder ? folder->findChild<MasonryLayout *>("folderPreviewGrid") : nullptr;
            return grid ? grid->visibleIndexes() : QVariantList{};
        };
        const auto ready = [&] {
            const auto indexes = visibleIndexes();
            if (indexes.isEmpty())
                return false;
            for (const auto &index : indexes) {
                auto *leaf = imageAt(index.toInt());
                if (!leaf || !leaf->isVisible() || leaf->width() <= 0 || leaf->height() <= 0
                    || leaf->property("status").toInt() != 1)
                    return false;
            }
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(ready(), 5000);
        if (benchmark) {
            QSignalSpy presented(&view, &QQuickWindow::frameSwapped);
            constexpr int leg = 72;
            const qreal range = qMin(1260.0, layout->contentHeight() - layout->height());
            QVERIFY(range > 500);
            QList<qint64> frames;
            QElapsedTimer timer;
            for (int sample = 0; sample < 6 * leg; ++sample) {
                const int phase = sample % (2 * leg);
                const qreal y = range * (phase <= leg ? phase : 2 * leg - phase) / leg;
                const auto previousFrameCount = presented.size();
                timer.start();
                layout->setContentY(y);
                view.update();
                QVERIFY(presented.size() > previousFrameCount || presented.wait(2000));
                if (sample >= 2 * leg)
                    frames.append(timer.nsecsElapsed());
            }
            qInfo().nospace() << "FOLDER_SCROLL api=" << int(view.rendererInterface()->graphicsApi())
                              << " dpr=" << dpr << " refresh=" << view.screen()->refreshRate()
                              << " range=" << range << " frames_ns=" << frames;
            layout->setContentY(0);
            QTRY_VERIFY_WITH_TIMEOUT(ready(), 5000);
        }
        const auto onPixelGrid = [](qreal coordinate) {
            return qAbs(coordinate - qRound(coordinate)) < .01;
        };
        const auto checkAlignment = [&](QQuickItem *leaf) {
            QVERIFY(leaf);
            QVERIFY(leaf->isVisible());
            const auto origin = leaf->mapToItem(view.contentItem(), QPointF{});
            const auto physical = origin * dpr;
            const auto detail = QStringLiteral("%1 origin (%2, %3) physical px")
                .arg(leaf->objectName()).arg(physical.x()).arg(physical.y());
            QVERIFY2(onPixelGrid(physical.x()) && onPixelGrid(physical.y()), qPrintable(detail));
            QVERIFY(onPixelGrid(leaf->width() * dpr) && onPixelGrid(leaf->height() * dpr));
            const auto xUnit = leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin;
            const auto yUnit = leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin;
            QVERIFY(qAbs(xUnit.x() - 1) < .0001 && qAbs(xUnit.y()) < .0001);
            QVERIFY(qAbs(yUnit.x()) < .0001 && qAbs(yUnit.y() - 1) < .0001);
        };
        for (const auto &index : visibleIndexes())
            checkAlignment(imageAt(index.toInt()));
        auto *leaf = imageAt(0);
        QVERIFY(leaf);
        const auto origin = leaf->mapToItem(view.contentItem(), QPointF{});
        const auto physical = origin * dpr;
        const auto capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        const auto pixel = physical.toPoint();
        const auto center = ((origin + QPointF(leaf->width() / 2, leaf->height() / 2)) * dpr).toPoint();
        QVERIFY(capture.rect().contains(pixel) && capture.rect().contains(center));
        QCOMPARE(capture.pixelColor(center), imageColor);
        if (qEnvironmentVariableIsSet("ZOIN_FOLDER_THUMBNAIL_CAPTURE"))
            QVERIFY(capture.save(qEnvironmentVariable("ZOIN_FOLDER_THUMBNAIL_CAPTURE")));
        QCOMPARE(capture.pixelColor(pixel), folderColor);
    }

    void textThumbnailPages() {
        if (!qEnvironmentVariableIsSet("ZOIN_TEST_NATIVE_RENDERER"))
            QSKIP("The masonry thumbnail shader needs a native renderer");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVariantList catalog;
        for (const QString &name : {QStringLiteral("Review.md"), QStringLiteral("Notes.txt")}) {
            QFile file(directory.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("# Weekly review\n\n**Milestones** for the next release\n\n"
                       "- Preview a document\n- Scroll through the folder\n- Reopen the panel\n\n"
                       "## Заметки\n\nПервая строка. Вторая строка.\n\n"
                       "    sample = 20\n    width = sample * 2\n");
            file.close();
            auto row = catalogEntry(catalog.size(), file.fileName());
            row["isImage"] = false;
            row["thumbnailKind"] = "text";
            catalog.append(row);
        }
        QQuickView view;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine());
        auto *session = runtime->createExternalSession("text-pages");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "textPageSession"));
        QVERIFY(panel);
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(640, 470);
        const qreal dpr = view.devicePixelRatio();
        panel->setProperty("devicePixelRatio", dpr);
        panel->setProperty("showCursor", false);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("density", 260);
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_COMPARE_WITH_TIMEOUT(runtime->thumbnailCacheStoreCount(), 2u, 5000);
        for (int i = 0; i < 2; ++i) {
            QQuickItem *image = nullptr;
            QTRY_VERIFY((image = findVisualItem(panel, QString("galleryThumbnailImage-%1").arg(i))));
            QTRY_COMPARE(image->property("status").toInt(), 1);
        }
        QSignalSpy presented(&view, &QQuickWindow::frameSwapped);
        view.update();
        QTRY_VERIFY(!presented.isEmpty());
        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        if (qEnvironmentVariableIsSet("ZOIN_TEXT_THUMBNAIL_CAPTURE"))
            QVERIFY(capture.save(qEnvironmentVariable("ZOIN_TEXT_THUMBNAIL_CAPTURE")));
        for (int i = 0; i < 2; ++i) {
            auto *image = findVisualItem(panel, QString("galleryThumbnailImage-%1").arg(i));
            auto *shader = findVisualItem(panel, QString("galleryThumbnailShader-%1").arg(i));
            auto *caption = findVisualItem(panel, QString("galleryMasonryLabel-%1").arg(i));
            for (auto *leaf : {image, shader, caption}) {
                QVERIFY(leaf);
                const auto origin = leaf->mapToItem(view.contentItem(), QPointF());
                const auto physical = origin * dpr;
                const auto description = QString("%1 at %2,%3 px (DPR %4)").arg(leaf->objectName())
                    .arg(physical.x()).arg(physical.y()).arg(dpr);
                QVERIFY2(qAbs(physical.x() - qRound(physical.x())) < .01
                         && qAbs(physical.y() - qRound(physical.y())) < .01, qPrintable(description));
                QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
                QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
            }
            const auto topLeft = shader->mapToItem(view.contentItem(), QPointF()) * dpr;
            const auto area = QRect(topLeft.toPoint(), (shader->size() * dpr).toSize());
            for (const qreal edge : {shader->width() * dpr, shader->height() * dpr})
                QVERIFY(qAbs(edge - qRound(edge)) < .01);
            const QRect sample(area.topLeft() + QPoint(8, 8), QSize(area.width() - 16, area.height() / 3));
            QVERIFY(capture.rect().contains(sample));
            int ink = 0, paper = 0;
            for (int y = sample.top(); y <= sample.bottom(); ++y) {
                for (int x = sample.left(); x <= sample.right(); ++x) {
                    const int light = qGray(capture.pixel(x, y));
                    ink += light < 150;
                    paper += light > 220;
                }
            }
            QVERIFY(ink > 100);
            QVERIFY(paper > sample.width() * sample.height() / 2);
        }
    }

    void compactThumbnailCorners_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"icons", "details", "columns"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void compactThumbnailCorners() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QColor imageColor("#17a654");
        QImage pixels(180, 120, QImage::Format_RGB32);
        pixels.fill(imageColor);
        const QString path = directory.filePath("thumbnail.png");
        QVERIFY(pixels.save(path));

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("compact-thumbnail-corners");
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "compactCornersSession", mode));
        QVERIFY(panel);
        panel->setProperty("showCursor", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(900, 570);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const qreal dpr = view.devicePixelRatio();

        QQuickItem *leaf = nullptr;
        QTRY_VERIFY((leaf = findVisualItem(panel, "galleryThumbnailImage-0")));
        QTRY_COMPARE(leaf->property("status").toInt(), 1);
        const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
        const QPointF physical = origin * dpr;
        QVERIFY2(qAbs(physical.x() - qRound(physical.x())) < .01
                 && qAbs(physical.y() - qRound(physical.y())) < .01,
                 qPrintable(QString("Thumbnail origin %1,%2 physical px").arg(physical.x()).arg(physical.y())));
        for (const qreal extent : {leaf->width() * dpr, leaf->height() * dpr})
            QVERIFY(qAbs(extent - qRound(extent)) < .01);
        QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
        const QSizeF painted(leaf->property("paintedWidth").toReal(),
                             leaf->property("paintedHeight").toReal());
        const QPointF topLeft = origin + QPointF((leaf->width() - painted.width()) / 2,
            (leaf->height() - painted.height()) / (mode == "icons" ? 1 : 2));
        const QPoint corner(qCeil(topLeft.x() * dpr), qCeil(topLeft.y() * dpr));
        const QPoint center = ((topLeft + QPointF(painted.width(), painted.height()) / 2) * dpr).toPoint();
        const QImage capture = view.grabWindow();
        QVERIFY(capture.rect().contains(corner) && capture.rect().contains(center));
        const QString captureDir = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!captureDir.isEmpty())
            QVERIFY(capture.save(captureDir + "/rounded-thumbnail-" + mode + ".png"));
        QCOMPARE(capture.pixelColor(center), imageColor);
        QVERIFY2(capture.pixelColor(corner) != imageColor,
                 qPrintable(QString("Square corner at %1,%2 physical px").arg(corner.x()).arg(corner.y())));
    }

    void folderPreviewGridAndPixels() {
        QFETCH(QString, mode);
        const QColor folderColor("#f79f57");
        QTemporaryDir dir;
        if (QFileInfo::exists("C:/Windows/Fonts/segoeui.ttf"))
            QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QQuickView view;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = dir.path();
        for (int i = 0; i < 16; ++i) {
            const QString name = QStringLiteral("photo%1.png").arg(i);
            provider->names.append(name);
            QImage image(i % 3 == 1 ? 41 : 73, i % 3 == 0 ? 41 : 73, QImage::Format_RGB32);
            image.fill(QColor::fromHsv(i * 23, 130, 210));
            for (int x = 0; x < image.width(); ++x)
                for (int y = 0; y < image.height(); ++y)
                    if ((x / 10 + y / 10) % 2 == 0) image.setPixelColor(x, y, image.pixelColor(x, y).lighter(120));
            QVERIFY(image.save(dir.filePath(name)));
        }
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("folder-pixels");
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "folderPixelSession"));
        QVERIFY(panel);
        QVERIFY(setPanelObjectProperties(panel, "theme", {{"folderIcon", folderColor}}));
        panel->setProperty("presentationMode", mode);
        panel->setProperty("listView", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QQuickItem *preview = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((preview = findVisualItem(panel, "galleryFolderPreview-0")), 5000);
        MasonryLayout *grid = nullptr;
        QTRY_VERIFY((grid = preview->findChild<MasonryLayout *>("folderPreviewGrid")));
        QVERIFY(grid->property("containedPreview").toBool());
        if (mode == "masonry") QVERIFY(!grid->clip());
        QTRY_COMPARE(grid->count(), 16);
        QTest::qWait(200);
        auto *childCatalog = qobject_cast<ZoinGallery::ExternalCatalogModel *>(grid->model());
        QVERIFY(childCatalog);
        // Contained cards have independent geometry. They must not start the
        // top-level catalog-wide probe/fit pass for the twelve hidden samples.
        QVERIFY(childCatalog->imageOriginalSizeAt(15).isEmpty());
        auto *title = findVisualItem(preview, "folderPreviewTitle");
        QVERIFY(title);
        auto *titleZone = findVisualItem(preview, "folderPreviewTitleZone");
        auto *frameZone = findVisualItem(preview, "folderPreviewFrameZone");
        auto *thumbnailsZone = findVisualItem(preview, "folderPreviewThumbnailsZone");
        QVERIFY(titleZone && frameZone && thumbnailsZone);
        QCOMPARE(titleZone->size(), title->size());
        QCOMPARE(frameZone->size(), frameZone->parentItem()->size());
        QCOMPARE(thumbnailsZone->size(), thumbnailsZone->parentItem()->size());
        if (mode == "grid") {
            const qreal reservedHeight = title->height();
            title->setProperty("text", QStringLiteral("Short"));
            QTest::qWait(50);
            QCOMPARE(title->property("lineCount").toInt(), 1);
            QCOMPARE(title->height(), reservedHeight);
            QCOMPARE(title->property("verticalAlignment").toInt(), int(Qt::AlignTop));
        }
        title->setProperty("font", QFont("Segoe UI", 9));
        title->setProperty("text", QStringLiteral("Folder with a long filename that wraps onto two lines"));
        QTest::qWait(100);
        if (mode == "icons")
            QVERIFY(title->property("lineCount").toInt() >= 2 && title->property("lineCount").toInt() <= 4);
        else
            QCOMPARE(title->property("lineCount").toInt(), 2);
        const QSizeF normalGridSize = grid->size();
        auto *outerLayout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        const QRectF outer = outerLayout->itemForIndex(0)->boundingRect();
        if (mode == "grid") {
            const qreal expectedWidth = qRound((outer.width() - 8) * view.devicePixelRatio())
                                        / view.devicePixelRatio();
            qInfo() << "[FIX:folder-grid-caption] actual/expected width"
                    << title->width() << expectedWidth;
            QCOMPARE(title->width(), expectedWidth);
            const auto *brick = outerLayout->itemForIndex(0);
            const QPointF titleOrigin = title->mapToItem(brick, QPointF());
            QVERIFY(qAbs(titleOrigin.x() - 4) <= 1 / view.devicePixelRatio());
        }
        qInfo() << "outer folder geometry" << outer;
        if (mode == "masonry")
            QVERIFY(qAbs(outer.width() - outer.height()) < 2);
        const auto checkPoint = [&](QQuickItem *leaf) {
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            const qreal dpr = view.devicePixelRatio();
            qInfo() << leaf->objectName() << "physical origin" << origin * dpr;
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.01);
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
        };
        for (int width : {79, 80, 149, 150, 299, 300}) {
            // The lazy Loader owns the grid's final geometry.
            grid->parentItem()->setSize({qreal(width), qreal(width)});
            grid->setTargetHeight(width);
            const int cells = width < 80 ? 1 : width < 150 ? 4 : width < 300 ? 9 : 16;
            QTest::qWait(150);
            QTRY_COMPARE(grid->visibleIndexes().size(), cells);
            for (int index = 0; index < cells; ++index)
                QVERIFY(grid->visibleIndexes().contains(index));
            int displayed = 0;
            for (int i = 0; i < 16; ++i) {
                auto *leaf = findVisualItem(preview, QStringLiteral("folderPreviewImage-%1").arg(i));
                if (!leaf || !leaf->isVisible() || leaf->width() <= 0) continue;
                ++displayed;
                QTRY_COMPARE_WITH_TIMEOUT(leaf->property("status").toInt(), 1, 3000);
                const QUrl cachedSource = leaf->property("source").toUrl();
                QCOMPARE(cachedSource.scheme(), QStringLiteral("image"));
                QVERIFY(cachedSource.path().startsWith(QStringLiteral("/zg-thumb-")));
                QCOMPARE(leaf->property("cache").toBool(), mode == QStringLiteral("masonry"));
                checkPoint(leaf);
                const QRectF paintedBounds = leaf->mapRectToItem(grid, leaf->boundingRect());
                QVERIFY2(grid->boundingRect().adjusted(-.001, -.001, .001, .001)
                             .contains(paintedBounds),
                         qPrintable(QStringLiteral("%1 paints outside its contained grid: %2,%3 %4x%5")
                             .arg(leaf->objectName()).arg(paintedBounds.x()).arg(paintedBounds.y())
                             .arg(paintedBounds.width()).arg(paintedBounds.height())));
                const QSize original = grid->indexOriginalSize(i);
                QVERIFY(original.width() > 1 && original.height() > 1);
                const QRectF geometry = grid->indexGeometry(i);
                QVERIFY(qAbs(geometry.width() / geometry.height() - qreal(original.width()) / original.height()) < .05);
            }
            QCOMPARE(displayed, cells);
        }
        QCOMPARE(title->property("horizontalAlignment").toInt(), int(Qt::AlignHCenter));
        QCOMPARE(title->property("maximumLineCount").toInt(), mode == "icons" ? 4 : 2);
        QCOMPARE(title->property("elide").toInt(), mode == "icons" ? int(Qt::ElideNone) : int(Qt::ElideRight));
        QCOMPARE(title->property("wrapMode").toInt(), mode == "icons" ? 3 : 4); // WrapAnywhere / Wrap
        checkPoint(title);
        auto *frame = findVisualItem(preview, "folderPreviewFrame");
        auto *tab = findVisualItem(preview, "folderPreviewTab");
        QVERIFY(frame && tab);
        const qreal dpr = view.devicePixelRatio();
        for (auto *part : {frame, tab}) {
            checkPoint(part);
            QVERIFY(qAbs(part->width()*dpr - qRound(part->width()*dpr)) < 0.01);
            QVERIFY(qAbs(part->height()*dpr - qRound(part->height()*dpr)) < 0.01);
        }
        QColor tabColor = folderColor;
        tabColor.setAlphaF(0.5);
        QCOMPARE(frame->property("color").value<QColor>(), folderColor);
        QCOMPARE(tab->property("color").value<QColor>().rgba(), tabColor.rgba());
        grid->parentItem()->setSize(normalGridSize);
        grid->setTargetHeight(qRound(normalGridSize.height()));
        QTest::qWait(300);
        QVERIFY(grid->mapToItem(preview, QPointF(0, grid->height())).y()
                < title->mapToItem(preview, QPointF()).y());
        QCOMPARE(outerLayout->itemForIndex(0)->boundingRect(), outer);
        const auto capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        const QPoint framePixel = (frame->mapToItem(view.contentItem(),
            QPointF(frame->width() / 2, 1 / dpr)) * dpr).toPoint();
        const QPoint tabPixel = (tab->mapToItem(view.contentItem(),
            QPointF(tab->width() / 2, frame->y() / 2)) * dpr).toPoint();
        QVERIFY(capture.rect().contains(framePixel));
        QVERIFY(capture.rect().contains(tabPixel));
        QCOMPARE(capture.pixelColor(framePixel), folderColor);
        tab->setVisible(false);
        const QColor behindTab = view.grabWindow().pixelColor(tabPixel);
        tab->setVisible(true);
        const QColor renderedTab = capture.pixelColor(tabPixel);
        QVERIFY(behindTab != folderColor);
        QVERIFY(qAbs(renderedTab.red() - (folderColor.red() + behindTab.red()) / 2) <= 1);
        QVERIFY(qAbs(renderedTab.green() - (folderColor.green() + behindTab.green()) / 2) <= 1);
        QVERIFY(qAbs(renderedTab.blue() - (folderColor.blue() + behindTab.blue()) / 2) <= 1);
        if (mode == "masonry") {
            grid->setClip(true);
            QTest::qWait(50);
            QCOMPARE(view.grabWindow(), capture);
            grid->setClip(false);
        }
        QVERIFY(capture.save(dir.filePath("folder-preview.png")));
        if (!qEnvironmentVariable("F4_FOLDER_PREVIEW_CAPTURE").isEmpty())
            QVERIFY(capture.save(qEnvironmentVariable("F4_FOLDER_PREVIEW_CAPTURE") + "-" + mode + ".png"));
        const QColor nextFolderColor("#397db1");
        QVERIFY(setPanelObjectProperties(panel, "theme", {{"folderIcon", nextFolderColor}}));
        QTRY_COMPARE(frame->property("color").value<QColor>(), nextFolderColor);
        QCOMPARE(view.grabWindow().pixelColor(framePixel), nextFolderColor);
        const auto applyFolderTint = [&](const QColor &color, bool tint, qulonglong revision) {
            return session->applyExternalAppearance({QVariantMap{
                {"entryId", session->entryIdAt(0)},
                {"highlightStyle", QVariantMap{{"tintIcon", tint},
                    {"normal", QVariantMap{{"foreground", color.name()}}}}}
            }}, revision);
        };
        const QColor firstTint("#46a67b");
        const QColor secondTint("#d58149");
        for (const auto &[color, revision] : {std::pair{firstTint, 2ULL}, std::pair{secondTint, 3ULL}}) {
            QVERIFY(applyFolderTint(color, true, revision));
            QCOMPARE(frame->property("color").value<QColor>(), color);
            auto transparent = color;
            transparent.setAlphaF(0.5);
            QCOMPARE(tab->property("color").value<QColor>().rgba(), transparent.rgba());
            QCOMPARE(view.grabWindow().pixelColor(framePixel), color);
            QCOMPARE(outerLayout->itemForIndex(0)->boundingRect(), outer);
            QVERIFY(findVisualItem(preview, "folderPreviewGrid") == grid);
        }
        // The native host supplies the artwork hue independently of the panel
        // palette. A tint-enabled theme with no explicit foreground inherits
        // the ordinary folder icon's color.
        QVERIFY(panel->setProperty("folderPreviewColor", folderColor));
        QVERIFY(session->applyExternalAppearance({QVariantMap{
            {"entryId", session->entryIdAt(0)},
            {"highlightStyle", QVariantMap{{"tintIcon", true}}}
        }}, 4));
        QCOMPARE(frame->property("color").value<QColor>(), nextFolderColor);
        QCOMPARE(view.grabWindow().pixelColor(framePixel), nextFolderColor);
        QVERIFY(applyFolderTint(secondTint, false, 5));
        QCOMPARE(frame->property("color").value<QColor>(), folderColor);
        for (const auto &nextMode : {"details", "grid", "icons", "masonry"}) {
            panel->setProperty("presentationMode", nextMode);
            if (QString::fromLatin1(nextMode) == "details") {
                QTRY_VERIFY(!findVisualItem(panel, "galleryFolderPreview-0")
                    || !findVisualItem(panel, "galleryFolderPreview-0")->isVisible());
            } else {
                QTRY_VERIFY((preview = findVisualItem(panel, "galleryFolderPreview-0")));
                QTRY_VERIFY(preview->property("hasUsablePreview").toBool());
                checkPoint(findVisualItem(preview, "folderPreviewTitle"));
            }
        }
    }

    void initTestCase() {
        if (!qEnvironmentVariableIsSet("ZOIN_TEST_NATIVE_RENDERER")
                && !qEnvironmentVariableIsSet("ZG_NATIVE_RENDER"))
            QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    }

    void masonryVectorAndRasterScenesAreIndependent() {
        if (!qEnvironmentVariableIsSet("ZOIN_TEST_NATIVE_RENDERER"))
            QSKIP("Native scene-branch regression");
        if (QFileInfo::exists("C:/Windows/Fonts/segoeui.ttf"))
            QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QTemporaryDir directory;
        const QString path = directory.filePath("scene-root.png");
        QImage pixels(120, 80, QImage::Format_RGB32);
        pixels.fill(QColor("orange"));
        QVERIFY(pixels.save(path));
        const QString svgPath = directory.filePath("scene-root.svg");
        QFile svg(svgPath);
        QVERIFY(svg.open(QIODevice::WriteOnly));
        svg.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"120\" height=\"80\">"
                  "<rect width=\"120\" height=\"80\" fill=\"magenta\"/></svg>");
        svg.close();
        const QString failedPath = directory.filePath("unreadable.svg");
        QFile failedFile(failedPath);
        QVERIFY(failedFile.open(QIODevice::WriteOnly));
        failedFile.write("<svg broken");
        failedFile.close();
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("masonry-scene-roots");
        auto catalog = plainCatalog(80);
        catalog[0] = catalogEntry(0, path);
        catalog[1] = catalogEntry(1, svgPath);
        catalog[2] = catalogEntry(2, failedPath);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "sceneRootSession"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("showCursor", false);
        panel->setProperty("animateLayoutChanges", false);
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QQuickItem *tile = nullptr;
        QTRY_VERIFY((tile = layout->itemForIndex(0)));
        QTRY_COMPARE(tile->parentItem()->objectName(), QString("galleryMasonryRasterBranch"));
        auto *rasterBranch = tile->parentItem();
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(1).isEmpty(), 5000);
        QQuickItem *vectorTile = nullptr;
        QTRY_VERIFY((vectorTile = layout->itemForIndex(1)));
        QTRY_COMPARE(vectorTile->parentItem()->objectName(), QString("galleryMasonryVectorBranch"));
        auto *vectorBranch = vectorTile->parentItem();
        QVERIFY(rasterBranch != vectorBranch);
        QVERIFY(rasterBranch->clip() && vectorBranch->clip());
        QVERIFY(!tile->clip() && !vectorTile->clip());
        QTRY_VERIFY(session->viewerDecodeFailedAt(2));
        QVERIFY(session->isVectorAt(2));
        QVERIFY(session->vectorSourceAt(2).isEmpty());
        auto *failedTile = layout->itemForIndex(2);
        QVERIFY(failedTile);
        auto *failedPreview = failedTile->property("previewContainerItem").value<QQuickItem *>();
        QVERIFY(failedPreview);
        QVERIFY2(!failedPreview->clip(), "An SVG failure paints an ordinary file icon and needs no SVG clip root");
        QQuickItem *image = nullptr;
        QQuickItem *caption = nullptr;
        QTRY_VERIFY((image = findVisualItem(tile, "galleryThumbnailImage-0")));
        QTRY_VERIFY((caption = findVisualItem(tile, "galleryMasonryLabel-0")));
        QQuickItem *vectorCaption = nullptr;
        QQuickItem *vectorSurface = nullptr;
        QTRY_VERIFY((vectorCaption = findVisualItem(vectorTile, "galleryMasonryLabel-1")));
        QTRY_VERIFY((vectorSurface = findVisualItem(vectorTile, "galleryVectorSurface")));
        QQuickItem *failedCaption = nullptr;
        QQuickItem *failedIcon = nullptr;
        QTRY_VERIFY((failedCaption = findVisualItem(failedTile, "galleryMasonryLabel-2")));
        QTRY_VERIFY((failedIcon = findVisualItem(failedTile, "galleryFallbackIcon-2")));
        QTRY_COMPARE(vectorSurface->parentItem()->property("sourceStatus").toInt(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(image->property("status").toInt(), 1, 5000);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTest::qWait(100);
        const qreal dpr = view.devicePixelRatio();
        for (auto *leaf : {image, caption, vectorCaption, vectorSurface, failedCaption, failedIcon}) {
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01,
                     qPrintable(QStringLiteral("%1 physical x=%2").arg(leaf->objectName()).arg(origin.x()*dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01,
                     qPrintable(QStringLiteral("%1 physical y=%2").arg(leaf->objectName()).arg(origin.y()*dpr, 0, 'f', 6)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0))-origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1))-origin, QPointF(0, 1));
        }
        const auto countOrange = [](const QImage &capture) {
            int result = 0;
            // Display P3 readback can encode the same orange differently.
            for (int y=0;y<capture.height();++y)
                for (int x=0;x<capture.width();++x) {
                    const auto c = capture.pixelColor(x,y);
                    result += c.red() > 220 && c.green() > 140 && c.green() < 195 && c.blue() < 85;
                }
            return result;
        };
        const QImage before = view.grabWindow();
        QVERIFY(countOrange(before) > 100);
        tile->setProperty("sceneVisible", false);
        QVERIFY(tile->isVisible());
        QTRY_COMPARE(countOrange(view.grabWindow()), 0);
        tile->setProperty("sceneVisible", true);
        QTRY_COMPARE(view.grabWindow(), before);
        rasterBranch->setClip(false);
        QTest::qWait(50);
        const auto unclipped = view.grabWindow();
        if (unclipped != before) {
            QVERIFY(before.save("masonry-row-clipped-before-175.png"));
            QVERIFY(unclipped.save("masonry-row-unclipped-after-175.png"));
        }
        QCOMPARE(unclipped.size(), before.size());
        const auto beforeRgb = before.convertToFormat(QImage::Format_ARGB32);
        const auto unclippedRgb = unclipped.convertToFormat(QImage::Format_ARGB32);
        int maximumDelta = 0;
        for (int y=0;y<before.height();++y) {
            const auto *a = reinterpret_cast<const QRgb *>(beforeRgb.constScanLine(y));
            const auto *b = reinterpret_cast<const QRgb *>(unclippedRgb.constScanLine(y));
            for (int x=0;x<before.width();++x)
                maximumDelta = std::max({maximumDelta, qAbs(qRed(a[x])-qRed(b[x])),
                    qAbs(qGreen(a[x])-qGreen(b[x])), qAbs(qBlue(a[x])-qBlue(b[x])),
                    qAbs(qAlpha(a[x])-qAlpha(b[x]))});
        }
        // Rebatching native glyphs can change the last color bit. The measured
        // 175% baseline differed at 48 edge pixels, by exactly one channel bit.
        QVERIFY2(maximumDelta <= 1, qPrintable(QString::number(maximumDelta)));
        rasterBranch->setClip(true);
        QVERIFY(before.save("masonry-scene-branches-175.png"));
        for (const qreal offset : {layout->indexGeometry(40).top(), qreal(0)}) {
            layout->setContentY(offset);
            for (auto *branch : {rasterBranch, vectorBranch}) {
                const QRectF clip = branch->mapRectToItem(layout, branch->clipRect());
                QVERIFY(qAbs(clip.x()) < .001 && qAbs(clip.y()) < .001);
                QVERIFY(qAbs(clip.width()-layout->width()) < .001);
                QVERIFY(qAbs(clip.height()-layout->height()) < .001);
                QVERIFY(branch->contains(branch->mapFromItem(layout, layout->boundingRect().center())));
                const QPointF origin = branch->mapToScene(branch->clipRect().topLeft());
                QVERIFY(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01);
                QVERIFY(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01);
            }
            const int target = offset > 0 ? 40 : 1;
            const QRectF targetRect = layout->indexGeometry(target);
            const QPointF targetPoint = layout->mapToScene(QPointF(
                targetRect.center().x(), targetRect.center().y()-layout->contentY()));
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, targetPoint.toPoint());
            QTRY_COMPARE(session->currentIndex(), target);
        }
        auto *nativeTile = qobject_cast<GalleryDelegateItem *>(tile);
        QVERIFY(nativeTile);
        const QRectF geometry = nativeTile->geometry();
        nativeTile->setGeometry(geometry.translated(0, 8/dpr), true, false);
        QVERIFY(nativeTile->geometryAnimationRunning());
        QCOMPARE(tile->parentItem(), layout->viewport());
        QCOMPARE(vectorTile->parentItem(), layout->viewport());
        QTRY_VERIFY(!nativeTile->geometryAnimationRunning());
        QCOMPARE(tile->parentItem(), rasterBranch);
        QCOMPARE(vectorTile->parentItem(), vectorBranch);
        nativeTile->setGeometry(geometry, false, false);
        runtime->shutdown();
    }

    void masonryFallbackVisibilityPreservesOpacityNode() {
        if (!qEnvironmentVariableIsSet("ZOIN_TEST_NATIVE_RENDERER"))
            QSKIP("Native fallback drawing-gate regression");
        if (QFileInfo::exists("C:/Windows/Fonts/segoeui.ttf"))
            QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QTemporaryDir directory;
        const QString path = directory.filePath("fallback-gate.png");
        QImage pixels(120, 80, QImage::Format_RGB32);
        pixels.fill(QColor("orange"));
        QVERIFY(pixels.save(path));
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("masonry-fallback-gate");
        session->setThumbnailsEnabled(false);
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "fallbackGateSession"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("showCursor", false);
        panel->setProperty("animateLayoutChanges", false);
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QQuickItem *icon = nullptr;
        QTRY_VERIFY((icon = findVisualItem(panel, "galleryFallbackIcon-0")));
        QTRY_VERIFY(icon->isVisible());
        auto *loader = icon->parentItem();
        QQuickItem *gate = nullptr;
        QTRY_VERIFY2((gate = findVisualItem(panel, "galleryFallbackDrawingGate-0")),
                    "Fallback visibility must not toggle the Loader's opacity node");
        QTRY_VERIFY(gate->property("sceneVisible").toBool());
        session->setThumbnailsEnabled(true);
        QQuickItem *image = nullptr;
        QTRY_VERIFY((image = findVisualItem(panel, "galleryThumbnailImage-0")));
        QTRY_COMPARE_WITH_TIMEOUT(image->property("status").toInt(), 1, 5000);
        QTRY_VERIFY(!gate->property("sceneVisible").toBool());
        QVERIFY(loader->isVisible());
        QCOMPARE(loader->opacity(), 1.0);
        QQuickItem *caption = nullptr;
        QTRY_VERIFY((caption = findVisualItem(panel, "galleryMasonryLabel-0")));
        const qreal dpr = view.devicePixelRatio();
        for (auto *leaf : {icon, image, caption}) {
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01,
                     qPrintable(QStringLiteral("%1 physical x=%2").arg(leaf->objectName()).arg(origin.x()*dpr)));
            QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01,
                     qPrintable(QStringLiteral("%1 physical y=%2").arg(leaf->objectName()).arg(origin.y()*dpr)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0))-origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1))-origin, QPointF(0, 1));
        }
        QVERIFY(view.grabWindow().save("masonry-fallback-drawing-gate-175.png"));
        runtime->shutdown();
    }

    void masonryDrawingSubtreesAreAccessibilityLeaves() {
#if QT_CONFIG(accessibility)
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("accessible-masonry");
        QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));
        auto *panel = createPanel(view, session, "accessibleMasonrySession", "masonry");
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QQuickItem *item = nullptr;
        QTRY_VERIFY((item = layout->itemForIndex(0)));
        auto *accessible = QAccessible::queryAccessibleInterface(item);
        QVERIFY(accessible);
        QCOMPARE(accessible->role(), QAccessible::ListItem);
        QCOMPARE(accessible->text(QAccessible::Name), item->property("effectiveDisplayName").toString());
        QVERIFY(accessible->parent());
        QCOMPARE(accessible->parent()->object(), panel);
        QCOMPARE(accessible->parent()->role(), QAccessible::List);
        QSignalSpy opened(panel, SIGNAL(openRequested(QString,int,bool,bool)));
        QVERIFY(opened.isValid());
        QVERIFY(accessible->actionInterface());
        accessible->actionInterface()->doAction(QAccessibleActionInterface::pressAction());
        QCOMPARE(opened.count(), 1);
        QQmlComponent rowDrawing(view.engine());
        rowDrawing.setData(R"QML(
            import QtQuick
            Item { Accessible.role: Accessible.StaticText; Accessible.name: "row drawing internals" }
        )QML", QUrl("inline:RowDrawingAccessibleLabel.qml"));
        QTRY_VERIFY(rowDrawing.status() != QQmlComponent::Loading);
        QVERIFY2(rowDrawing.isReady(), qPrintable(rowDrawing.errorString()));
        QScopedPointer<QObject> rowLabel(rowDrawing.create());
        auto *rowLabelItem = qobject_cast<QQuickItem *>(rowLabel.data());
        QVERIFY(rowLabelItem);
        rowLabelItem->setParentItem(item);
        QCOMPARE(accessible->childCount(), 0);
        // Rows with independent controls still expose their descendants.
        QVERIFY(item->setProperty("accessibleChildrenDecorative", false));
        QVERIFY(accessible->childCount() > 0);
        QVERIFY(item->setProperty("accessibleChildrenDecorative", true));
        QCOMPARE(accessible->childCount(), 0);
        for (auto *decoration : {
                 item->property("previewContainerItem").value<QQuickItem *>(),
                 panel->findChild<QQuickItem *>("galleryVectorSceneCache")}) {
            QVERIFY(decoration);
            QQmlComponent drawingLabel(view.engine());
            drawingLabel.setData(R"QML(
                import QtQuick
                Item { Accessible.role: Accessible.StaticText; Accessible.name: "drawing internals" }
            )QML", QUrl("inline:DecorativeAccessibleLabel.qml"));
            QTRY_VERIFY(drawingLabel.status() != QQmlComponent::Loading);
            QVERIFY2(drawingLabel.isReady(), qPrintable(drawingLabel.errorString()));
            QScopedPointer<QObject> label(drawingLabel.create());
            auto *labelItem = qobject_cast<QQuickItem *>(label.data());
            QVERIFY(labelItem);
            labelItem->setParentItem(decoration);
            auto *interface = QAccessible::queryAccessibleInterface(decoration);
            QVERIFY(interface);
            QCOMPARE(interface->role(), QAccessible::NoRole);
            QVERIFY(interface->state().invisible);
            QCOMPARE(interface->childCount(), 0);
            static QObject *geometryProbe = nullptr;
            static int locationEvents = 0;
            const bool accessibilityWasActive = QAccessible::isActive();
            const auto oldHandler = QAccessible::installUpdateHandler([](QAccessibleEvent *event) {
                if (event->object() == geometryProbe && event->type() == QAccessible::LocationChanged)
                    ++locationEvents;
            });
            const auto restoreAccessibility = qScopeGuard([&] {
                geometryProbe = nullptr;
                QAccessible::installUpdateHandler(oldHandler);
                QAccessible::setActive(accessibilityWasActive);
            });
            QAccessible::setActive(true);
            geometryProbe = labelItem;
            locationEvents = 0;
            labelItem->setX(1 / view.devicePixelRatio());
            QVERIFY(locationEvents > 0);
            geometryProbe = decoration;
            locationEvents = 0;
            const qreal previousWidth = decoration->width();
            decoration->setWidth(previousWidth + 1 / view.devicePixelRatio());
            QCOMPARE(locationEvents, 0);
            decoration->setWidth(previousWidth);
        }
        runtime->shutdown();
#else
        QSKIP("Qt accessibility is disabled");
#endif
    }

    void panelThemeColorsUpdateLiveAfterConstruction() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("live-panel-theme"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));
        session->setCurrentIndex(1);

        QObject *panel = createPanel(
            view, session, QStringLiteral("livePanelThemeSession"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(panelItem);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 80, 3000);

        const QVariantMap firstTheme{
            {QStringLiteral("panelBackground"),
             QStringLiteral("#101112")},
            {QStringLiteral("text"), QStringLiteral("#202122")},
            {QStringLiteral("cursor"), QStringLiteral("#303132")},
            {QStringLiteral("cardCursorBorder"),
             QStringLiteral("#404142")},
            {QStringLiteral("itemBackground"),
             QStringLiteral("#505152")},
            {QStringLiteral("directoryBackground"),
             QStringLiteral("#606162")},
            {QStringLiteral("itemHover"), QStringLiteral("#707172")},
            {QStringLiteral("labelBackground"),
             QStringLiteral("#80737475")},
            {QStringLiteral("previewBackdrop"),
             QStringLiteral("#90767778")},
            {QStringLiteral("scrollBarHandle"),
             QStringLiteral("#808182")},
            {QStringLiteral("scrollBarTrackHovered"),
             QStringLiteral("#909192")},
        };
        QVERIFY(setPanelObjectProperties(panel, "theme", firstTheme));

        QQuickItem *cursorSurface = nullptr;
        QQuickItem *plainSurface = nullptr;
        QQuickItem *previewBackdrop = nullptr;
        QQuickItem *scrollBar = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (cursorSurface = findVisualItem(
                 panelItem,
                 QStringLiteral("gallerySelectionSurface-1"))),
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            (plainSurface = findVisualItem(
                 panelItem,
                 QStringLiteral("gallerySelectionSurface-0"))),
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            (previewBackdrop = panel->findChild<QQuickItem *>(
                 QStringLiteral("galleryThumbnailBackdrop-0"))),
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            (scrollBar = panel->findChild<QQuickItem *>(
                 QStringLiteral("galleryPanelScrollBar"))),
            3000);

        QCOMPARE(panel->property("backgroundColor").value<QColor>(),
                 QColor(QStringLiteral("#101112")));
        QCOMPARE(panel->property("foregroundColor").value<QColor>(),
                 QColor(QStringLiteral("#202122")));
        QCOMPARE(cursorSurface->property("color").value<QColor>(),
                 QColor(QStringLiteral("#303132")));
        QCOMPARE(cursorSurface->property("visualBorderColor").value<QColor>(),
                 QColor(QStringLiteral("#404142")));
        QCOMPARE(plainSurface->property("color").value<QColor>(),
                 QColor(QStringLiteral("#505152")));
        QCOMPARE(previewBackdrop->property("color").value<QColor>(),
                 QColor(QStringLiteral("#90767778")));
        QCOMPARE(scrollBar->property("handleColor").value<QColor>(),
                 QColor(QStringLiteral("#808182")));
        QCOMPARE(scrollBar->property("trackHoveredColor").value<QColor>(),
                 QColor(QStringLiteral("#909192")));

        auto *plainBrick = plainSurface->parentItem();
        auto *hoverPointer = plainBrick
            ? plainBrick->findChild<QQuickItem *>(
                  QStringLiteral("gallerySelectionSurface-0"))
            : nullptr;
        QVERIFY(plainBrick && hoverPointer);
        QVERIFY(!hoverPointer->property("hoverEnabled").toBool());
        QVERIFY(panel->setProperty("hoveredIndex", 0));
        QTRY_COMPARE_WITH_TIMEOUT(
            plainSurface->property("color").value<QColor>(),
            QColor(QStringLiteral("#707172")), 3000);

        const QVariantMap secondTheme{
            {QStringLiteral("panelBackground"),
             QStringLiteral("#111213")},
            {QStringLiteral("text"), QStringLiteral("#212223")},
            {QStringLiteral("cursor"), QStringLiteral("#313233")},
            {QStringLiteral("cardCursorBorder"),
             QStringLiteral("#414243")},
            {QStringLiteral("itemBackground"),
             QStringLiteral("#515253")},
            {QStringLiteral("directoryBackground"),
             QStringLiteral("#616263")},
            {QStringLiteral("itemHover"), QStringLiteral("#717273")},
            {QStringLiteral("labelBackground"),
             QStringLiteral("#81747576")},
            {QStringLiteral("previewBackdrop"),
             QStringLiteral("#91777879")},
            {QStringLiteral("scrollBarHandle"),
             QStringLiteral("#818283")},
            {QStringLiteral("scrollBarTrackHovered"),
             QStringLiteral("#919293")},
        };
        QVERIFY(setPanelObjectProperties(panel, "theme", secondTheme));

        // A hovered brick must keep observing the live semantic color rather
        // than retaining the value captured when its delegate was created.
        QTRY_COMPARE_WITH_TIMEOUT(
            plainSurface->property("color").value<QColor>(),
            QColor(QStringLiteral("#717273")), 3000);
        QVERIFY(panel->setProperty("hoveredIndex", -1));
        QTRY_COMPARE_WITH_TIMEOUT(
            cursorSurface->property("color").value<QColor>(),
            QColor(QStringLiteral("#313233")), 3000);
        QCOMPARE(cursorSurface->property("visualBorderColor").value<QColor>(),
                 QColor(QStringLiteral("#414243")));
        QCOMPARE(plainSurface->property("color").value<QColor>(),
                 QColor(QStringLiteral("#515253")));
        QCOMPARE(previewBackdrop->property("color").value<QColor>(),
                 QColor(QStringLiteral("#91777879")));
        QCOMPARE(scrollBar->property("handleColor").value<QColor>(),
                 QColor(QStringLiteral("#818283")));
        QCOMPARE(scrollBar->property("trackHoveredColor").value<QColor>(),
                 QColor(QStringLiteral("#919293")));
        QCOMPARE(findVisualItem(
                     panelItem,
                     QStringLiteral("gallerySelectionSurface-1")),
                 cursorSurface);
        QCOMPARE(panel->findChild<QQuickItem *>(
                     QStringLiteral("galleryPanelScrollBar")),
                 scrollBar);

        // Hover belongs to the shared BrickItem surface. Verify every
        // presentation, including the compact Details rows and Icons mode
        // that historically bypassed this state entirely.
        const QList<QPair<QString, MasonryLayout::PresentationMode>> modes{
            {QStringLiteral("masonry"), MasonryLayout::Masonry},
            {QStringLiteral("columns"), MasonryLayout::Columns},
            {QStringLiteral("details"), MasonryLayout::Details},
            {QStringLiteral("grid"), MasonryLayout::Grid},
            {QStringLiteral("icons"), MasonryLayout::Icons},
        };
        for (const auto &[name, mode] : modes) {
            panel->setProperty("presentationMode", name);
            QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(), mode, 3000);
            QQuickItem *surface = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (surface = findVisualItem(
                    panelItem,
                    QStringLiteral("gallerySelectionSurface-0"))),
                3000);
            QQuickItem *brick = surface->parentItem();
            QVERIFY(brick);
            QVERIFY(panel->setProperty("hoveredIndex", 0));
            QTRY_COMPARE_WITH_TIMEOUT(
                surface->property("color").value<QColor>(),
                QColor(QStringLiteral("#717273")), 3000);
            QVERIFY(panel->setProperty("hoveredIndex", -1));
        }
    }

    void cursorKeepsNormalIconColorAndOpacity_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"icons", "grid", "masonry", "details", "columns"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void cursorKeepsNormalIconColorAndOpacity() {
        QFETCH(QString, mode);
        QVariantList catalog;
        for (int index = 0; index < 2; ++index) {
            auto entry = catalogEntry(index);
            entry["isDir"] = index == 0;
            entry["name"] = index == 0 ? "folder" : "file.txt";
            entry["highlightStyle"] = QVariantMap{
                {"normal", QVariantMap{{"foreground", "#dc823a"}}},
                {"cursor", QVariantMap{{"foreground", "#70baff"}}},
            };
            catalog.append(entry);
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("normal-icon-color"));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = createPanel(view, session, QStringLiteral("normalIconSession"), mode);
        QVERIFY(panel);
        panel->setProperty("showCursor", true);
        for (int cursor = 0; cursor < 2; ++cursor) {
            session->setCurrentIndex(cursor);
            for (int index = 0; index < 2; ++index) {
                QQuickItem *icon = nullptr;
                QTRY_VERIFY_WITH_TIMEOUT((icon = panel->findChild<QQuickItem *>(
                    QStringLiteral("galleryFallbackIcon-%1").arg(index))), 3000);
                auto *loader = icon->parentItem();
                QVERIFY(loader);
                QTRY_COMPARE_WITH_TIMEOUT(loader->property("effectiveIconColor").value<QColor>(),
                    QColor(QStringLiteral("#dc823a")), 3000);
                QCOMPARE(loader->opacity(), 1.0);
            }
        }
    }

    void neutralPanelTextColorsLeaveSemanticIconColorsAlone() {
        QVariantMap folder = catalogEntry(0);
        folder[QStringLiteral("name")] = QStringLiteral("folder");
        folder[QStringLiteral("isDir")] = true;
        folder[QStringLiteral("highlightStyle")] = QVariantMap{
            {QStringLiteral("normal"), QVariantMap{
                 {QStringLiteral("foreground"), QStringLiteral("#ff00ff")},
             }},
        };
        QVariantMap file = catalogEntry(1);
        file[QStringLiteral("name")] = QStringLiteral("file.txt");
        file[QStringLiteral("highlightStyle")] = QVariantMap{
            {QStringLiteral("normal"), QVariantMap{
                 {QStringLiteral("foreground"), QStringLiteral("#00ff00")},
             }},
        };

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("neutral-panel-text-colors"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(QVariantList{folder, file}, 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("neutralPanelTextSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("showCursor", false);
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("text"), QStringLiteral("#222222")},
            {QStringLiteral("mutedText"), QStringLiteral("#333333")},
            {QStringLiteral("fileText"), QStringLiteral("#c4cbd3")},
            {QStringLiteral("folderText"), QStringLiteral("#ffffff")},
            {QStringLiteral("neutralFileTextColors"), true},
            {QStringLiteral("folderIcon"), QStringLiteral("#5ab2f1")},
        }));

        const auto findItem = [panel](const QString &name) {
            return panel->findChild<QQuickItem *>(name);
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            findItem(QStringLiteral("galleryBaseName-0"))
            && findItem(QStringLiteral("galleryBaseName-1")), 3000);
        auto *folderText = findItem(QStringLiteral("galleryBaseName-0"));
        auto *fileText = findItem(QStringLiteral("galleryBaseName-1"));
        auto *folderIcon = findItem(QStringLiteral("galleryFallbackIcon-0"));
        auto *fileIcon = findItem(QStringLiteral("galleryFallbackIcon-1"));
        QVERIFY(folderText && fileText && folderIcon && fileIcon);

        QCOMPARE(folderText->property("color").value<QColor>(),
                 QColor(QStringLiteral("#ffffff")));
        QCOMPARE(fileText->property("color").value<QColor>(),
                 QColor(QStringLiteral("#c4cbd3")));
        const QColor fileIconColor = fileIcon->property(
            "effectiveIconColor").value<QColor>();
        QCOMPARE(fileIconColor, QColor(QStringLiteral("#00ff00")));
        QCOMPARE(folderIcon->property("effectiveIconColor").value<QColor>(),
                 QColor(QStringLiteral("#ff00ff")));

        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("text"), QStringLiteral("#222222")},
            {QStringLiteral("mutedText"), QStringLiteral("#333333")},
            {QStringLiteral("fileText"), QStringLiteral("#c4cbd3")},
            {QStringLiteral("folderText"), QStringLiteral("#ffffff")},
            {QStringLiteral("neutralFileTextColors"), false},
            {QStringLiteral("folderIcon"), QStringLiteral("#5ab2f1")},
        }));
        QTRY_COMPARE_WITH_TIMEOUT(
            folderText->property("color").value<QColor>(),
            QColor(QStringLiteral("#ff00ff")), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(
            fileText->property("color").value<QColor>(),
            QColor(QStringLiteral("#00ff00")), 3000);
        QCOMPARE(fileIcon->property("effectiveIconColor").value<QColor>(),
                 fileIconColor);
    }

    void iconRasterLoadsCoalesceBeforeDrawing() {
#ifndef Q_MOC_RUN
        QQuickView view;
        ZoinGallery::GalleryRuntime::registerTypes();
        auto *provider = new CompactIconProvider;
        provider->recordRequests = true;
        view.engine()->addImageProvider("coalesced-icon", provider);
        QQmlComponent component(view.engine());
        component.setData(QByteArrayLiteral(R"(
            import QtQuick
            import QtQuick.Controls.impl
            import ZoinGallery.Native 1.0
            Item {
                width: 160; height: 96
                GalleryIconImage {
                    objectName: "coalescedRasterLeaf"
                    x: 8; y: 8; width: 32; height: 32
                    source: "image://coalesced-icon/initial"
                    sourceSize: Qt.size(width, height)
                    color: "red"
                    cache: false
                }
            }
        )"), QUrl());
        QScopedPointer<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *item = qobject_cast<QQuickItem *>(root.data());
        QVERIFY(item);
        view.setContent(QUrl(), &component, item);
        view.resize(160, 96);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *icon = root->findChild<QQuickItem *>("coalescedRasterLeaf");
        QVERIFY(icon);
        QTRY_VERIFY(!provider->requests.isEmpty());
        view.grabWindow();
        provider->requests.clear();
        icon->setProperty("source", QUrl("image://coalesced-icon/final"));
        icon->setWidth(40);
        icon->setHeight(48);
        icon->setProperty("color", QColor(Qt::blue));
        const QImage image = view.grabWindow();
        QCOMPARE(provider->requests.size(), 1);
        QCOMPARE(provider->requests.first().first, QString("final"));
        const qreal dpr = view.devicePixelRatio();
        QCOMPARE(provider->requests.first().second,
                 QSize(qRound(40 * dpr), qRound(48 * dpr)));
        const QPointF origin = icon->mapToScene(QPointF());
        QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001);
        QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001);
        QCOMPARE(icon->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(icon->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        QCOMPARE(image.pixelColor(qRound(24 * dpr), qRound(24 * dpr)), QColor(Qt::blue));
        image.save("coalesced-raster-icon-175.png");
        icon->setProperty("source", QUrl());
        QCOMPARE(icon->property("status").toInt(), 0);
#endif
    }

    void nearbyDelegatesArePreparedWithoutChangingVisibleRange_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("columns") << QStringLiteral("columns");
        QTest::newRow("masonry") << QStringLiteral("masonry");
    }

    void nearbyDelegatesArePreparedWithoutChangingVisibleRange() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("nearby-preparation-" + mode);
        QVERIFY(session->applyExternalCatalog(plainCatalog(2000), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "preparedSession", mode));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        view.resize(640, 480);
        view.show();
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        QTest::qWait(200);
        const QVariantList visible = layout->visibleIndexes();
        const int next = visible.last().toInt() + 1;
        QQuickItem *prepared = nullptr;
        QTRY_VERIFY2_WITH_TIMEOUT((prepared = layout->itemForIndex(next)),
            qPrintable(QString("mode=%1 next=%2 visible=%3..%4 extent=%5 height=%6 density=%7 target=%8")
                .arg(mode).arg(next).arg(visible.first().toInt()).arg(visible.last().toInt())
                .arg(layout->contentHeight()).arg(layout->height()).arg(layout->density())
                .arg(layout->indexGeometry(next).y())), 3000);
        if (mode == "masonry" && prepared->property("nativeCullingAvailable").toBool())
            QVERIFY(!prepared->property("sceneVisible").toBool());
        else
            QVERIFY(!prepared->isVisible());
        QCOMPARE(layout->visibleIndexes(), visible);
        QVERIFY(!visible.contains(next));
        QVERIFY(panel->findChildren<GalleryDelegateItem *>().size() <= visible.size() * 3 + 64);
        QPointer<QQuickItem> retained(prepared);
        const QRectF target = layout->indexGeometry(next);
        layout->setContentY(mode == "columns" ? target.left() : target.top());
        QTRY_VERIFY(layout->visibleIndexes().contains(next));
        QCOMPARE(layout->itemForIndex(next), retained.data());
        QVERIFY(retained->isVisible());
        // A distant jump changes the visible range immediately. The bounded
        // recent-row working set may retain the old row for reverse scrolling.
        layout->setContentY(layout->contentHeight());
        QVERIFY(!layout->visibleIndexes().contains(next));
        QTest::qWait(600);
        QVERIFY(panel->findChildren<GalleryDelegateItem *>().size()
            <= layout->visibleIndexes().size() * 3 + 192);
        for (auto *item : panel->findChildren<GalleryDelegateItem *>()) {
            if (item->isVisible() && (mode != "masonry" || item->sceneVisible()))
                QVERIFY(layout->visibleIndexes().contains(item->viewIndex()));
        }
        if (mode == "masonry") {
            int clearedSnapshots = 0;
            QSet<GalleryDelegateItem *> observed;
            QObject observer;
            for (int step = 1; step <= 6; ++step) {
                for (auto *item : panel->findChildren<GalleryDelegateItem *>()) {
                    if (observed.contains(item)) continue;
                    observed.insert(item);
                    connect(item, &GalleryDelegateItem::visualRowChanged,
                            &observer, [item, &clearedSnapshots] {
                        clearedSnapshots += !item->visualRow().value("valid").toBool();
                    });
                    connect(item, &QObject::destroyed, &observer,
                            [item, &observed] { observed.remove(item); });
                }
                layout->setContentY(layout->contentHeight() * step / 7);
                QTest::qWait(40);
            }
            // A parked slot clears presentation once, keeping coherent
            // metadata until reassignment instead of broadcasting an empty row.
            QCOMPARE(clearedSnapshots, 0);
        }
        runtime->shutdown();
    }

    void parkedBitmapKeepsReadySource_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "grid"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void parkedBitmapKeepsReadySource() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QImage pixels(180, 120, QImage::Format_RGB32);
        pixels.fill(Qt::red);
        const QString path = directory.filePath("retained.png");
        QVERIFY(pixels.save(path));
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("parked-bitmap-" + mode);
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "parkedBitmapSession", mode));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QPointer<QQuickItem> image;
        QTRY_VERIFY_WITH_TIMEOUT((image = findVisualItem(panel, "galleryThumbnailImage-0")), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(image->property("status").toInt(), 1, 5000);
        auto *tile = qobject_cast<GalleryDelegateItem *>(layout->itemForIndex(0));
        QVERIFY(tile);
        const QUrl originalSource = image->property("source").toUrl();
        QVERIFY(!originalSource.isEmpty());
        QCOMPARE(originalSource.scheme(), QStringLiteral("image"));
        QVERIFY(originalSource.path().startsWith(QStringLiteral("/zg-thumb-")));
        QCOMPARE(image->property("cache").toBool(), mode == QStringLiteral("masonry"));
        QVERIFY(qobject_cast<GalleryThumbnailImage *>(image.data()));
        auto *textures = GalleryThumbnailTextureCache::forEngine(view.engine(), false);
        if (mode == QStringLiteral("masonry")) {
            QVERIFY(textures);
            QVERIFY(textures->count() > 0);
            QVERIFY(textures->retainedBytes() <= 64 * 1024 * 1024);
        }
        const auto property = image->metaObject()->property(image->metaObject()->indexOfProperty("source"));
        QSignalSpy sourceChanges(image, property.notifySignal());
        const int sourceIndex = tile->sourceIndex();
        tile->setViewSourceIndexes(-1, -1);
        QTest::qWait(40);
        QVERIFY(image);
        QCOMPARE(image->property("source").toUrl(), originalSource);
        QCOMPARE(image->property("status").toInt(), 1);
        QVERIFY(sourceChanges.isEmpty());
        tile->setViewSourceIndexes(0, sourceIndex);
        QTest::qWait(40);
        QVERIFY(image);
        QCOMPARE(image->property("source").toUrl(), originalSource);
        QCOMPARE(image->property("status").toInt(), 1);
        QVERIFY(sourceChanges.isEmpty());
        tile->setViewSourceIndexes(-1, -1);
        session->setThumbnailsEnabled(false);
        QTRY_VERIFY(!image || image->property("source").toUrl().isEmpty());
        session->setThumbnailsEnabled(true);
        QTest::qWait(40);
        // Preference changes can recommit the model-visible row. A slot that
        // remains parked must stay empty after the explicit disable above.
        if (tile->viewIndex() < 0)
            QVERIFY(!image || image->property("source").toUrl().isEmpty());
        tile->setViewSourceIndexes(0, sourceIndex);
        QTRY_VERIFY((image = findVisualItem(panel, "galleryThumbnailImage-0")));
        QTRY_COMPARE(image->property("status").toInt(), 1);
        QCOMPARE(image->property("source").toUrl(), originalSource);

        pixels.fill(Qt::blue);
        const QString replacementPath = directory.filePath("replacement.png");
        QVERIFY(pixels.save(replacementPath));
        const QUrl replacementSource = QUrl::fromLocalFile(replacementPath);
        QSignalSpy replacementChanges(image, property.notifySignal());
        auto row = tile->visualRow();
        row["entryId"] = QStringLiteral("replacement-entry");
        row["imageIdUrl"] = replacementSource.toString();
        tile->beginVisualUpdate();
        tile->setVisualRow(row);
        QCOMPARE(image->property("source").toUrl(), originalSource);
        QVERIFY(replacementChanges.isEmpty());
        tile->endVisualUpdate();
        QTRY_COMPARE(image->property("source").toUrl(), replacementSource);
        QTRY_COMPARE(image->property("status").toInt(), 1);
        QCOMPARE(replacementChanges.size(), 1);
        QVERIFY(!image->property("cache").toBool());
        QQuickItem *shader = nullptr;
        QTRY_VERIFY((shader = findVisualItem(panel, "galleryThumbnailShader-0")));
        if (mode == QStringLiteral("masonry")) {
            QCOMPARE(shader->size(), shader->parentItem()->size());
        }
        QTest::qWait(50);
        const QPointF centre = shader->mapToScene(QPointF(shader->width() / 2, shader->height() / 2));
        const QImage frame = view.grabWindow();
        const QColor displayed = frame.pixelColor(qRound(centre.x() * view.devicePixelRatio()),
                                                 qRound(centre.y() * view.devicePixelRatio()));
        QVERIFY2(displayed.blue() > displayed.red() + 100, qPrintable(displayed.name()));
        const QPointF origin = shader->mapToScene(QPointF());
        QVERIFY(qAbs(origin.x() * view.devicePixelRatio() - qRound(origin.x() * view.devicePixelRatio())) < .01);
        QVERIFY(qAbs(origin.y() * view.devicePixelRatio() - qRound(origin.y() * view.devicePixelRatio())) < .01);
        QCOMPARE(shader->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(shader->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!capture.isEmpty()) QVERIFY(frame.save(capture + "/bitmap-retention-replacement-" + mode + ".png"));
        row["entryId"] = QStringLiteral("unreadable-entry");
        row["imageIdUrl"] = QUrl::fromLocalFile(directory.filePath("missing.png")).toString();
        tile->beginVisualUpdate();
        tile->setVisualRow(row);
        tile->endVisualUpdate();
        QTRY_COMPARE(image->property("status").toInt(), 3);
        QCOMPARE(image->implicitWidth(), 0.0);
        row["entryId"] = QStringLiteral("recovered-entry");
        row["imageIdUrl"] = replacementSource.toString();
        tile->beginVisualUpdate();
        tile->setVisualRow(row);
        tile->endVisualUpdate();
        QTRY_COMPARE(image->property("source").toUrl(), replacementSource);
        QTRY_COMPARE(image->property("status").toInt(), 1);
        runtime->shutdown();
        if (textures) QCOMPARE(textures->retainedBytes(), 0);
    }

    void recycledPreviewReopensAfterRowGeometryCommit() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("recycled-preview-commit");
        QVERIFY(session->applyExternalCatalog(plainCatalog(300), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "rowCommitSession"));
        QVERIFY(panel);
        QVERIFY(panel->setProperty("devicePixelRatio", view.devicePixelRatio()));
        panel->setProperty("listView", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        const auto visibleRowsReady = [&] {
            if (layout->visibleIndexes().isEmpty()) return false;
            for (const auto &index : layout->visibleIndexes()) {
                const auto *item = layout->itemForIndex(index.toInt());
                if (!item || item->property("viewIndex").toInt() != index.toInt())
                    return false;
            }
            return true;
        };
        QTRY_VERIFY(visibleRowsReady());
        int reopened = 0;
        QStringList premature;
        QSet<GalleryDelegateItem *> observed;
        QObject observer;
        for (int step = 0; step < 12; ++step) {
            for (auto *item : panel->findChildren<GalleryDelegateItem *>()) {
                if (observed.contains(item)) continue;
                observed.insert(item);
                connect(item, &QObject::destroyed, &observer,
                        [item, &observed] { observed.remove(item); });
                connect(item, &GalleryDelegateItem::visualIdentityChangingChanged,
                        &observer, [item, layout, &reopened, &premature] {
                    if (item->visualIdentityChanging() || item->viewIndex() < 0) return;
                    ++reopened;
                    const QRectF target = ZoinGallery::PixelGrid::snapDeviceRect(
                        layout->indexGeometry(item->viewIndex()), layout->window()->devicePixelRatio());
                    if (item->geometry() != target)
                        premature.append(QString("row=%1 oldY=%2 committedY=%3")
                            .arg(item->viewIndex()).arg(item->y()).arg(target.y()));
                });
            }
            layout->setContentY(layout->contentHeight() * ((step * 5) % 13) / 13);
            QTRY_VERIFY(visibleRowsReady());
        }
        QVERIFY2(reopened > 0, "The regression must exercise recycled row identity changes");
        QVERIFY2(premature.isEmpty(), qPrintable(premature.mid(0, 8).join("; ")));
        runtime->shutdown();
    }

    void nearbyPreparationSettlesWithRetainedVectorScenes() {
        DelegateBookkeepingObserver bookkeeping;
        QCoreApplication::instance()->installEventFilter(&bookkeeping);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("retained.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><path d=\"M1 1H79V39H1Z\" fill=\"orange\"/></svg>");
        file.close();
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("nearby-vector-settling");
        QVariantList catalog;
        for (int index = 0; index < 400; ++index)
            catalog.append(catalogEntry(index, index < 100 ? path : QString()));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "settledVectorSession", "masonry"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        view.resize(640, 480);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDensity(152);
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        auto *first = layout->itemForIndex(layout->visibleIndexes().first().toInt());
        QVERIFY(first);
        if (!first->property("nativeCullingAvailable").toBool())
            QSKIP("Native vector-scene retention requires the hardware renderer");
        QTest::qWait(400);
        for (int step = 1; step <= 60; ++step) {
            layout->setContentY(layout->height() * step / 2);
            QTest::qWait(100);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!layout->retainedVectorSceneIndexes().isEmpty(), 3000);
        QTest::qWait(600);
        const auto plan = layout->viewportMaterializationPlan();
        const auto nearby = layout->indexesForVerticalRange(plan.metadataStart, plan.metadataEnd);
        const QSet<int> retained(nearby.cbegin(), nearby.cend());
        const QSet<int> vectors = layout->retainedVectorSceneIndexes();
        int ordinaryObsolete = 0;
        int allObsolete = 0;
        for (const int index : layout->_activeBrickIndexes) {
            allObsolete += !retained.contains(index);
            ordinaryObsolete += !retained.contains(index) && !vectors.contains(index);
        }
        QVERIFY2(allObsolete > 64, qPrintable(QString("Fixture: all=%1 ordinary=%2 vectors=%3")
            .arg(allObsolete).arg(ordinaryObsolete).arg(vectors.size())));
        QVERIFY(ordinaryObsolete <= 64);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->_nearbyPreparationScheduled, 1000);
        const QSet<int> retainedBefore = layout->retainedVectorSceneIndexes();
        QTest::qWait(80);
        QVERIFY(!layout->_nearbyPreparationScheduled);
        QCOMPARE(layout->retainedVectorSceneIndexes(), retainedBefore);
        QVERIFY2(bookkeeping.componentChanges == 0 && bookkeeping.vectorUseChanges == 0,
            qPrintable(QString("Private bookkeeping emitted dynamic property changes: component=%1 vector=%2")
                .arg(bookkeeping.componentChanges).arg(bookkeeping.vectorUseChanges)));
        QPointer<GalleryVectorUploadGate> retainedSurface;
        int retainedIndex = -1;
        for (auto *surface : panel->findChildren<GalleryVectorUploadGate *>()) {
            if (!surface->nativeReady()) continue;
            auto *ancestor = surface->parentItem();
            while (ancestor && !qobject_cast<GalleryDelegateItem *>(ancestor)) ancestor = ancestor->parentItem();
            auto *item = qobject_cast<GalleryDelegateItem *>(ancestor);
            if (!item || !retainedBefore.contains(item->viewIndex())) continue;
            auto *host = surface->property("host").value<QQuickItem *>();
            QVERIFY(host);
            QVERIFY(!host->property("inViewport").toBool());
            QVERIFY2(!surface->present(), "Retained offscreen vectors must keep buffers without submitting draws");
            retainedSurface = surface;
            retainedIndex = item->viewIndex();
        }
        QVERIFY2(retainedSurface, "The fixture must retain a prepared offscreen vector surface");
        const QUrl retainedSource = retainedSurface->property("source").toUrl();
        const double loadStarted = retainedSurface->property("loadStartedAt").toDouble();
        QPointer<QQuickItem> vectorContent = retainedSurface->findChild<QQuickItem *>("galleryVectorSurface");
        QVERIFY(vectorContent);
        layout->setContentY(layout->indexGeometry(retainedIndex).top());
        QTRY_VERIFY(layout->visibleIndexes().contains(retainedIndex));
        QTRY_VERIFY(retainedSurface && retainedSurface->present());
        QVERIFY(retainedSurface->nativeReady());
        QCOMPARE(retainedSurface->property("source").toUrl(), retainedSource);
        QCOMPARE(retainedSurface->property("loadStartedAt").toDouble(), loadStarted);
        QCOMPARE(retainedSurface->findChild<QQuickItem *>("galleryVectorSurface"), vectorContent.data());
        QTest::qWait(50);
        const QPointF centre = vectorContent->mapToScene(QPointF(vectorContent->width() / 2, vectorContent->height() / 2));
        const QImage frame = view.grabWindow();
        const QColor colour = frame.pixelColor(qRound(centre.x() * view.devicePixelRatio()), qRound(centre.y() * view.devicePixelRatio()));
        QVERIFY2(colour.red() > 200 && colour.green() > 70 && colour.blue() < 80, qPrintable(colour.name()));
        const auto capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!capture.isEmpty()) QVERIFY(frame.save(capture + "/retained-vector-resumed.png"));
        runtime->shutdown();
    }

    void panelHoverTracksViewportInsteadOfRecycledDelegate() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("stable-panel-hover"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("stablePanelHoverSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QObject *hoverArea = panel->findChild<QObject *>(
            QStringLiteral("galleryMiddleButtonArea"));
        QVERIFY(layout);
        QVERIFY(hoverArea);
        QVERIFY(hoverArea->property("hoverEnabled").toBool());
        QCOMPARE(hoverArea->property("acceptedButtons").toInt(),
                 int(Qt::MiddleButton));
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 80, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->contentHeight() > layout->height(), 3000);

        const QRectF firstGeometry = layout->indexGeometry(0);
        QVERIFY(firstGeometry.isValid() && !firstGeometry.isEmpty());
        const qreal pointerX = firstGeometry.center().x();
        const qreal pointerY = firstGeometry.center().y();
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(panelItem);
        const QPointF panelPoint = layout->mapToItem(
            panelItem, QPointF(pointerX, pointerY));
        QVariant hovered;
        QVERIFY(QMetaObject::invokeMethod(
            panel, "updateHoveredIndexAt", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, hovered),
            Q_ARG(QVariant, QVariant(panelPoint.x())),
            Q_ARG(QVariant, QVariant(panelPoint.y()))));
        QCOMPARE(hovered.toInt(), 0);
        QCOMPARE(panel->property("hoveredIndex").toInt(), 0);

        const QRectF targetGeometry = layout->indexGeometry(10);
        QVERIFY(targetGeometry.isValid() && !targetGeometry.isEmpty());
        QVERIFY(QMetaObject::invokeMethod(
            panel, "setPanelContentY", Qt::DirectConnection,
            Q_ARG(QVariant, QVariant(targetGeometry.y())),
            Q_ARG(QVariant, QVariant(true))));
        // onContentYChanged and the hover re-hit-test are synchronous. Check
        // that exact transition before unrelated startup placement timers can
        // restore the fixture's initial cursor at row zero.
        QVERIFY(layout->contentY() > 0);
        const QPointF viewportPoint = layout->mapFromItem(panelItem,
                                                          panelPoint);
        const int expected = layout->indexAtViewport(viewportPoint.x(),
                                                     viewportPoint.y());
        QVERIFY(expected >= 0);
        QVERIFY(expected != 0);
        QTRY_COMPARE_WITH_TIMEOUT(
            panel->property("hoveredIndex").toInt(), expected, 1000);

        QVERIFY(QMetaObject::invokeMethod(
            panel, "clearHoveredIndex", Qt::DirectConnection));
        QCOMPARE(panel->property("hoveredIndex").toInt(), -1);
    }

    void pointerDragDefersCursorAndCommitsOnlyFinalItem() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("deferred-pointer-drag"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("deferredPointerDragSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 80, 3000);
        QSignalSpy cursorSpy(panel,
                             SIGNAL(cursorRequested(QString,int,bool)));
        QVERIFY(cursorSpy.isValid());

        QVERIFY(QMetaObject::invokeMethod(
            panel, "handlePointerPress", Qt::DirectConnection,
            Q_ARG(QVariant, QVariant(0)),
            Q_ARG(QVariant, QVariant(int(Qt::LeftButton))),
            Q_ARG(QVariant, QVariant(int(Qt::NoModifier)))));
        QCOMPARE(cursorSpy.size(), 1);
        QVERIFY(cursorSpy.at(0).at(2).toBool());

        const auto dragTo = [&](int index) {
            const QRectF geometry = layout->indexGeometry(index);
            QVERIFY(geometry.isValid() && !geometry.isEmpty());
            const QPointF viewportPoint(
                geometry.center().x(),
                geometry.center().y() - layout->contentY());
            const QPointF panelPoint = layout->mapToItem(panelItem,
                                                         viewportPoint);
            QVERIFY(QMetaObject::invokeMethod(
                panel, "handlePointerDrag", Qt::DirectConnection,
                Q_ARG(QVariant, QVariant(panelPoint.x())),
                Q_ARG(QVariant, QVariant(panelPoint.y()))));
        };

        dragTo(1);
        QCOMPARE(session->currentIndex(), 1);
        QCOMPARE(cursorSpy.size(), 2);
        QVERIFY(cursorSpy.at(1).at(2).toBool());

        // Physical motion inside the same row must be a complete no-op.
        dragTo(1);
        QCOMPARE(cursorSpy.size(), 2);

        dragTo(2);
        QCOMPARE(session->currentIndex(), 2);
        QCOMPARE(cursorSpy.size(), 3);
        QVERIFY(cursorSpy.at(2).at(2).toBool());

        QVERIFY(QMetaObject::invokeMethod(
            panel, "endPointerDrag", Qt::DirectConnection));
        QCOMPARE(cursorSpy.size(), 4);
        QCOMPARE(cursorSpy.constLast().at(0).toString(),
                 session->entryIdAt(2));
        QCOMPARE(cursorSpy.constLast().at(1).toInt(), 2);
        QVERIFY(!cursorSpy.constLast().at(2).toBool());
        QVERIFY(!panel->property("cursorCommitPending").toBool());

        // The stable hover surface sits above the recycled delegates but
        // accepts no buttons. Exercise the real Qt delivery path to ensure a
        // normal click still reaches the row MouseArea underneath it.
        cursorSpy.clear();
        const QRectF clickGeometry = layout->indexGeometry(3);
        QVERIFY(clickGeometry.isValid() && !clickGeometry.isEmpty());
        const QPointF clickScenePoint = layout->mapToScene(QPointF(
            clickGeometry.center().x(),
            clickGeometry.center().y() - layout->contentY()));
        QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier,
                          clickScenePoint.toPoint());
        QTRY_COMPARE_WITH_TIMEOUT(session->currentIndex(), 3, 1000);
        QTRY_COMPARE_WITH_TIMEOUT(cursorSpy.size(), 2, 1000);
        QVERIFY(cursorSpy.at(0).at(2).toBool());
        QVERIFY(!cursorSpy.at(1).at(2).toBool());
    }

    void rightDragReleaseUsesFinalPosition_data() {
        QTest::addColumn<int>("button");
        QTest::addColumn<bool>("upward");
        QTest::addColumn<bool>("live");
        for (int button : {int(Qt::LeftButton), int(Qt::RightButton)})
            for (bool upward : {false, true})
                for (bool live : {false, true})
                    QTest::newRow(qPrintable(QString("%1-up%2-live%3").arg(button).arg(upward).arg(live)))
                        << button << upward << live;
    }

    void rightDragReleaseUsesFinalPosition() {
        QFETCH(int, button);
        QFETCH(bool, upward);
        QFETCH(bool, live);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("release-position");
        QVERIFY(session->applyExternalCatalog(plainCatalog(20), 1));
        session->setCurrentIndex(0);
        QObject *panel = createPanel(view, session, "releaseSession", "details");
        QVERIFY(panel);
        panel->setProperty("liveSelectionUpdates", live);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_COMPARE(layout->count(), 20);
        QSignalSpy transactions(panel, SIGNAL(selectionTransactionRequested(QVariant,QString,int)));
        const auto point = [&](int row) {
            const QRectF rect = layout->indexGeometry(row);
            return layout->mapToScene(QPointF(rect.center().x(), rect.center().y() - layout->contentY()));
        };
        const int first = upward ? 3 : 1;
        const int last = upward ? 1 : 3;
        QTest::mousePress(&view, Qt::MouseButton(button), Qt::NoModifier, point(first).toPoint());
        QTest::mouseMove(&view, point(2).toPoint());
        QTest::qWait(30);
        // No move event at the final row: release itself must finish the drag.
        QMouseEvent release(QEvent::MouseButtonRelease, point(last),
                            view.mapToGlobal(point(last).toPoint()), Qt::MouseButton(button),
                            Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&view, &release);
        QCOMPARE(session->currentIndex(), last);
        if (button == int(Qt::RightButton)) {
            QVERIFY(!transactions.isEmpty());
            QCOMPARE(transactions.last().at(1).toString(), session->entryIdAt(last));
        }
    }

    void svgCursorAvoidsQtCustomColorSpaceCrash() {
        QVERIFY(QGuiApplication::overrideCursor() == nullptr);
        struct CursorReset {
            ~CursorReset() { SvgCursor::setOverrideCursor(); }
        } cursorReset;

        const QList<std::tuple<QString, qreal>> cursors{
            {QStringLiteral(":/ZoinGallery/resources/ScrollMode.svg"), 0.0},
            {QStringLiteral(":/ZoinGallery/resources/ScrollModeDown.svg"),
             0.0},
            {QStringLiteral(":/ZoinGallery/resources/ScrollModeUp.svg"),
             0.0},
            {QStringLiteral(":/ZoinGallery/resources/SphereScroll.svg"),
             37.0},
        };

        for (int repeat = 0; repeat < 100; ++repeat) {
            for (const auto &[path, rotation] : cursors) {
                SvgCursor::setOverrideCursor(path, 2.0, rotation);
                const QCursor *cursor = QGuiApplication::overrideCursor();
                QVERIFY(cursor);
                QCOMPARE(cursor->shape(), Qt::BitmapCursor);

                const QImage image = cursor->pixmap().toImage();
                QVERIFY(!image.isNull());
                QVERIFY2(!image.colorSpace().isValid(),
                         "custom cursor must remain untagged so Qt 6.11.1 "
                         "uses the safe system-sRGB CoreGraphics path");

#if defined(Q_OS_MACOS)
                // This is the exact conversion in the submitted crash stack.
                // Repeating it also gives ASan/GuardMalloc a deterministic
                // regression seam for the former dangling CGColorSpaceRef.
                CGImageRef cgImage = image.toCGImage();
                QVERIFY(cgImage);
                CGImageRelease(cgImage);
#endif
            }
        }

        for (const int direction : {-1, 0, 1}) {
            SvgCursor::setScrollingModeCursor(true, direction, 2.0);
            const QCursor *cursor = QGuiApplication::overrideCursor();
            QVERIFY(cursor);
            QCOMPARE(cursor->shape(), Qt::BitmapCursor);
        }
        SvgCursor::setScrollingModeCursor(false, 0, 2.0);
        QVERIFY(QGuiApplication::overrideCursor() == nullptr);

        SvgCursor::setOverrideCursor();
        QVERIFY(QGuiApplication::overrideCursor() == nullptr);
    }

    void geometryAndNavigationAreModeOwnedAndDeterministic() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-mode-correctness"));
        QVERIFY(session);
        constexpr int entryCount = 140;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));
        session->setCurrentIndex(37);

        QObject *panel = createPanel(view, session,
                                     QStringLiteral("modesSession"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->width() > 100 &&
                                 layout->height() > 100, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), 37, 5000);

        const QList<QPair<QString, MasonryLayout::PresentationMode>> modes{
            {QStringLiteral("masonry"), MasonryLayout::Masonry},
            {QStringLiteral("columns"), MasonryLayout::Columns},
            {QStringLiteral("details"), MasonryLayout::Details},
            {QStringLiteral("grid"), MasonryLayout::Grid},
            {QStringLiteral("icons"), MasonryLayout::Icons},
        };
        for (const auto &[name, mode] : modes) {
            panel->setProperty("presentationMode", name);
            QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(), mode, 3000);
            if (mode == MasonryLayout::Columns) {
                layout->setWindowTopIndex(0);
            }
            QVERIFY(invokeEnsureCurrentVisible(panel));
            QCoreApplication::processEvents();
            QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleIndexes().isEmpty(), 3000);
            const int previewIndex =
                layout->visibleIndexes().constFirst().toInt();
            const QRectF cell = layout->indexGeometry(previewIndex);
            const QRectF preview =
                layout->indexPreviewGeometry(previewIndex);
            QVERIFY2(rectInside(cell, preview),
                     qPrintable(QStringLiteral(
                         "%1 preview %2,%3 %4x%5 outside cell %6,%7 %8x%9")
                         .arg(name)
                         .arg(preview.x()).arg(preview.y())
                         .arg(preview.width()).arg(preview.height())
                         .arg(cell.x()).arg(cell.y())
                         .arg(cell.width()).arg(cell.height())));
            QCOMPARE(layout->currentIndex(), 37);
            QTRY_VERIFY_WITH_TIMEOUT(
                indexIntersectsViewport(layout, layout->currentIndex()),
                3000);
            QVERIFY(layout->contentY() >= 0);
            QVERIFY(layout->contentY() <=
                    qMax<qreal>(0, layout->contentHeight() - layout->height())
                        + 0.51);
            const QVariantList visible = layout->visibleIndexes();
            QVERIFY(!visible.isEmpty());
            for (const QVariant &value : visible) {
                QVERIFY(value.toInt() >= 0 && value.toInt() < entryCount);
            }
        }

        // Resizing must keep the same cursor identity anchored in the newly
        // constrained viewport instead of retaining a stale pixel offset
        // from the preceding geometry strategy.
        panel->setProperty("presentationMode", QStringLiteral("grid"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Grid, 3000);
        panel->setProperty("width", 456);
        panel->setProperty("height", 238);
        QVERIFY(invokeEnsureCurrentVisible(panel));
        QCoreApplication::processEvents();
        QCOMPARE(layout->currentIndex(), 37);
        QTRY_VERIFY_WITH_TIMEOUT(indexIntersectsViewport(layout, 37), 3000);
        QVERIFY(layout->contentY() >= 0);
        QVERIFY(layout->contentY() <=
                qMax<qreal>(0, layout->contentHeight() - layout->height())
                    + 0.51);

        // Columns now owns continuous geometry across viewport-sized pages.
        // A stable-ID cursor restored outside the current page therefore has
        // geometry already, while ensure-visible moves only the viewport and
        // keeps live delegate materialization bounded.
        panel->setProperty("presentationMode", QStringLiteral("columns"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Columns, 3000);
        layout->setWindowTopIndex(0);
        session->setCurrentIndex(entryCount - 1);
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), entryCount - 1,
                                  3000);
        QVERIFY(!layout->indexGeometry(entryCount - 1).isEmpty());
        QVERIFY(invokeEnsureCurrentVisible(panel));
        QTRY_VERIFY_WITH_TIMEOUT(
            !layout->indexGeometry(entryCount - 1).isEmpty(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            indexIntersectsViewport(layout, entryCount - 1), 3000);
        // Continuous Columns reveal only the missing edge, not a whole page.
        const QRectF topColumn = layout->indexGeometry(layout->windowTopIndex());
        QVERIFY(topColumn.left() <= layout->contentY() + 0.51);
        QVERIFY(topColumn.right() > layout->contentY() - 0.51);
        session->setCurrentIndex(37);
        QVERIFY(invokeEnsureCurrentVisible(panel));
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), 37, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(indexIntersectsViewport(layout, 37), 3000);

        panel->setProperty("presentationMode", QStringLiteral("columns"));
        layout->setDensity(30);
        layout->setColumnCount(2);
        layout->setWindowTopIndex(0);
        const int columnRows = qMax(
            1, int(std::floor(layout->height() / layout->density())));
        const int columnCapacity = columnRows * layout->columnCount();
        QCOMPARE(layout->indexGeometry(0).y(),
                 layout->indexGeometry(columnRows).y());
        QVERIFY(layout->indexGeometry(columnRows).x() >
                layout->indexGeometry(0).x());

        // Columns is one column-major horizontal strip. A vertical wheel
        // gesture changes the horizontal content offset without relaying out
        // either the outgoing or incoming column. Repeat at both viewport
        // column counts because their distributed cell widths differ.
        for (const int columns : {2, 3}) {
            layout->setColumnCount(columns);
            layout->setWindowTopIndex(0);
            const int rows = qMax(
                1, int(std::floor((layout->height()
                    - layout->paddingTop() - layout->paddingBottom())
                    / layout->density())));
            const int capacity = rows * columns;
            const qreal cellWidth = (layout->width()
                    - layout->paddingLeft() - layout->paddingRight()) / columns;
            const int outgoing = rows - 1;
            const int incoming = rows;
            QVERIFY(incoming < entryCount);
            const QRectF outgoingGeometry =
                layout->indexGeometry(outgoing);
            const QRectF incomingGeometry =
                layout->indexGeometry(incoming);
            QCOMPARE(incomingGeometry.top(), layout->paddingTop());
            QCOMPARE(incomingGeometry.left(), cellWidth);

            const qreal beforeBoundary = cellWidth / 2.0;
            layout->setContentY(beforeBoundary);
            QCOMPARE(layout->indexGeometry(outgoing), outgoingGeometry);
            QCOMPARE(layout->indexGeometry(incoming), incomingGeometry);
            QVERIFY(indexIntersectsViewport(layout, outgoing));
            QVERIFY(indexIntersectsViewport(layout, incoming));
            QCOMPARE(layout->windowTopIndex(), 0);

            const qreal afterBoundary = cellWidth + cellWidth / 2.0;
            layout->setContentY(afterBoundary);
            QCOMPARE(layout->indexGeometry(outgoing), outgoingGeometry);
            QCOMPARE(layout->indexGeometry(incoming), incomingGeometry);
            QCOMPARE((incomingGeometry.left() - afterBoundary)
                         - (incomingGeometry.left() - beforeBoundary),
                     beforeBoundary - afterBoundary);
            QCOMPARE(layout->windowTopIndex(), rows);
        }

        layout->setColumnCount(2);
        layout->setWindowTopIndex(0);

        QVariantMap navigation = layout->navigationTarget(
            0, MasonryLayout::NavigateLeft);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 0);
        navigation = layout->navigationTarget(
            qMin(5, columnRows - 1), MasonryLayout::NavigateLeft);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 0);
        navigation = layout->navigationTarget(
            1, MasonryLayout::NavigateRight);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 1 + columnRows);
        navigation = layout->navigationTarget(
            columnRows - 1, MasonryLayout::NavigateDown);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 columnRows);
        QCOMPARE(navigation.value(QStringLiteral("windowTopIndex")).toInt(),
                 0);
        navigation = layout->navigationTarget(
            columnRows, MasonryLayout::NavigateUp);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 columnRows - 1);
        QCOMPARE(navigation.value(QStringLiteral("windowTopIndex")).toInt(),
                 0);
        navigation = layout->navigationTarget(
            columnCapacity - 1, MasonryLayout::NavigateRight);
        QCOMPARE(navigation.value(QStringLiteral("windowTopIndex")).toInt(),
                 0);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 qMin(entryCount - 1,
                      columnCapacity - 1 + columnRows));
        const int maximumTop = layout->windowTopIndexForIndex(entryCount - 1);
        QCOMPARE(layout->windowTopIndexForIndex(entryCount - 1),
                 maximumTop);
        layout->setWindowTopIndex(maximumTop);
        QCOMPARE(layout->windowTopIndexForIndex(0), 0);
        navigation = layout->navigationTarget(
            entryCount - 1, MasonryLayout::NavigateRight);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 entryCount - 1);
        QCOMPARE(navigation.value(QStringLiteral("windowTopIndex")).toInt(),
                 maximumTop);
        navigation = layout->navigationTarget(
            entryCount - 1, MasonryLayout::NavigateDown);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 entryCount - 1);

        panel->setProperty("presentationMode", QStringLiteral("details"));
        layout->setDensity(30);
        const int detailPage = qMax(
            1, int(std::floor(layout->height() / layout->density())));
        navigation = layout->navigationTarget(
            detailPage + 2, MasonryLayout::NavigateLeft);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 2);
        navigation = layout->navigationTarget(
            detailPage + 2, MasonryLayout::NavigateDown);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 detailPage + 3);
        navigation = layout->navigationTarget(
            detailPage + 2, MasonryLayout::NavigateUp, true);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 2);

        panel->setProperty("presentationMode", QStringLiteral("grid"));
        layout->setDensity(120);
        const int gridColumns = qMax(
            1, int(std::floor(layout->width() / layout->density())));
        const int gridRows = qMax(
            1, int(std::floor(layout->height() / layout->density())));
        const int gridPage = gridColumns * gridRows;
        navigation = layout->navigationTarget(
            gridColumns + 2, MasonryLayout::NavigateUp);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 2);
        navigation = layout->navigationTarget(
            gridColumns + 2, MasonryLayout::NavigateDown);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 gridColumns * 2 + 2);
        navigation = layout->navigationTarget(
            2, MasonryLayout::NavigateDown, true);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 qMin(entryCount - 1, 2 + gridPage));

        panel->setProperty("presentationMode", QStringLiteral("icons"));
        layout->setDensity(128);
        const int iconColumns = qMax(
            1, int(std::floor(layout->width() / layout->density())));
        navigation = layout->navigationTarget(
            iconColumns + 1, MasonryLayout::NavigateUp);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 1);
        navigation = layout->navigationTarget(
            entryCount - 1, MasonryLayout::NavigateRight);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(),
                 entryCount - 1);

        panel->setProperty("presentationMode", QStringLiteral("masonry"));
        navigation = layout->navigationTarget(
            12, MasonryLayout::NavigateLeft);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 11);
        navigation = layout->navigationTarget(
            12, MasonryLayout::NavigateRight);
        QCOMPARE(navigation.value(QStringLiteral("targetIndex")).toInt(), 13);
    }

    void groupedOverflowAndDisabling_data() {
        QTest::addColumn<bool>("disableGroups");
        QTest::newRow("grouped-overflow") << false;
        QTest::newRow("disable-groups") << true;
    }

    void groupedOverflowAndDisabling() {
        QFETCH(bool, disableGroups);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("grouped-scroll-transition");
        QVERIFY(session->applyExternalCatalog(plainCatalog(6), 1));
        QObject *panel = createPanel(view, session, "groupedScrollSession", "masonry");
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *scrollBar = panel->findChild<QQuickItem *>("galleryPanelScrollBar");
        QVERIFY(layout && scrollBar);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QVariantList groups;
        for (int i = 0; i < 6; ++i)
            groups.append(QVariantMap{{"key", QString::number(i)}, {"title", "Group"},
                                      {"startIndex", i}, {"count", 1}});
        QVERIFY(panel->setProperty("groupDescriptors", groups));
        QTRY_VERIFY(layout->contentHeight() > layout->height());
        QTRY_VERIFY(!layout->visibleGroupHeaders().isEmpty());
        auto *layer = panel->findChild<QQuickItem *>("galleryGroupHeaderLayer");
        QVERIFY(layer);
        // Separators share the layer and the header's object name prefix.
        const auto isHeader = [](QQuickItem *item) {
            return item->isVisible() && item->property("groupKey").isValid();
        };
        auto headerCount = [&]() {
            int count = 0;
            for (auto *item : layer->childItems())
                if (isHeader(item)) ++count;
            return count;
        };
        QTRY_VERIFY(headerCount() > 0);
        if (disableGroups) {
            QVERIFY(panel->setProperty("groupDescriptors", QVariantList{}));
            QTRY_VERIFY(layout->visibleGroupHeaders().isEmpty());
            QTRY_COMPARE(headerCount(), 0);
        } else {
            QTRY_VERIFY(layout->needScroll());
            QTRY_VERIFY(scrollBar->isVisible());
            view.show();
            QVERIFY(QTest::qWaitForWindowExposed(&view));
            QTest::qWait(100);
            const qreal barStart = scrollBar->mapToScene(QPointF()).x();
            for (auto *header : layer->childItems()) {
                if (!isHeader(header)) continue;
                auto *count = header->findChild<QQuickItem *>(header->objectName() + "-count");
                QVERIFY(count);
                QVERIFY(count->mapToScene(QPointF(count->width(), 0)).x() <= barStart - 7.9);
                auto *separator = findVisualItem(qobject_cast<QQuickItem *>(panel), header->objectName() + "-separator");
                QVERIFY(separator);
                QVERIFY(separator->mapToScene(QPointF(separator->width(), 0)).x() <= barStart - 3.9);
                const QPointF origin = count->mapToScene(QPointF());
                const qreal dpr = view.devicePixelRatio();
                QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.01);
                QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.01);
                QCOMPARE(count->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
                QCOMPARE(count->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
            }
            if (qEnvironmentVariableIsSet("F4_GROUP_GUTTER_CAPTURE"))
                QVERIFY(view.grabWindow().save(qEnvironmentVariable("F4_GROUP_GUTTER_CAPTURE")));
            auto *header = findVisualItem(qobject_cast<QQuickItem *>(panel), "galleryGroupHeader-gallery-0");
            QVERIFY(header);
            const QPoint excluded = QPointF(barStart - 2,
                header->mapToScene(QPointF(0, header->height() / 2)).y()).toPoint();
            QTest::mouseMove(&view, excluded);
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, excluded);
            QVERIFY2(!layout->isGroupCollapsed("0"), "Header accepted a click in its scrollbar clearance");
            auto *hover = findVisualItem(qobject_cast<QQuickItem *>(panel), header->objectName() + "-hover");
            QVERIFY(hover);
            QVERIFY(!hover->isVisible());
            QVERIFY(hover->mapToScene(QPointF(hover->width(), 0)).x() <= barStart - 3.9);
            const QPoint inside = header->mapToScene(QPointF(20, header->height() / 2)).toPoint();
            QTest::mouseMove(&view, inside);
            QTRY_VERIFY(hover->isVisible());
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, inside);
            QTRY_VERIFY(layout->isGroupCollapsed("0"));
        }
        runtime->shutdown();
    }

    void nativeViewportIntersectionMatchesCursorRules_data() {
        QTest::addColumn<QString>("mode");
        for (const QString &mode : {"details", "columns", "grid", "icons", "masonry"})
            QTest::newRow(qPrintable(mode)) << mode;
    }

    void nativeViewportIntersectionMatchesCursorRules() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("native-viewport-intersection");
        QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
        auto *panel = createPanel(view, session, "nativeIntersectionSession", mode);
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(layout->indexGeometry(100).isValid());
        QTest::qWait(100);
        QVERIFY(!layout->indexIntersectsViewport(-1));
        QVERIFY(!layout->indexIntersectsViewport(200));
        const bool horizontal = mode == "columns";
        const QRectF target = layout->indexGeometry(100);
        const qreal leading = horizontal ? target.left() : target.top();
        const qreal trailing = horizontal ? target.right() : target.bottom();
        const qreal extent = horizontal ? layout->columnCount() * target.width() : layout->height();
        for (const qreal offset : {leading - extent, leading - extent + .01,
                                   leading, trailing - .01, trailing}) {
            layout->setContentY(offset);
            for (int index = 0; index < 200; ++index)
                QCOMPARE(layout->indexIntersectsViewport(index),
                         indexHasPaintedAreaInViewport(layout, index));
            const bool expected = offset > leading - extent && offset < trailing;
            QCOMPARE(layout->indexIntersectsViewport(100), expected);
            QVariant result;
            QVERIFY(QMetaObject::invokeMethod(panel, "indexIntersectsViewport",
                Q_RETURN_ARG(QVariant, result), Q_ARG(QVariant, 100)));
            QCOMPARE(result.toBool(), expected);
        }
        const qreal oldHeight = layout->height();
        layout->setHeight(0);
        QVERIFY(!layout->indexIntersectsViewport(100));
        layout->setHeight(oldHeight);
        runtime->shutdown();
    }

    void scrollingNotifiesOnlyExistingGroupHeaders_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("groupSource");
        for (const QString &mode : {"details", "columns", "grid", "icons", "masonry"}) {
            for (const QString &source : {"none", "ranges", "descriptors"}) {
                QTest::newRow(qPrintable(mode + "-" + source)) << mode << source;
            }
        }
    }

    void scrollingNotifiesOnlyExistingGroupHeaders() {
        QFETCH(QString, mode);
        QFETCH(QString, groupSource);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("scroll-header-notifications");
        QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
        auto *panel = createPanel(view, session, "scrollHeaderSession", mode);
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        const QVariantList groups{
            QVariantMap{{"key", "alpha"}, {"title", "Alpha"},
                        {"startIndex", 0}, {"count", 100}},
            QVariantMap{{"key", "beta"}, {"title", "Beta"},
                        {"startIndex", 100}, {"count", 100}},
        };
        if (groupSource != "none") {
            QVERIFY(panel->setProperty(groupSource == "ranges" ? "groupRanges"
                                                                : "groupDescriptors", groups));
            QTRY_VERIFY(groupSource == "ranges"
                ? !layout->groupHeaderGeometries().isEmpty()
                : !layout->visibleGroupHeaders().isEmpty());
        }
        QTest::qWait(100);
        layout->setContentY(0);
        QSignalSpy headers(layout, &MasonryLayout::groupHeaderGeometriesChanged);
        QSignalSpy content(layout, &MasonryLayout::contentYChanged);
        for (int step = 1; step <= 8; ++step) layout->setContentY(step);
        QCOMPARE(content.size(), 8);
        QCOMPARE(headers.size(), groupSource == "none" ? 0 : 8);
        if (groupSource != "none") {
            headers.clear();
            QVERIFY(panel->setProperty(groupSource == "ranges" ? "groupRanges"
                                                                : "groupDescriptors", QVariantList{}));
            QTRY_VERIFY(groupSource == "ranges"
                ? layout->groupHeaderGeometries().isEmpty()
                : layout->visibleGroupHeaders().isEmpty());
            QVERIFY(!headers.isEmpty()); // Removing groups must clear existing QML delegates.
            QTest::qWait(100);
            headers.clear();
            layout->setContentY(layout->contentY() + 1);
            QCOMPARE(headers.size(), 0);
        }
        runtime->shutdown();
    }

    void groupedLayoutsRenderHeadersAndSkipCollapsedRows() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("grouped-layouts"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(9), 1,
                                              {{"currentPath", "/grouped"}}));
        session->setCurrentIndex(2);

        QObject *panel = createPanel(
            view, session, QStringLiteral("groupedLayoutsSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QObject *iconResolver = panel->property("iconResolver")
                                    .value<QObject *>();
        QVERIFY(iconResolver);
        iconResolver->setProperty(
            "compactPrefix", QStringLiteral("qrc:/test/lucide"));

        const QVariantList descriptors{
            QVariantMap{{QStringLiteral("key"), QStringLiteral("alpha")},
                        {QStringLiteral("title"), QStringLiteral("Alpha")},
                        {QStringLiteral("startIndex"), 1},
                        {QStringLiteral("count"), 3}},
            QVariantMap{{QStringLiteral("key"), QStringLiteral("beta")},
                        {QStringLiteral("title"), QStringLiteral("Beta")},
                        {QStringLiteral("startIndex"), 4},
                        {QStringLiteral("count"), 5}},
        };
        QVERIFY(panel->setProperty("groupDescriptors", descriptors));
        QVERIFY(panel->setProperty(
            "groupStateKey", QStringLiteral("side=0|path=/grouped|mode=Name")));
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QTRY_COMPARE_WITH_TIMEOUT(layout->groupForIndex(2), 0, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleGroupHeaders().isEmpty(),
                                 3000);
        const QRectF leadingGeometry = layout->indexGeometry(0);
        const QRectF firstGroupGeometry = layout->indexGeometry(1);
        QVERIFY(leadingGeometry.isValid() && !leadingGeometry.isEmpty());
        QVERIFY(firstGroupGeometry.isValid() && !firstGroupGeometry.isEmpty());
        qreal firstHeaderHeight = 0;
        for (const QVariant &value : layout->visibleGroupHeaders()) {
            const QVariantMap header = value.toMap();
            if (header.value(QStringLiteral("key")).toString()
                == QStringLiteral("alpha")) {
                firstHeaderHeight = header.value(
                    QStringLiteral("height")).toReal();
                break;
            }
        }
        QVERIFY(firstHeaderHeight > 0);
        QVERIFY2(firstGroupGeometry.top()
                     >= leadingGeometry.bottom() + firstHeaderHeight - 0.01,
                 qPrintable(QStringLiteral(
                     "leadingTop=%1 leadingBottom=%2 firstGroupTop=%3 "
                     "header=%4")
                     .arg(leadingGeometry.top(), 0, 'f', 2)
                     .arg(leadingGeometry.bottom(), 0, 'f', 2)
                     .arg(firstGroupGeometry.top(), 0, 'f', 2)
                     .arg(firstHeaderHeight)));
        const qreal dpr = view.devicePixelRatio();
        const auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(panelItem);
        for (const QString &key : {QStringLiteral("alpha"),
                                    QStringLiteral("beta")}) {
            auto *header = findVisualItem(
                qobject_cast<QQuickItem *>(panel),
                QStringLiteral("galleryGroupHeader-gallery-%1").arg(key));
            QVERIFY(header);
            auto *toggleIcon = findVisualItem(
                qobject_cast<QQuickItem *>(panel),
                header->objectName() + QStringLiteral("-chevron"));
            QVERIFY(toggleIcon);
            QVERIFY2(toggleIcon->property("source").isValid(),
                     "group toggle must use an image, not a text glyph");
            auto *separator = findVisualItem(
                qobject_cast<QQuickItem *>(panel),
                header->objectName() + QStringLiteral("-separator"));
            QVERIFY(separator);
            auto *title = findVisualItem(
                qobject_cast<QQuickItem *>(panel),
                header->objectName() + QStringLiteral("-title"));
            QVERIFY(title);
            QVERIFY2(title->x() < toggleIcon->x(),
                     "group title must precede the expand/collapse icon");
            QVERIFY2(qAbs(toggleIcon->x() - title->x() - title->width()
                          - qRound(6 * dpr) / dpr) < 0.01,
                     "group chevron must follow the text, not the panel edge");
            const QPointF separatorInHeader = separator->mapToItem(header, QPointF());
            QVERIFY2(separatorInHeader.y() >= 7.5,
                     "group separator needs space above it");
            const auto *layoutItem = qobject_cast<QQuickItem *>(layout);
            QVERIFY(layoutItem);
            const QPointF panelOrigin = panelItem->mapToItem(
                view.contentItem(), QPointF());
            const QPointF separatorOrigin = separator->mapToItem(
                view.contentItem(), QPointF());
            QVERIFY2(qAbs(separatorOrigin.x() - panelOrigin.x()) < 0.01,
                     "group separator must start at the panel edge");
            const qreal scrollInset = panel->property("groupHeaderRightInset").toReal();
            const qreal lineEnd = panelOrigin.x() + panelItem->width()
                - (scrollInset > 0 ? scrollInset + 4 : 0);
            QVERIFY2(qAbs(separatorOrigin.x() + separator->width()
                         - qRound(lineEnd * dpr) / dpr) < 0.01,
                     "group separator must stop before the scrollbar, or at the panel edge without one");
            for (const QString &leafSuffix : {QStringLiteral("-chevron"),
                                               QStringLiteral("-title"),
                                               QStringLiteral("-count")}) {
                auto *leaf = findVisualItem(
                    qobject_cast<QQuickItem *>(panel),
                    header->objectName() + leafSuffix);
                QVERIFY(leaf);
                const QPointF origin = leaf->mapToItem(
                    view.contentItem(), QPointF());
                QVERIFY2(qAbs(origin.x() * dpr
                              - qRound(origin.x() * dpr)) < 0.01,
                         qPrintable(QStringLiteral("%1 x=%2")
                             .arg(leaf->objectName())
                             .arg(origin.x() * dpr, 0, 'f', 6)));
                QVERIFY2(qAbs(origin.y() * dpr
                              - qRound(origin.y() * dpr)) < 0.01,
                         qPrintable(QStringLiteral("%1 y=%2")
                             .arg(leaf->objectName())
                             .arg(origin.y() * dpr, 0, 'f', 6)));
                QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0))
                             - origin, QPointF(1, 0));
                QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1))
                             - origin, QPointF(0, 1));
            }
        }
        const QImage groupHeaderCapture = view.grabWindow();
        QVERIFY(!groupHeaderCapture.isNull());
        if (qEnvironmentVariableIsSet("F4_GROUP_HEADER_CAPTURE"))
            QVERIFY(groupHeaderCapture.save(qEnvironmentVariable("F4_GROUP_HEADER_CAPTURE")));
        const QStringList modes{
            QStringLiteral("masonry"), QStringLiteral("details"),
            QStringLiteral("grid"), QStringLiteral("icons"),
            QStringLiteral("columns"),
        };
        for (const QString &mode : modes) {
            panel->setProperty("presentationMode", mode);
            QTRY_COMPARE_WITH_TIMEOUT(
                layout->presentationMode(),
                mode == QStringLiteral("masonry") ? MasonryLayout::Masonry
                : mode == QStringLiteral("details") ? MasonryLayout::Details
                : mode == QStringLiteral("grid") ? MasonryLayout::Grid
                : mode == QStringLiteral("icons") ? MasonryLayout::Icons
                : MasonryLayout::Columns,
                3000);
            QTRY_VERIFY_WITH_TIMEOUT(
                layout->groupForIndex(5) == 1
                    && !layout->visibleGroupHeaders().isEmpty(), 3000);

            const QRectF beforeCollapse = layout->indexGeometry(1);
            const qreal contentBefore = layout->contentHeight();
            QVERIFY(beforeCollapse.isValid() && !beforeCollapse.isEmpty());
            QVERIFY(layout->setGroupCollapsed(QStringLiteral("alpha"), true));
            QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(1).isEmpty(),
                                     3000);
            QVERIFY(layout->indexGeometry(4).isValid());
            if (mode == QStringLiteral("columns")) {
                QVERIFY(layout->contentHeight() <= contentBefore);
            } else {
                QVERIFY(layout->contentHeight() < contentBefore);
            }
            QCOMPARE(layout->nearestVisibleIndex(1, true), 4);

            const auto navigation = layout->navigationTarget(
                0, mode == QStringLiteral("columns")
                       ? MasonryLayout::NavigateRight
                       : MasonryLayout::NavigateDown);
            const int navigationTarget = navigation.value(
                QStringLiteral("targetIndex")).toInt();
            QVERIFY(navigationTarget >= 4 && navigationTarget < 9);
            QVERIFY(!layout->indexGeometry(navigationTarget).isEmpty());

            QVERIFY(layout->setGroupCollapsed(QStringLiteral("alpha"), false));
            QTRY_VERIFY_WITH_TIMEOUT(!layout->indexGeometry(1).isEmpty(),
                                     3000);
            QCOMPARE(layout->nearestVisibleIndex(1, true), 2);
        }

        panel->setProperty("presentationMode", QStringLiteral("details"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Details, 3000);
        session->setCurrentIndex(2);
        QVariant moved;
        QVERIFY(QMetaObject::invokeMethod(
            panel, "toggleGalleryGroup", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, moved),
            Q_ARG(QVariant, QVariant(QStringLiteral("alpha")))));
        QVERIFY(moved.toBool());
        QTRY_COMPARE_WITH_TIMEOUT(session->currentIndex(), 4, 3000);
        QVERIFY(layout->isGroupCollapsed(QStringLiteral("alpha")));
        QVERIFY(layout->indexGeometry(2).isEmpty());
        QCOMPARE(session->collapsedGroupKeys(
                     QStringLiteral("side=0|path=/grouped|mode=Name")),
                 QStringList{QStringLiteral("alpha")});

        layout->setGroupStateKey(QStringLiteral("side=0|path=/other|mode=Name"));
        layout->setGroupStateKey(
            QStringLiteral("side=0|path=/grouped|mode=Name"));
        QVERIFY(layout->isGroupCollapsed(QStringLiteral("alpha")));

        QVERIFY(layout->setGroupCollapsed(QStringLiteral("alpha"), false));
        QTRY_VERIFY_WITH_TIMEOUT(!layout->indexGeometry(2).isEmpty(), 3000);
        QVERIFY(session->collapsedGroupKeys(
            QStringLiteral("side=0|path=/grouped|mode=Name")).isEmpty());
    }

    void groupedMasonryKeyboardNavigationSkipsSectionHeaders() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("grouped-masonry-keyboard-navigation"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(9), 1,
                                              {{"currentPath", "/grouped"}}));

        const QVariantList descriptors{
            QVariantMap{{QStringLiteral("key"), QStringLiteral("alpha")},
                        {QStringLiteral("title"), QStringLiteral("Alpha")},
                        {QStringLiteral("startIndex"), 1},
                        {QStringLiteral("count"), 3}},
            QVariantMap{{QStringLiteral("key"), QStringLiteral("beta")},
                        {QStringLiteral("title"), QStringLiteral("Beta")},
                        {QStringLiteral("startIndex"), 4},
                        {QStringLiteral("count"), 5}},
        };
        session->setCurrentIndex(3);

        QObject *panel = createPanel(
            view, session, QStringLiteral("groupedMasonryKeyboardSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QVERIFY(panel->setProperty("groupDescriptors", descriptors));
        QVERIFY(panel->setProperty(
            "groupStateKey", QStringLiteral(
                "side=0|path=/grouped|mode=Name")));
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), 3, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->groupForIndex(3), 0, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleGroupHeaders().isEmpty(),
                                 3000);

        const QRectF current = layout->indexGeometry(3);
        QVERIFY(current.isValid() && !current.isEmpty());
        QCOMPARE(layout->indexAt(current.center().x(), current.bottom() + 2),
                 -1);

        QVariant navigationResult;
        QVERIFY(QMetaObject::invokeMethod(
            panel, "navigationTargetForKey", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, navigationResult),
            Q_ARG(QVariant, QVariant(Qt::Key_Down)),
            Q_ARG(QVariant, QVariant(false))));
        const int firstDown = navigationResult.toInt();
        const QRectF firstDownGeometry = layout->indexGeometry(firstDown);
        QVERIFY2(layout->groupForIndex(firstDown) == 1,
                 qPrintable(QStringLiteral(
                     "Down crossed header to source index %1 in group %2")
                     .arg(firstDown)
                     .arg(layout->groupForIndex(firstDown))));
        QVERIFY(firstDownGeometry.left() <= current.center().x()
                && firstDownGeometry.right() >= current.center().x());

        session->setCurrentIndex(4);
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), 4, 3000);
        const QRectF upwardCurrent = layout->indexGeometry(4);
        navigationResult.clear();
        QVERIFY(QMetaObject::invokeMethod(
            panel, "navigationTargetForKey", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, navigationResult),
            Q_ARG(QVariant, QVariant(Qt::Key_Up)),
            Q_ARG(QVariant, QVariant(false))));
        const int firstUp = navigationResult.toInt();
        QVERIFY2(layout->groupForIndex(firstUp) == 0,
                 qPrintable(QStringLiteral(
                     "Up crossed header to source index %1 in group %2")
                     .arg(firstUp)
                     .arg(layout->groupForIndex(firstUp))));
        const QRectF firstUpGeometry = layout->indexGeometry(firstUp);
        QVERIFY(firstUpGeometry.left() <= upwardCurrent.center().x()
                && firstUpGeometry.right() >= upwardCurrent.center().x());

        // The item before the last alpha source row is intentionally not the
        // last source index. When the preserved X lands in the section header,
        // Down must enter beta at that X instead of walking alpha source order.
        session->setCurrentIndex(2);
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), 2, 3000);
        const QRectF boundaryCurrent = layout->indexGeometry(2);
        QVERIFY(boundaryCurrent.isValid() && !boundaryCurrent.isEmpty());
        QCOMPARE(layout->indexAt(boundaryCurrent.center().x(),
                                 boundaryCurrent.bottom() + 2), -1);
        navigationResult.clear();
        QVERIFY(QMetaObject::invokeMethod(
            panel, "navigationTargetForKey", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, navigationResult),
            Q_ARG(QVariant, QVariant(Qt::Key_Down)),
            Q_ARG(QVariant, QVariant(false))));
        const int boundaryDown = navigationResult.toInt();
        QVERIFY2(layout->groupForIndex(boundaryDown) == 1,
                 qPrintable(QStringLiteral(
                     "Down crossed header to source index %1 in group %2")
                     .arg(boundaryDown)
                     .arg(layout->groupForIndex(boundaryDown))));
    }

    void groupedItemsRemainMouseInteractive() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("grouped-mouse-interaction"));
        QVERIFY(session);

        QVariantList catalog = plainCatalog(9);
        QVariantMap parent = catalog.at(0).toMap();
        parent[QStringLiteral("name")] = QStringLiteral("..");
        parent[QStringLiteral("isDir")] = true;
        parent[QStringLiteral("isImage")] = false;
        catalog[0] = parent;
        QVERIFY(session->applyExternalCatalog(
            catalog, 1, {{QStringLiteral("currentPath"),
                          QStringLiteral("/grouped-mouse")}}));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("groupedMouseSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        // Hit testing below uses final layout coordinates, so keep this
        // fixture still while group descriptors replace the initial layout.
        QVERIFY(panel->setProperty("animateLayoutChanges", false));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem);
        QVERIFY(layout);

        const QVariantList descriptors{
            QVariantMap{{QStringLiteral("key"), QStringLiteral("alpha")},
                        {QStringLiteral("title"), QStringLiteral("Alpha")},
                        {QStringLiteral("startIndex"), 1},
                        {QStringLiteral("count"), 3}},
            QVariantMap{{QStringLiteral("key"), QStringLiteral("beta")},
                        {QStringLiteral("title"), QStringLiteral("Beta")},
                        {QStringLiteral("startIndex"), 4},
                        {QStringLiteral("count"), 5}},
        };
        QVERIFY(panel->setProperty("groupDescriptors", descriptors));
        QVERIFY(panel->setProperty(
            "groupStateKey", QStringLiteral(
                "side=0|path=/grouped-mouse|mode=Name")));
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 9, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->groupForIndex(1) == 0
                                     && layout->groupForIndex(5) == 1,
                                 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleGroupHeaders().isEmpty(),
                                 3000);

        const auto scenePointForIndex = [&](int index, QPointF *scenePoint) {
            const QRectF geometry = layout->indexGeometry(index);
            if (!geometry.isValid() || geometry.isEmpty())
                return false;
            *scenePoint = layout->mapToScene(QPointF(
                geometry.center().x(),
                geometry.center().y() - layout->contentY()));
            return true;
        };
        const auto verifyMouseTarget = [&](int index) {
            const QRectF geometry = layout->indexGeometry(index);
            QVERIFY(geometry.isValid() && !geometry.isEmpty());
            const qreal targetContentY = qBound<qreal>(
                0, geometry.center().y() - layout->height() / 2,
                qMax<qreal>(0, layout->contentHeight() - layout->height()));
            layout->setContentY(targetContentY);
            QTRY_VERIFY_WITH_TIMEOUT(
                layout->contentY() == targetContentY, 1000);
            QPointF scenePoint;
            QVERIFY(scenePointForIndex(index, &scenePoint));
            const QPoint point = scenePoint.toPoint();
            QTest::mouseMove(&view, QPoint(1, 1));
            QTest::mouseMove(&view, point);
            QTRY_COMPARE_WITH_TIMEOUT(
                panel->property("hoveredIndex").toInt(), index, 1000);
            QTest::mouseClick(&view, Qt::LeftButton, Qt::NoModifier, point);
            QTRY_COMPARE_WITH_TIMEOUT(session->currentIndex(), index, 1000);
        };

        verifyMouseTarget(0);
        verifyMouseTarget(1);
        verifyMouseTarget(5);
    }

    void keyboardRevealKeepsCompactLeadingEdgesAligned() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("keyboard-leading-edge-alignment"));
        QVERIFY(session);
        constexpr int entryCount = 240;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("keyboardAlignmentSession"),
            QStringLiteral("columns"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem && layout);

        // At 1.75 DPR the resulting 631.5 logical-pixel canvas is 1105.125
        // physical pixels wide. Its integral 1105-pixel span leaves exactly
        // one physical remainder pixel for both two and three columns.
        panelItem->setWidth(643.5);
        panelItem->setHeight(360);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Columns, 3000);
        constexpr qreal testDpr = 1.75;
        layout->setDevicePixelRatio(testDpr);

        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());

        const auto delegateForIndex = [&](int index) -> QQuickItem * {
            const QString objectName =
                QStringLiteral("gallerySelectionSurface-%1").arg(index);
            const auto surfaces = panelItem->findChildren<QQuickItem *>(
                objectName, Qt::FindChildrenRecursively);
            for (QQuickItem *surface : surfaces) {
                QQuickItem *const delegate = surface
                    ? surface->parentItem() : nullptr;
                if (delegate && delegate->isVisible()) {
                    return delegate;
                }
            }
            return nullptr;
        };
        const auto sendKey = [&](Qt::Key key) {
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &press);
            QVERIFY(press.isAccepted());
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &release);
            QVERIFY(release.isAccepted());
            QCoreApplication::processEvents();
        };

        // The viewport width is intentionally not divisible by either two or
        // three, and the fractional DPR makes logical-pixel rounding
        // insufficient. Every delegate and every scroll step must share one
        // exact physical-pixel stride.
        for (const int columns : {2, 3}) {
            panel->setProperty("presentationMode", QStringLiteral("columns"));
            layout->setDensity(30);
            layout->setColumnCount(columns);
            layout->setWindowTopIndex(0);
            layout->setContentY(0);
            session->setCurrentIndex(0);
            QCoreApplication::processEvents();
            QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                      MasonryLayout::Columns, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(layout->contentY() < 0.01, 3000);

            const int rows = qMax(
                1, int(std::floor((layout->height()
                    - layout->paddingTop() - layout->paddingBottom())
                    / layout->density())));
            QVERIFY(rows > 1);
            const qreal stride = layout->columnStride();
            QVERIFY(stride > 0);
            QVERIFY(qAbs(stride * testDpr
                         - qRound(stride * testDpr)) < 0.0001);
            for (int column = 0; column < columns; ++column) {
                QQuickItem *columnDelegate = nullptr;
                QTRY_VERIFY_WITH_TIMEOUT(
                    (columnDelegate = delegateForIndex(column * rows))
                        != nullptr,
                    3000);
                QVERIFY(qAbs(columnDelegate->x() - column * stride)
                        < 0.0001);
                QVERIFY(qAbs(columnDelegate->width() - stride) < 0.0001);
            }
            QQuickItem *first = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (first = delegateForIndex(0)) != nullptr, 3000);
            const qreal firstColumnX = first->x() - layout->contentY();

            // Move into the first column which was not initially visible.
            // The new leftmost column is index rows after the viewport moves
            // by one column.
            for (int step = 0; step < columns; ++step)
                sendKey(Qt::Key_Right);
            QCOMPARE(session->currentIndex(), columns * rows);
            QQuickItem *newLeft = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (newLeft = delegateForIndex(rows)) != nullptr, 3000);
            QVERIFY(qAbs(newLeft->width() - stride) < 0.0001);
            QVERIFY2(
                qAbs(newLeft->x() - layout->contentY() - firstColumnX)
                    < 0.01,
                qPrintable(QStringLiteral(
                    "%1 columns: left edge drifted: first=%2 new=%3 "
                    "contentY=%4")
                    .arg(columns)
                    .arg(firstColumnX)
                    .arg(newLeft->x() - layout->contentY())
                    .arg(layout->contentY())));

            // The reverse keyboard reveal must return to the same origin.
            for (int step = 0; step < columns; ++step)
                sendKey(Qt::Key_Left);
            QVERIFY(qAbs(layout->contentY()) < 0.01);
            QQuickItem *returnedFirst = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (returnedFirst = delegateForIndex(0)) != nullptr, 3000);
            QVERIFY(qAbs(returnedFirst->x() - layout->contentY()
                         - firstColumnX) < 0.01);

            // The terminal clamp must stay on the same column lattice too.
            // contentHeight used to omit the viewport's trailing remainder,
            // making the last screen stop one physical pixel before the exact
            // stride and shifting every visible delegate to the right.
            const qreal physicalCanvas = std::floor(
                (layout->width() - layout->paddingLeft()
                 - layout->paddingRight()) * testDpr + 0.000001);
            const qreal physicalRemainder = physicalCanvas
                - columns * stride * testDpr;
            QVERIFY(physicalRemainder > 0.5);
            const int totalColumns = (entryCount + rows - 1) / rows;
            const int terminalLeftColumn = qMax(0, totalColumns - columns);
            const int terminalLeftIndex = terminalLeftColumn * rows;

            sendKey(Qt::Key_End);
            QCOMPARE(session->currentIndex(), entryCount - 1);
            QQuickItem *terminalLeft = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (terminalLeft = delegateForIndex(terminalLeftIndex)) != nullptr,
                3000);
            QVERIFY2(qAbs(layout->contentY()
                          - terminalLeftColumn * stride) < 0.0001,
                     qPrintable(QStringLiteral(
                         "%1 columns: terminal offset left the lattice: "
                         "contentY=%2 expected=%3 remainderPhysical=%4")
                         .arg(columns)
                         .arg(layout->contentY())
                         .arg(terminalLeftColumn * stride)
                         .arg(physicalRemainder)));
            QVERIFY2(qAbs(terminalLeft->x() - layout->contentY()
                          - firstColumnX) < 0.0001,
                     qPrintable(QStringLiteral(
                         "%1 columns: terminal left edge drifted: first=%2 "
                         "terminal=%3")
                         .arg(columns)
                         .arg(firstColumnX)
                         .arg(terminalLeft->x() - layout->contentY())));

            sendKey(Qt::Key_Home);
            QCOMPARE(session->currentIndex(), 0);
            QVERIFY(qAbs(layout->contentY()) < 0.0001);
        }

        // Details keeps its native fractional row extent. Keyboard reveal
        // must move by complete row pitches so the new top row has exactly
        // the same screen Y as row zero at the top of the list.
        view.hide();
        QQuickView detailsView;
        auto *detailsRuntime = ZoinGallery::GalleryRuntime::install(
            detailsView.engine(), options);
        QVERIFY(detailsRuntime);
        auto *detailsSession = detailsRuntime->createExternalSession(
            QStringLiteral("keyboard-leading-edge-details"));
        QVERIFY(detailsSession);
        QVERIFY(detailsSession->applyExternalCatalog(
            plainCatalog(entryCount), 1));
        detailsSession->setCurrentIndex(0);
        QObject *detailsPanel = createPanel(
            detailsView, detailsSession,
            QStringLiteral("keyboardAlignmentDetailsSession"),
            QStringLiteral("details"));
        QVERIFY(detailsPanel);
        auto *detailsPanelItem = qobject_cast<QQuickItem *>(detailsPanel);
        auto *detailsLayout = detailsPanel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(detailsPanelItem && detailsLayout);
        detailsPanelItem->setWidth(641);
        detailsPanelItem->setHeight(360);
        detailsPanel->setProperty("showDetailsHeader", false);
        detailsLayout->setDensity(24.2);
        detailsLayout->setPaddingTop(2.75);
        detailsLayout->setPaddingBottom(1.5);
        QTRY_COMPARE_WITH_TIMEOUT(detailsLayout->presentationMode(),
                                  MasonryLayout::Details, 3000);
        detailsPanelItem->forceActiveFocus();
        detailsView.requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(detailsPanelItem->hasActiveFocus(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(detailsLayout->contentY() < 0.01, 3000);
        const auto detailsDelegateForIndex = [&](int index) -> QQuickItem * {
            const auto *surface = findVisualItem(
                detailsPanelItem,
                QStringLiteral("gallerySelectionSurface-%1").arg(index));
            return surface ? surface->parentItem() : nullptr;
        };
        const auto sendDetailsKey = [&](Qt::Key key) {
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&detailsView, &press);
            QVERIFY(press.isAccepted());
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&detailsView, &release);
            QVERIFY(release.isAccepted());
            QCoreApplication::processEvents();
        };
        QQuickItem *firstRow = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (firstRow = detailsDelegateForIndex(0)) != nullptr, 3000);
        const qreal firstRowY = firstRow->mapToItem(detailsLayout, QPointF()).y();

        int firstOffscreenRow = 1;
        while (firstOffscreenRow < entryCount
               && detailsLayout->indexGeometry(firstOffscreenRow).bottom()
                      <= detailsLayout->height() + 0.01)
            ++firstOffscreenRow;
        QVERIFY(firstOffscreenRow > 1);
        for (int step = 0; step < firstOffscreenRow; ++step)
            sendDetailsKey(Qt::Key_Down);
        QCOMPARE(detailsSession->currentIndex(), firstOffscreenRow);

        QQuickItem *newTopRow = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (newTopRow = detailsDelegateForIndex(1)) != nullptr, 3000);
        QVERIFY2(
            qAbs(newTopRow->mapToItem(detailsLayout, QPointF()).y() - firstRowY)
                < 0.01,
            qPrintable(QStringLiteral(
                "details: top row drifted: first=%1 new=%2 contentY=%3")
                .arg(firstRowY)
                .arg(newTopRow->mapToItem(detailsLayout, QPointF()).y())
                .arg(detailsLayout->contentY())));

        for (int step = 0; step < firstOffscreenRow; ++step)
            sendDetailsKey(Qt::Key_Up);
        QVERIFY(qAbs(detailsLayout->contentY()) < 0.01);
        QQuickItem *returnedFirstRow = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (returnedFirstRow = detailsDelegateForIndex(0)) != nullptr, 3000);
        QVERIFY(qAbs(returnedFirstRow->mapToItem(detailsLayout, QPointF()).y()
                     - firstRowY) < 0.01);

        // The terminal clamp must land on the row lattice as well.  A
        // fractional viewport remainder used to shorten maximum contentY,
        // leaving the top row of the final screen lower than row zero.
        const qreal detailsPitch = detailsLayout->indexGeometry(0).height();
        const qreal usableDetailsHeight = detailsLayout->height()
            - detailsLayout->paddingTop() - detailsLayout->paddingBottom();
        const int fullVisibleRows = qMax(
            1, int(std::floor(usableDetailsHeight
                              / detailsPitch)));
        const qreal trailingRowRemainder = usableDetailsHeight
            - fullVisibleRows * detailsPitch;
        QVERIFY(trailingRowRemainder > 0.01);
        const int terminalTopIndex = qMax(0, entryCount - fullVisibleRows);

        sendDetailsKey(Qt::Key_End);
        QCOMPARE(detailsSession->currentIndex(), entryCount - 1);
        QQuickItem *terminalTopRow = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (terminalTopRow = detailsDelegateForIndex(terminalTopIndex))
                != nullptr,
            3000);
        QVERIFY2(
            qAbs(detailsLayout->contentY()
                 - terminalTopIndex * detailsPitch) < 0.0001,
            qPrintable(QStringLiteral(
                "details: terminal offset left the row lattice: "
                "contentY=%1 expected=%2 remainder=%3")
                .arg(detailsLayout->contentY())
                .arg(terminalTopIndex * detailsPitch)
                .arg(trailingRowRemainder)));
        QVERIFY2(
            qAbs(terminalTopRow->mapToItem(detailsLayout, QPointF()).y()
                 - firstRowY) < 0.0001,
            qPrintable(QStringLiteral(
                "details: terminal top row drifted: first=%1 terminal=%2")
                .arg(firstRowY)
                .arg(terminalTopRow->mapToItem(detailsLayout, QPointF()).y())));

        sendDetailsKey(Qt::Key_Home);
        QCOMPARE(detailsSession->currentIndex(), 0);
        QVERIFY(qAbs(detailsLayout->contentY()) < 0.0001);

        detailsRuntime->shutdown();
        runtime->shutdown();
    }

    void detailsKeyboardAlignsVisibleRows_data() {
        QTest::addColumn<bool>("resize");
        QTest::addColumn<bool>("grouped");
        QTest::newRow("height-only-resize") << true << false;
        QTest::newRow("partial-scroll") << false << false;
        QTest::newRow("pinned-heading") << false << true;
    }

    void detailsKeyboardAlignsVisibleRows() {
        QFETCH(bool, resize);
        QFETCH(bool, grouped);
        QQuickView view;
        const qreal dpr = view.devicePixelRatio();
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("details-keyboard");
        constexpr int count = 36;
        QVERIFY(session && session->applyExternalCatalog(plainCatalog(count), 1));
        session->setCurrentIndex(0);
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, "detailsKeysSession", "details"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", dpr);
        panel->setProperty("showDetailsHeader", false);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("separateFileExtensions", true);
        if (QFile::exists(":/F4QtHost/icons/lucide/chevron-down.svg"))
            QVERIFY(setPanelObjectProperties(panel, "iconResolver",
                {{"compactPrefix", "qrc:/F4QtHost/icons/lucide"}}));
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        panel->setHeight(resize ? 280 : 292);
        layout->setDensity(resize ? 28 : 25.2);
        QTRY_COMPARE(layout->count(), count);
        if (grouped)
            panel->setProperty("groupDescriptors", QVariantList{QVariantMap{
                {"key", "a"}, {"title", "Files"}, {"startIndex", 0}, {"count", count}}});
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        panel->forceActiveFocus();
        view.requestActivate();
        QTRY_VERIFY(panel->hasActiveFocus());
        const qreal pitch = layout->indexGeometry(0).height();
        const auto press = [&](Qt::Key key, Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QTest::keyClick(&view, key, mods);
            QCoreApplication::processEvents();
        };
        if (resize) {
            // Leave a partial row at the bottom without changing width,
            // density or catalog.
            panel->setHeight(292);
            QTRY_COMPARE(layout->height(), 292);
        }
        if (resize || grouped) {
            for (int i = 1; i < count; ++i)
                press(Qt::Key_Down);
            QCOMPARE(session->currentIndex(), count - 1);
        } else {
            for (int i = 0; i < 5; ++i)
                press(Qt::Key_Down);
            // Like a precision wheel or scrollbar, leave a partial first
            // row. The next target is already inside the viewport.
            layout->setContentY(8);
            QCOMPARE(layout->contentY(), 8);
            press(Qt::Key_Down);
            QCOMPARE(session->currentIndex(), 6);
        }

        const auto firstRow = [&] {
            const qreal gap = grouped ? qRound(8 * dpr) / dpr : 0;
            return qRound(qMax<qreal>(0, layout->contentY() - gap) / pitch);
        };
        const auto checkRows = [&] {
            const int first = firstRow();
            auto *row = findVisualItem(panel, QString("galleryDetailsRow-%1").arg(first));
            QVERIFY(row);
            const qreal top = grouped ? layout->groupHeaderHeight()
                - qMin(layout->contentY(), qRound(8 * dpr) / dpr) : 0;
            const qreal y = (row->mapToItem(layout, QPointF()).y() - top) * dpr;
            QVERIFY2(qAbs(y) < .001, qPrintable(QString(
                "first row %1 starts at %2 physical px, cursor=%3, offset=%4, max=%5, pitch=%6")
                .arg(first).arg(y).arg(session->currentIndex()).arg(layout->contentY())
                .arg(layout->contentHeight() - layout->height()).arg(pitch)));
            const QRectF cursor = layout->indexGeometry(session->currentIndex())
                .translated(0, -layout->contentY());
            QVERIFY(cursor.top() >= top - .001 && cursor.bottom() <= layout->height() + .001);
        };
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        QVERIFY(capture.save(visualCapturePath(
            QString("details-keyboard-%1.png").arg(QTest::currentDataTag()),
            directory.filePath("details-keyboard.png"))));
        checkRows();
        for (const auto key : {Qt::Key_Home, Qt::Key_Right, Qt::Key_Left,
                               Qt::Key_PageDown, Qt::Key_Insert,
                               Qt::Key_PageDown, Qt::Key_PageDown, Qt::Key_PageDown,
                               Qt::Key_End, Qt::Key_Up, Qt::Key_PageUp, Qt::Key_Home}) {
            press(key);
            checkRows();
        }
        for (const auto key : {Qt::Key_Down, Qt::Key_PageDown, Qt::Key_Up,
                               Qt::Key_PageUp, Qt::Key_Home}) {
            press(key, Qt::ShiftModifier);
            checkRows();
        }
        // Keyboard commands such as quick search can move the cursor
        // through the session instead of the panel's spatial key handler.
        session->setCurrentIndex(count - 2);
        QTRY_VERIFY(layout->contentY() > pitch);
        checkRows();
        // The cursor can be on the opposite side of the viewport from
        // the key direction after scrolling without moving the cursor.
        layout->setContentY(8);
        press(Qt::Key_Up);
        QCOMPARE(session->currentIndex(), count - 3);
        checkRows();
        press(Qt::Key_End, Qt::ShiftModifier);
        checkRows();
        QCOMPARE(session->currentIndex(), count - 1);
        for (int i = firstRow(); i < count; ++i) {
            for (const auto *prefix : {"galleryDetailsRow-", "galleryFallbackIcon-",
                                       "galleryBaseName-", "galleryExtension-", "gallerySize-"}) {
                const QString name = QString::fromLatin1(prefix) + QString::number(i);
                auto *leaf = findVisualItem(panel, name);
                QVERIFY2(leaf && leaf->isVisible(), qPrintable(name));
                const auto *scene = view.contentItem();
                const QPointF p = leaf->mapToItem(scene, QPointF());
                for (const qreal value : {p.x(), p.y(), leaf->width(), leaf->height()})
                    QVERIFY2(qAbs(value * dpr - qRound(value * dpr)) < .001,
                             qPrintable(name + " at " + QString::number(value * dpr)));
                QCOMPARE(leaf->mapToItem(scene, QPointF(1, 0)) - p, QPointF(1, 0));
                QCOMPARE(leaf->mapToItem(scene, QPointF(0, 1)) - p, QPointF(0, 1));
            }
        }
        runtime->shutdown();
    }

    void iconCaptionMeasurementMatchesRenderedUnicodeText() {
        QQuickView view;
        QQmlComponent component(view.engine());
        component.setData(R"QML(import QtQuick
            Text { width: 97; font.pixelSize: 13; wrapMode: Text.WrapAnywhere }
        )QML", QUrl("inline:IconCaption.qml"));
        QTRY_COMPARE_WITH_TIMEOUT(component.status(), QQmlComponent::Ready, 3000);
        QScopedPointer<QObject> label(component.create());
        QVERIFY2(label, qPrintable(component.errorString()));
        const QFont font = label->property("font").value<QFont>();
        ZoinGallery::GalleryIconTextMeasurer measurer(font);
        for (const QString &name : {
                 QStringLiteral("short.txt"),
                 QStringLiteral("Документы — отпуск и фотографии.jpg"),
                 QString::fromUtf8("Family 👩‍👩‍👧‍👦 é 日本語写真.jpeg"),
                 QStringLiteral("a\n\nb"),
                 QStringLiteral("Very long filename ").repeated(20) + ".extension"}) {
            label->setProperty("text", name);
            QCOMPARE(measurer.lineCount(name, 97), qMin(4, label->property("lineCount").toInt()));
            const auto wrapped = measurer.layout(name, 97);
            label->setProperty("text", wrapped.text);
            QCOMPARE(wrapped.lineCount, label->property("lineCount").toInt());
            QVERIFY(wrapped.lineCount >= 1 && wrapped.lineCount <= 4);
            QVERIFY(!wrapped.text.contains(QChar::ReplacementCharacter));
        }
    }

    void fittedCaptionsFollowFontWidthAndWrappingMode() {
        MasonryLayout layout;
        QFont font = QGuiApplication::font();
        const QString name = QStringLiteral("Длинное имя с пробелами ").repeated(5) + ".pdf";
        for (int size : {13, 18}) {
            font.setPixelSize(size);
            layout.setIconLabelFont(font);
            QVERIFY(layout._fittedCaptions.isEmpty());
            for (int width : {78, 125}) {
                for (auto mode : {MasonryLayout::Grid, MasonryLayout::Icons}) {
                    layout.setPresentationMode(mode);
                    const bool grid = mode == MasonryLayout::Grid;
                    const auto expected = ZoinGallery::GalleryIconTextMeasurer(font, grid)
                        .layout(name, width, grid ? 2 : 4).text;
                    QCOMPARE(layout.fittedCaption(name, width), expected);
                    QCOMPARE(layout.fittedCaption(name, width), expected);
                }
            }
        }
    }

    void iconCaptionMeasurementScalesToTenThousandEntries() {
        QFont font = QGuiApplication::font();
        font.setPixelSize(13);
        QStringList names;
        names.reserve(10000);
        for (int index = 0; index < 10000; ++index) {
            names.append(index % 3 == 0
                ? QStringLiteral("IMG_20230924_%1-Enhanced-NR.jpg").arg(index)
                : index % 3 == 1
                    ? QStringLiteral("Документы — отпуск и фотографии %1.jpg").arg(index)
                    : QStringLiteral("A very long descriptive filename with several words %1.extension").arg(index));
        }
        ZoinGallery::GalleryIconTextMeasurer measurer(font);
        (void)measurer.lineCount(QStringLiteral("warm font"), 96);
        for (const bool elide : {false, true}) {
            QElapsedTimer timer;
            timer.start();
            int totalLines = 0;
            for (const QString &name : names)
                totalLines += elide ? measurer.layout(name, 96).lineCount
                                   : measurer.lineCount(name, 96);
            qInfo() << "icon captions 10000" << (elide ? "visible text with elision" : "exact line count only")
                    << timer.nsecsElapsed() / 1000000.0 << "ms" << totalLines;
            QVERIFY(totalLines >= 10000 && totalLines <= 40000);
        }
    }

    void iconRowsGrowOnlyToTheirTallestCaption() {
        QVariantList catalog;
        const QString longName = QStringLiteral(
            "Beginning-of-a-very-long-file-name-with-many-descriptive-"
            "words-and-a-middle-section-that-must-not-all-be-visible-"
            "while-the-final-part-remains-important.extension");
        for (int index = 0; index < 12; ++index) {
            QVariantMap entry = catalogEntry(index);
            entry[QStringLiteral("name")] = index == 2
                ? longName
                : QStringLiteral("x%1").arg(index);
            catalog.append(entry);
        }

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("variable-icon-row-labels"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        QObject *panel = createPanel(
            view, session, QStringLiteral("variableIconRowsSession"),
            QStringLiteral("icons"), view.devicePixelRatio());
        QVERIFY(panel);
        QVERIFY(configureCaptionFont(panel));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        panel->setProperty("density", 96.0);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Icons, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 12, 3000);

        const int columns = qMax(
            1, int(std::floor(layout->width() / layout->density())));
        QVERIFY(columns >= 2);
        const int secondRow = columns;
        QVERIFY(secondRow < layout->count());
        const QRectF firstShort = layout->indexGeometry(0);
        const QRectF firstLong = layout->indexGeometry(2);
        const QRectF secondShort = layout->indexGeometry(secondRow);
        QCOMPARE(firstShort.height(), firstLong.height());
        QVERIFY(firstLong.height() > secondShort.height());
        QVERIFY(firstLong.height() > firstLong.width());
        QCOMPARE(secondShort.top(), firstShort.bottom());

        // Only the caption zone grows. Every icon retains the same preview
        // height and shares its bottom edge with the other icons in the row.
        const QRectF shortPreview = layout->indexPreviewGeometry(0);
        const QRectF longPreview = layout->indexPreviewGeometry(2);
        const QRectF secondPreview =
            layout->indexPreviewGeometry(secondRow);
        QCOMPARE(shortPreview.size(), longPreview.size());
        QCOMPARE(shortPreview.size(), secondPreview.size());
        const qreal inset = ZoinGallery::PixelGrid::cellHorizontalInset(
            firstShort.width(), layout->cellHorizontalPadding(), layout->devicePixelRatio());
        const qreal verticalInset = ZoinGallery::PixelGrid::cellVerticalInset(
            firstShort.height(), layout->cellVerticalPadding(), layout->devicePixelRatio());
        QCOMPARE(shortPreview.left(), firstShort.left() + inset);
        QCOMPARE(shortPreview.top(), firstShort.top() + verticalInset);
        QCOMPARE(shortPreview.width(), firstShort.width() - 2 * inset);
        QCOMPARE(secondPreview.left(), secondShort.left() + inset);
        QCOMPARE(secondPreview.top(), secondShort.top() + verticalInset);

        auto *fallbackIcon = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryFallbackIcon-0"));
        auto *backdrop = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryThumbnailBackdrop-0"));
        QVERIFY(fallbackIcon);
        QVERIFY(backdrop);
        // Empty non-image rows must not instantiate a dormant thumbnail
        // shader subtree. The mode delegate creates it lazily only when an
        // image source becomes available.
        QVERIFY(!panel->findChild<QQuickItem *>(
            QStringLiteral("galleryThumbnailShader-0")));
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(fallbackIcon->width()
                 - shortPreview.width()) <= 0.51,
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(fallbackIcon->height() - shortPreview.height()) <= 0.51,
            3000);
        QCOMPARE(fallbackIcon->size(), fallbackIcon->parentItem()->size());
        QCOMPARE(fallbackIcon->property("verticalAlignment").toInt(), int(Qt::AlignBottom));
        const QSize rasterSize = fallbackIcon->property("sourceSize").toSize();
        // The default file SVG keeps one dimension unspecified for its
        // intrinsic aspect ratio. Provider rasters have a square canvas.
        QTRY_COMPARE(fallbackIcon->property("status").toInt(), 1);
        const QUrl source = fallbackIcon->property("source").toUrl();
        QVERIFY(!source.isEmpty());
        QCOMPARE(rasterSize.height(), source.scheme() == "image" ? rasterSize.width() : 0);
        QCOMPARE(rasterSize.width(), qRound(qMax(fallbackIcon->width(), fallbackIcon->height())));
        QVERIFY(!backdrop->property("enabledForPresentation").toBool());
        QVERIFY(!backdrop->isVisible());

        auto *longLabel = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryIconsLabel-2"));
        auto *shortLabel = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryIconsLabel-%1").arg(secondRow));
        QVERIFY(longLabel);
        QVERIFY(shortLabel);
        QTRY_VERIFY_WITH_TIMEOUT(longLabel->isVisible(), 3000);
        const QRectF paintedSecondShort = ZoinGallery::PixelGrid::snapDeviceRect(
            secondShort, layout->devicePixelRatio());
        QTRY_COMPARE_WITH_TIMEOUT(shortLabel->parentItem()->size(),
                                  paintedSecondShort.size(), 3000);
        const QString displayed = longLabel->property("text").toString();
        QVERIFY(displayed != longName);
        QVERIFY(displayed.contains(QChar(0x2026)));
        QVERIFY(displayed.startsWith(QStringLiteral("Beginning")));
        QVERIFY(displayed.endsWith(QStringLiteral("extension")));
        QCOMPARE(longLabel->property("maximumLineCount").toInt(), 4);
        QVERIFY(longLabel->property("lineCount").toInt() <= 4);
        QCOMPARE(shortLabel->property("lineCount").toInt(), 1);
        QVERIFY(shortLabel->height() >= shortLabel->implicitHeight());
        QVERIFY(shortLabel->height() < longLabel->height());

        auto *longSelection = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-2"));
        auto *shortSelection = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-%1").arg(secondRow));
        auto *sameRowShortSelection = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        auto *sameRowShortLabel = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryIconsLabel-0"));
        QVERIFY(longSelection);
        QVERIFY(shortSelection);
        QVERIFY(sameRowShortSelection);
        QVERIFY(sameRowShortLabel);
        QCOMPARE(sameRowShortLabel->height(), longLabel->height());
        QTRY_VERIFY_WITH_TIMEOUT(
            longSelection->height() > sameRowShortSelection->height(), 3000);
        QVERIFY2(sameRowShortSelection->height()
                     < firstShort.height() - 1,
                 "single-line selection must not consume its row's unused "
                 "multi-line label space");
        QVERIFY(shortSelection->height() <= secondShort.height());
        QVERIFY(sameRowShortSelection->height() < firstShort.height() - 1);
        QVERIFY(longSelection->height() <= firstLong.height());
        QCOMPARE(layout->contentHeight(),
                 layout->indexGeometry(layout->count() - 1).bottom()
                     + layout->paddingBottom());

        // The density change starts during polish, after the layout already
        // reports its new count. Inspect the rendered, settled coordinates.
        QTRY_VERIFY_WITH_TIMEOUT(viewportAtRest(panel, layout), 3000);
        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        const qreal dpr = view.devicePixelRatio();
        for (auto *leaf : {longLabel, shortLabel, sameRowShortLabel, fallbackIcon}) {
            const QPointF origin = leaf->mapToScene(QPointF());
            const auto location = QStringLiteral("%1 physical origin %2,%3 at DPR %4")
                .arg(leaf->objectName()).arg(origin.x() * dpr).arg(origin.y() * dpr).arg(dpr);
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.001
                     && qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.001,
                     qPrintable(location));
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
            QVERIFY(qAbs(leaf->width() * dpr - qRound(leaf->width() * dpr)) < 0.001);
            QVERIFY(qAbs(leaf->height() * dpr - qRound(leaf->height() * dpr)) < 0.001);
        }
        if (qEnvironmentVariableIsSet("F4_ICONS_ROW_CAPTURE"))
            QVERIFY(capture.save(qEnvironmentVariable("F4_ICONS_ROW_CAPTURE")));
        for (auto *label : {longLabel, shortLabel, sameRowShortLabel})
            QVERIFY2(captionHasInk(capture, label), qPrintable(label->objectName()));

        // Grid remains equal-height even with wrapped labels.
        panel->setProperty("presentationMode", QStringLiteral("grid"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Grid, 3000);
        QCOMPARE(layout->indexGeometry(0).height(), layout->density());
        QCOMPARE(layout->indexGeometry(2).height(), layout->density());

        runtime->shutdown();
    }

    void returningToIconsReusesFittedLineCounts() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("icon-return");
        auto parent = prefixedCatalog("parent", 3);
        auto longRow = parent.last().toMap();
        longRow["name"] = QStringLiteral("Long filename with spaces ").repeated(8);
        parent.last() = longRow;
        QVERIFY(session->applyExternalCatalog(parent, 1, {{"currentPath", "C:/parent"}}));
        auto *panel = createPanel(view, session, "iconReturnSession", "icons", view.devicePixelRatio());
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(layout->itemForIndex(2));
        const auto lines = layout->_iconCaptionLineCounts;
        QCOMPARE(lines.size(), 3);
        QCOMPARE(int(lines.back()), 4);
        QVERIFY(session->applyExternalCatalog(prefixedCatalog("child", 10), 2,
            {{"currentPath", "C:/parent/child"}}));
        QTRY_COMPARE(layout->count(), 10);
        const auto before = layout->iconCaptionMeasurementCount();
        QVERIFY(session->applyExternalCatalog(parent, 3, {{"currentPath", "C:/parent"}}));
        QTRY_COMPARE(layout->count(), 3);
        QCOMPARE(layout->_iconCaptionLineCounts, lines);
        QCOMPARE(layout->iconCaptionMeasurementCount(), before);
        runtime->shutdown();
    }

    void iconCaptionMetricsAreNotRemeasuredDuringLayout() {
        QVariantList catalog = plainCatalog(10000);
        for (QVariant &value : catalog) {
            auto entry = value.toMap();
            entry[QStringLiteral("name")] = QStringLiteral("x");
            value = entry;
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("icon-caption-metrics"));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QObject *panel = createPanel(view, session, QStringLiteral("captionMetricsSession"), QStringLiteral("icons"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 10000, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(9999).height()
            <= layout->indexGeometry(9999).width() + 1, 3000);
        const quint64 measurements = layout->iconCaptionMeasurementCount();
        QElapsedTimer timer;
        timer.start();
        for (int pass = 0; pass < 100; ++pass)
            layout->setPaddingBottom(pass % 2);
        qInfo() << "Icons 10000 rows, hot rewrap average ms="
                << timer.nsecsElapsed() / 100000000.0;
        QCOMPARE(layout->iconCaptionMeasurementCount(), measurements);
        QCOMPARE(layout->indexGeometry(0).height(), layout->indexGeometry(9999).height());
        runtime->shutdown();
    }

    void sparseIconCaptionsMeasureOnlyReceivedNamesAndPreserveAnchor() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("sparse-icon-captions"));
        const QVariantMap sparseOptions{
            {QStringLiteral("totalCount"), 10000},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("currentPath"), QStringLiteral("/virtual/icon-captions")}};
        QVariantList preview = plainCatalog(12);
        for (QVariant &value : preview) {
            auto entry = value.toMap();
            entry[QStringLiteral("name")] = QStringLiteral("x");
            value = entry;
        }
        QVERIFY(session->applyExternalCatalog(preview, 1, sparseOptions));
        auto *panel = createPanel(view, session, QStringLiteral("sparseCaptionSession"), QStringLiteral("icons"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 10000, 3000);
        QVERIFY(layout->iconCaptionMeasurementCount() <= 128);
        QVERIFY(layout->indexGeometry(0).height() < layout->indexGeometry(600).height());
        layout->setContentY(layout->indexGeometry(600).top() + 7);
        const qreal anchor = layout->indexGeometry(600).top() - layout->contentY();
        QVariantList page;
        for (int index = 600; index < 664; ++index) {
            auto entry = catalogEntry(index);
            entry[QStringLiteral("name")] = QStringLiteral("x");
            page.append(entry);
        }
        QVERIFY(session->applyExternalCatalogRows(page, 1));
        QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(600).height()
            < layout->indexGeometry(900).height(), 3000);
        QVERIFY(qAbs(layout->indexGeometry(600).top() - layout->contentY() - anchor) < 0.51);
        QVERIFY(layout->iconCaptionMeasurementCount() < 256);

        // After leaving a scrolled directory, the next sparse catalog
        // must measure its own first page, not the outgoing row 600.
        QVariantList incoming = plainCatalog(192);
        for (QVariant &value : incoming) {
            auto entry = value.toMap();
            entry[QStringLiteral("name")] = QStringLiteral("x");
            value = entry;
        }
        auto replacement = sparseOptions;
        replacement.insert("currentPath", "/virtual/other-captions");
        replacement.insert("cursorIndex", 0);
        QVERIFY(session->applyExternalCatalog(incoming, 2, replacement));
        const auto first = layout->indexGeometry(0);
        QVERIFY(first.height() < layout->indexGeometry(600).height());
        QCOMPARE(layout->contentY(), 0.);
        QTest::qWait(70);
        QCOMPARE(layout->indexGeometry(0), first);
        QCOMPARE(layout->contentY(), 0.);
        runtime->shutdown();
    }

    void iconCaptionChangesInvalidateMetricsAndPageByGeometry() {
        QVariantList catalog = plainCatalog(120);
        for (QVariant &value : catalog) {
            auto entry = value.toMap();
            entry["name"] = QStringLiteral("x");
            value = entry;
        }
        auto longEntry = catalog[2].toMap();
        longEntry["name"] = QStringLiteral("Long filename with plenty of words ").repeated(5);
        catalog[2] = longEntry;
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("icon-caption-invalidation");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QObject *panel = createPanel(view, session, "captionInvalidationSession", "icons");
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDevicePixelRatio(view.devicePixelRatio());
        layout->setDensity(96);
        const QRectF current = layout->indexGeometry(0);
        const int page = layout->navigationTarget(0, MasonryLayout::NavigateDown, true)
                            .value("targetIndex").toInt();
        QVERIFY(page > 0);
        const qreal target = current.center().y() + layout->height();
        const auto score = [&](int index) {
            const auto rect = layout->indexGeometry(index);
            return qAbs(rect.center().y() - target)
                 + qAbs(rect.center().x() - current.center().x()) * 0.01;
        };
        for (int index = 1; index < layout->count(); ++index)
            if (layout->indexGeometry(index).center().y() > current.center().y())
                QVERIFY(score(page) <= score(index) + 0.01);

        const quint64 initialMeasurements = layout->iconCaptionMeasurementCount();
        longEntry["name"] = "x";
        QVERIFY(session->applyExternalCatalogRows({longEntry}, 1));
        QTRY_COMPARE(layout->indexGeometry(0).height(), layout->indexGeometry(119).height());
        QVERIFY(layout->iconCaptionMeasurementCount() > initialMeasurements);
        const auto normal = layout->indexGeometry(0);
        QFont larger = layout->iconLabelFont();
        larger.setPixelSize(26);
        layout->setIconLabelFont(larger);
        QVERIFY(layout->indexPreviewGeometry(0).height() < normal.height());
        const quint64 fontMeasurements = layout->iconCaptionMeasurementCount();
        QVERIFY(fontMeasurements > initialMeasurements);
        layout->setPaddingBottom(5);
        QCOMPARE(layout->iconCaptionMeasurementCount(), fontMeasurements);

        // A reset must reject the previous catalog's in-flight measurements.
        QVariantList huge = plainCatalog(10000);
        for (QVariant &value : huge) {
            auto entry = value.toMap();
            entry["name"] = QStringLiteral("Long caption ").repeated(10);
            value = entry;
        }
        // Change catalog sources so this exercises reset cancellation rather
        // than 9,880 same-folder incremental inserts and their intermediate layouts.
        QSignalSpy resets(session->model(), &QAbstractItemModel::modelReset);
        QVERIFY(session->applyExternalCatalog(huge, 2, {{"currentPath", "/queued-captions"}}));
        QVERIFY(session->applyExternalCatalog(catalog.mid(6), 3, {{"currentPath", "/replacement-captions"}}));
        QCOMPARE(resets.count(), 2);
        QTest::qWait(250);
        QCOMPARE(layout->count(), 114);
        QCOMPARE(layout->indexGeometry(0).height(), layout->indexGeometry(113).height());
        QVERIFY(layout->indexGeometry(0).height() <= layout->indexGeometry(0).width() + 1);
        runtime->shutdown();
    }

    void iconsFilesAndFolderPreviewsShareRowsAndBottomAlignment() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("short.png");
        QImage source(73, 41, QImage::Format_RGB32);
        source.fill(Qt::red);
        QVERIFY(source.save(path));
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->imagePath = directory.path();
        provider->names = {"short.png"};
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("icon-folder-captions");
        QVariantList catalog = plainCatalog(12);
        catalog[0] = catalogEntry(0, path);
        auto folder = previewFolder(1);
        folder["name"] = QStringLiteral("Long directory name with words ").repeated(8);
        catalog[1] = folder;
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "iconFoldersSession", "icons"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("density", 96.0);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QQuickItem *preview = nullptr;
        QTRY_VERIFY((preview = findVisualItem(panel, "galleryFolderPreview-1")));
        QTRY_VERIFY(preview->property("hasUsablePreview").toBool());
        auto *label = findVisualItem(preview, "folderPreviewTitle");
        QVERIFY(label);
        QTRY_COMPARE(label->property("lineCount").toInt(), 4);
        QCOMPARE(label->property("maximumLineCount").toInt(), 4);
        QVERIFY(label->property("text").toString().contains(QChar(0x2026)));
        QCOMPARE(layout->indexGeometry(0).height(), layout->indexGeometry(1).height());
        QVERIFY(layout->indexGeometry(0).height() > layout->indexGeometry(6).height());
        auto *frame = findVisualItem(preview, "folderPreviewFrame");
        QVERIFY(frame);
        QVERIFY(qAbs(frame->mapToItem(layout->itemForIndex(1), QPointF(0, frame->height())).y()
            - (layout->indexPreviewGeometry(1).bottom()
               - layout->indexGeometry(1).top())) <= 1 / view.devicePixelRatio());
        QQuickItem *thumbnail = nullptr;
        QTRY_VERIFY((thumbnail = panel->findChild<QQuickItem *>("galleryThumbnailImage-0")));
        QTRY_COMPARE(thumbnail->property("status").toInt(), 1);
        QCOMPARE(thumbnail->property("verticalAlignment").toInt(), int(Qt::AlignBottom));
        QVERIFY(thumbnail->property("paintedWidth").toReal()
                / thumbnail->property("paintedHeight").toReal() > 1.5);
        QVERIFY(thumbnail->property("paintedHeight").toReal() < thumbnail->height());
        const qreal bottom = thumbnail->mapToItem(layout->itemForIndex(0), QPointF(0, thumbnail->height())).y();
        QVERIFY(qAbs(bottom - (layout->indexPreviewGeometry(0).bottom()
                              - layout->indexGeometry(0).top())) <= 1 / view.devicePixelRatio());
        QTRY_VERIFY_WITH_TIMEOUT(viewportAtRest(panel, layout), 3000);
        for (auto *leaf : {label, frame, thumbnail}) {
            const QPointF origin = leaf->mapToScene(QPointF());
            const qreal dpr = view.devicePixelRatio();
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.01,
                     qPrintable(QString("%1 physical x=%2").arg(leaf->objectName()).arg(origin.x()*dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.01,
                     qPrintable(QString("%1 physical y=%2").arg(leaf->objectName()).arg(origin.y()*dpr, 0, 'f', 6)));
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        runtime->shutdown();
    }

    void layoutDebugZonesFollowEveryPresentation() {
        for (const QString &mode : {QString("masonry"), QString("icons"),
                                   QString("grid"), QString("columns"), QString("details")}) {
            QQuickView view;
            ZoinGallery::RuntimeOptions options;
            options.persistentCache = false;
            auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
            QVERIFY(runtime);
            auto *session = runtime->createExternalSession("debug-zones");
            QVERIFY(session->applyExternalCatalog(plainCatalog(3), 1));
            QObject *panel = createPanel(view, session, "debugZonesSession", mode);
            QVERIFY(panel);
            panel->setProperty("animateLayoutChanges", false);
            panel->setProperty("devicePixelRatio", view.devicePixelRatio());
            QVERIFY(QTest::qWaitForWindowExposed(&view));
            panel->setProperty("debugLayoutZones", true);
            QQuickItem *cellZone = nullptr;
            QTRY_VERIFY((cellZone = panel->findChild<QQuickItem *>("galleryCellZone-0")));
            auto *previewZone = panel->findChild<QQuickItem *>("galleryPreviewZone-0");
            QVERIFY(previewZone && previewZone->isVisible());
            QCOMPARE(cellZone->size(), cellZone->parentItem()->size());
            const QString labelName = mode == "masonry" ? "galleryMasonryLabel-0"
                : mode == "icons" ? "galleryIconsLabel-0"
                : mode == "grid" ? "galleryGridLabel-0" : "galleryBaseName-0";
            QQuickItem *label = nullptr;
            QTRY_VERIFY((label = panel->findChild<QQuickItem *>(labelName)));
            auto *textZone = label->findChild<QQuickItem *>(
                mode == "grid" ? "galleryGridTextZone-0" : "galleryLayoutDebugZone");
            QVERIFY(textZone && textZone->isVisible());
            QCOMPARE(textZone->size(), label->size());
            QList<QPointF> previousOrigins;
            int stableFrames = 0;
            QElapsedTimer settling;
            settling.start();
            while (stableFrames < 3 && settling.elapsed() < 3000) {
                view.grabWindow();
                QTest::qWait(8);
                QList<QPointF> origins;
                for (auto *zone : {cellZone, previewZone, textZone})
                    origins.append(zone->mapToItem(view.contentItem(), QPointF()));
                const bool settled = !cellZone->parentItem()->property("geometryAnimationRunning").toBool()
                    && !panel->property("cursorPixelAlignmentSuspended").toBool();
                stableFrames = settled && origins == previousOrigins ? stableFrames + 1 : 0;
                previousOrigins = origins;
            }
            QCOMPARE(stableFrames, 3);
            const qreal dpr = view.devicePixelRatio();
            for (auto *zone : {cellZone, previewZone, textZone}) {
                QQuickItem *paint = nullptr;
                QTRY_VERIFY((paint = zone->findChild<QQuickItem *>(zone->objectName() + "Paint")));
                const QPointF origin = paint->mapToItem(view.contentItem(), QPointF());
                QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01,
                    qPrintable(mode + " " + paint->objectName() + " x=" + QString::number(origin.x() * dpr)));
                QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01,
                    qPrintable(mode + " " + paint->objectName() + " y=" + QString::number(origin.y() * dpr)));
                QCOMPARE(paint->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
                QCOMPARE(paint->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
            }
            QVERIFY(view.grabWindow().save(QString("lazy-debug-%1-175.png").arg(mode)));
            cellZone->parentItem()->setProperty("debugLayoutZones", false);
            QTRY_VERIFY(!cellZone->isVisible() && !previewZone->isVisible() && !textZone->isVisible());
            runtime->shutdown();
        }
    }

    void masonryScrollingInsideMaterializedWindowDoesNotRecommitRows_data() {
        QTest::addColumn<QString>("mode");
        for (const char *name : {"masonry", "details", "columns", "grid", "icons"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void masonryScrollingInsideMaterializedWindowDoesNotRecommitRows() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("masonry-scroll-window");
        QVERIFY(session->applyExternalCatalog(plainCatalog(400), 1,
                                              {{"metadataDeferred", true}}));
        auto *panel = createPanel(view, session, "masonryScrollWindowSession", mode);
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        const auto visible = layout->visibleIndexes();
        const quint64 revision = layout->delegateCommitRevision();
        layout->setContentY(.01);
        layout->setContentY(.02);
        QCOMPARE(layout->visibleIndexes(), visible);
        QCOMPARE(layout->delegateCommitRevision(), revision);
        // A data change with the same viewport must still update its delegate.
        const QVariantMap metadata{{"entryId", "layout-entry-0"}, {"index", 0},
                                   {"size", qint64(4096)}, {"sizeText", "4 KB"}};
        QVERIFY(session->applyExternalMetadata({metadata}, 1, 0, false));
        layout->setContentY(.03);
        const auto firstSize = [panel] {
            for (auto *item : panel->findChildren<GalleryDelegateItem *>()) {
                if (item->viewIndex() == 0)
                    return item->visualRow().value("displayFields").toMap()
                        .value("sizeText").toString();
            }
            return QString();
        };
        QCOMPARE(firstSize(), QStringLiteral("4 KB"));
        const quint64 updated = layout->delegateCommitRevision();
        const auto next = layout->indexGeometry(180);
        layout->setContentY(mode == "columns" ? next.left() : next.top());
        QVERIFY(layout->delegateCommitRevision() > updated);
        QVERIFY(layout->visibleIndexes() != visible);
        runtime->shutdown();
    }

    void masonryRetiresSlotsUsingTheRendererVisibilityPolicy() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("masonry-retired-visibility");
        QVERIFY(session->applyExternalCatalog(plainCatalog(600), 1));
        auto *panel = createPanel(view, session, "masonryRetiredSession", "masonry");
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        for (int index = 0; index < 400; index += 40) {
            layout->setContentY(layout->indexGeometry(index).top());
            QTest::qWait(30);
        }
        const auto spares = [&] {
            QList<GalleryDelegateItem *> result;
            for (auto *item : panel->findChildren<GalleryDelegateItem *>())
                if (item->viewIndex() < 0) result.append(item);
            return result;
        };
        QTRY_VERIFY(!spares().isEmpty());
        for (auto *item : spares()) {
            QVERIFY(!visibleInScene(item));
            QCOMPARE(item->isVisible(), item->nativeCullingAvailable());
        }
        runtime->shutdown();
    }

    void middleAutoScrollMovesEveryFrameAndAlignsAtRest_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("grouped");
        for (const char *mode : {"masonry", "grid", "icons", "details", "columns"}) {
            QTest::newRow(mode) << QString::fromLatin1(mode) << false;
            QTest::newRow(qPrintable(QString::fromLatin1(mode) + "-grouped"))
                << QString::fromLatin1(mode) << true;
        }
    }

    void middleAutoScrollMovesEveryFrameAndAlignsAtRest() {
        QFETCH(QString, mode);
        QFETCH(bool, grouped);
        const auto originalRendering = QQuickWindow::textRenderType();
        const auto restoreRendering = qScopeGuard([originalRendering] {
            QQuickWindow::setTextRenderType(originalRendering);
        });
        QQuickWindow::setTextRenderType(QQuickWindow::NativeTextRendering);
        const QFont originalFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([originalFont] {
            QGuiApplication::setFont(originalFont);
        });
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
#endif
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString imagePath = directory.filePath("thumbnail.png");
        QImage pixels(80, 60, QImage::Format_RGB32);
        pixels.fill(Qt::red);
        QVERIFY(pixels.save(imagePath));
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("middle-motion-" + mode);
        auto catalog = plainCatalog(200);
        catalog[0] = catalogEntry(0, imagePath);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "middleMotionSession", mode));
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setPosition(QPointF(.2, .3));
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
        if (grouped) panel->setProperty("groupDescriptors", QVariantList{
            QVariantMap{{"key", "alpha"}, {"title", "First"}, {"startIndex", 0}, {"count", 1}},
            QVariantMap{{"key", "beta"}, {"title", "Other files"}, {"startIndex", 1}, {"count", 199}}});
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *scroll = panel->findChild<QObject *>("galleryMouseAutoScrollController");
        QVERIFY(layout && scroll);
        scroll->setProperty("scrollExtent", 320);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_VERIFY(layout->contentHeight() > (mode == "columns" ? layout->width() : layout->height()));
        QTest::qWait(150);
        QQuickItem *movingIcon = nullptr;
        QTRY_VERIFY((movingIcon = findVisualItem(panel, "galleryFallbackIcon-1")));
        QVERIFY(!movingIcon->property("smooth").toBool());
        const QString labelName = mode == "masonry" ? "galleryMasonryLabel-1"
            : mode == "grid" ? "galleryGridLabel-1"
            : mode == "icons" ? "galleryIconsLabel-1" : "galleryBaseName-1";
        auto *movingText = findVisualItem(panel, labelName);
        QVERIFY(movingText);
        QCOMPARE(movingText->property("renderType").toInt(), int(QQuickWindow::NativeTextRendering));
        QQuickItem *movingHeading = nullptr;
        if (grouped) QTRY_VERIFY((movingHeading = findVisualItem(panel, "galleryGroupHeader-gallery-beta-title")));

        const bool horizontal = mode == "columns";
        const auto axis = [horizontal](const QPointF &point) {
            return horizontal ? point.x() : point.y();
        };
        const QPoint anchor = layout->mapToScene(QPointF(100, 100)).toPoint();
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::NoModifier, anchor);
        QTRY_VERIFY(scroll->property("scrollingMode").toBool());
        QVERIFY(!scroll->property("animationRunning").toBool());
        QVERIFY(!panel->property("cursorPixelAlignmentSuspended").toBool());

        struct Sample { qreal requested; qreal painted; bool alignmentSuspended; };
        QList<Sample> samples;
        bool filteredForEveryFrame = true;
        bool configuredTextForEveryFrame = true;
        const auto motionConnection = connect(layout, &MasonryLayout::contentYChanged, this, [&] {
            if (scroll->property("animationRunning").toBool()) {
                samples.append({layout->contentY(), axis(layout->viewport()->mapToScene(QPointF())),
                                panel->property("cursorPixelAlignmentSuspended").toBool()});
                filteredForEveryFrame &= movingIcon->property("smooth").toBool();
                configuredTextForEveryFrame &= movingText->property("renderType").toInt()
                    == int(QQuickWindow::NativeTextRendering);
                if (grouped) {
                    // Header leaves stay mounted while their snapshot changes.
                    auto *heading = findVisualItem(panel, "galleryGroupHeader-gallery-beta-title");
                    configuredTextForEveryFrame &= heading && heading->property("renderType").toInt()
                        == int(QQuickWindow::NativeTextRendering);
                }
            }
        });
        QTest::mouseMove(&view, anchor + (horizontal ? QPoint(35, 0) : QPoint(0, 35)));
        QTRY_VERIFY_WITH_TIMEOUT(samples.size() >= 16, 3000);
        QTest::mouseMove(&view, anchor);
        QTRY_VERIFY(!scroll->property("animationRunning").toBool());
        disconnect(motionConnection);
        QTRY_VERIFY(!panel->property("cursorPixelAlignmentSuspended").toBool());
        QTest::qWait(60);

        int stationaryFrames = 0;
        qreal maximumMotionError = 0;
        bool suspendedForEveryFrame = true;
        for (qsizetype i = 1; i < samples.size(); ++i) {
            const qreal requested = samples[i].requested - samples[i-1].requested;
            const qreal painted = samples[i].painted - samples[i-1].painted;
            if (qAbs(painted) < .00001) ++stationaryFrames;
            maximumMotionError = qMax(maximumMotionError, qAbs(painted + requested));
            suspendedForEveryFrame &= samples[i].alignmentSuspended;
        }
        qInfo() << "Middle scroll" << mode << "DPR" << view.devicePixelRatio()
                << "samples" << samples.size() << "stationary frames" << stationaryFrames
                << "max motion error" << maximumMotionError
                << "filtered" << filteredForEveryFrame
                << "scalable text" << configuredTextForEveryFrame
                << "first physical origin" << samples.first().painted * view.devicePixelRatio();

        int checkedLeaves = 0;
        auto visualLeaves = layout->viewport()->findChildren<QQuickItem *>();
        if (grouped) for (auto *leaf : panel->findChildren<QQuickItem *>())
            if (leaf->objectName().startsWith("galleryGroupHeader-gallery-")) visualLeaves.append(leaf);
        for (auto *leaf : visualLeaves) {
            if (!visibleInScene(leaf) || !(leaf->inherits("QQuickText") || leaf->inherits("QQuickImage")))
                continue;
            QVERIFY(!leaf->objectName().isEmpty());
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            const qreal dpr = view.devicePixelRatio();
            for (qreal physical : {origin.x() * dpr, origin.y() * dpr})
                QVERIFY2(qAbs(physical - qRound(physical)) < .01,
                         qPrintable(QString("%1 physical coordinate %2").arg(leaf->objectName()).arg(physical, 0, 'f', 6)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
            ++checkedLeaves;
        }
        QVERIFY(checkedLeaves > 0);
        QVERIFY(view.grabWindow().save("middle-autoscroll-" + mode + (grouped ? "-grouped" : "") + "-rest-175.png"));
        QVERIFY2(suspendedForEveryFrame, "Middle scrolling kept per-leaf static alignment active");
        QCOMPARE(stationaryFrames, 0);
        QVERIFY2(maximumMotionError < .001, "Viewport movement was quantized instead of following the frame's scroll delta");
        QVERIFY2(filteredForEveryFrame, "Nearest-neighbour sampling quantized the moving raster icon");
        QVERIFY(!movingIcon->property("smooth").toBool());
        QVERIFY2(configuredTextForEveryFrame, "Scrolling changed the selected text renderer");
        QCOMPARE(movingText->property("renderType").toInt(), int(QQuickWindow::NativeTextRendering));
        QVERIFY(QMetaObject::invokeMethod(scroll, "end"));
        runtime->shutdown();
    }

    void middleAutoScrollIgnoresStaleViewportRestoration_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("queuedBeforeGesture");
        for (const char *mode : {"masonry", "grid", "icons", "details", "columns"}) {
            QTest::newRow(mode) << QString::fromLatin1(mode) << false;
            QTest::newRow(qPrintable(QString::fromLatin1(mode) + "-queued"))
                << QString::fromLatin1(mode) << true;
        }
    }

    void middleAutoScrollIgnoresStaleViewportRestoration() {
        QFETCH(QString, mode);
        QFETCH(bool, queuedBeforeGesture);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("middle-restore-" + mode);
        QVERIFY(session->applyExternalCatalog(plainCatalog(600), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "middleRestoreSession", mode));
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *scroll = panel->findChild<QObject *>("galleryMouseAutoScrollController");
        QVERIFY(layout && scroll);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTest::qWait(200);
        const qreal screenHeight = view.screen()->availableGeometry().height();
        panel->setHeight(qMax<qreal>(360, screenHeight / 2));
        scroll->setProperty("scrollExtent", screenHeight);
        const bool horizontal = mode == "columns";
        const QPoint anchor = layout->mapToScene(QPointF(60, 40)).toPoint();
        const int distance = qRound(screenHeight / 4);
        if (queuedBeforeGesture)
            QVERIFY(QMetaObject::invokeMethod(panel, "scheduleViewportUpdate", Q_ARG(QVariant, false)));
        QTest::mouseClick(&view, Qt::MiddleButton, Qt::NoModifier, anchor);
        QTest::mouseMove(&view, anchor + (horizontal ? QPoint(distance, 0) : QPoint(0, distance)));
        QTRY_VERIFY(layout->contentY() > 40);
        QVERIFY(scroll->property("animationRunning").toBool());
        const qreal before = layout->contentY();
        const qreal saved = session->panelScrollOffset();
        QVERIFY(before > saved + 20);
        QList<qreal> positions;
        const auto connection = connect(layout, &MasonryLayout::contentYChanged, &view, [&] {
            positions.append(layout->contentY());
        });
        const auto disconnect = qScopeGuard([&] { QObject::disconnect(connection); });
        // A delayed preview/metadata result can change the content extent.
        // Exercise its real QML contentHeightChanged reconciliation path.
        layout->setPaddingBottom(layout->paddingBottom() + 1);
        QTest::qWait(120);
        const qreal beforeStop = layout->contentY();
        QVERIFY(QMetaObject::invokeMethod(scroll, "end"));
        // Native stop commits progress newer than the last GUI synchronization.
        const qreal stopped = layout->contentY();
        QVERIFY(stopped >= beforeStop - .001);
        QTest::qWait(100);
        qreal previous = before;
        for (qreal position : positions) {
            QVERIFY2(position >= previous - .001,
                     qPrintable(QString("Active %1 scroll reversed from %2 to %3 (saved offset %4)")
                         .arg(mode).arg(previous).arg(position).arg(saved)));
            previous = position;
        }
        QVERIFY(beforeStop > before);
        QVERIFY(qAbs(layout->contentY() - stopped) < .001);
        QVERIFY(qAbs(session->panelScrollOffset() - stopped) < .001);
        runtime->shutdown();
    }

    void wheelBurstKeepsMotionActiveUntilSettled_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"masonry", "grid", "icons", "details", "columns"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void wheelBurstKeepsMotionActiveUntilSettled() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("wheel-burst-" + mode);
        QVERIFY(session->applyExternalCatalog(plainCatalog(600), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "wheelBurstSession", mode));
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setX(13.2);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *animation = panel->findChild<QObject *>("galleryPanelScrollAnimation");
        QVERIFY(layout && animation);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTest::qWait(200);
        const auto property = panel->metaObject()->property(
            panel->metaObject()->indexOfProperty("cursorPixelAlignmentSuspended"));
        QSignalSpy motionChanges(panel, property.notifySignal());
        QSignalSpy offsetChanges(session, SIGNAL(panelScrollOffsetChanged()));
        QVERIFY(motionChanges.isValid() && offsetChanges.isValid());
        const QPointF pointer = layout->mapToScene(QPointF(80, 80));
        for (int step = 0; step < 8; ++step) {
            QTest::wheelEvent(&view, pointer, QPoint(0, -120));
            QTest::qWait(10);
        }
        QVERIFY(animation->property("running").toBool());
        qInfo() << "Wheel burst" << mode << "motion state changes" << motionChanges.size()
                << "offset commits" << offsetChanges.size();
        // Retargeting an active gesture must not restore pixel alignment,
        // native glyphs, or the saved viewport between consecutive notches.
        QCOMPARE(motionChanges.size(), 1);
        QCOMPARE(offsetChanges.size(), 0);
        QCOMPARE(animation->property("to").toReal(), 960.0);
        QTRY_VERIFY(!animation->property("running").toBool());
        QCOMPARE(motionChanges.size(), 2);
        QCOMPARE(offsetChanges.size(), 1);
        QVERIFY(qAbs(layout->contentY() - 960) < .001);
        QCOMPARE(session->panelScrollOffset(), layout->contentY());
        QTest::qWait(60);
        int checkedLeaves = 0;
        for (auto *leaf : layout->viewport()->findChildren<QQuickItem *>()) {
            if (!visibleInScene(leaf) || !(leaf->inherits("QQuickText") || leaf->inherits("QQuickImage")))
                continue;
            QVERIFY(!leaf->objectName().isEmpty());
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            const qreal dpr = view.devicePixelRatio();
            for (qreal physical : {origin.x() * dpr, origin.y() * dpr})
                QVERIFY2(qAbs(physical - qRound(physical)) < .01,
                         qPrintable(QString("%1 physical coordinate %2").arg(leaf->objectName()).arg(physical, 0, 'f', 6)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
            ++checkedLeaves;
        }
        QVERIFY(checkedLeaves > 0);
        QVERIFY(view.grabWindow().save("wheel-burst-" + mode + "-rest-175.png"));
        runtime->shutdown();
    }

    void alignmentSleepsDuringScrollAndReturnsAtRest_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("grid") << QStringLiteral("grid");
        QTest::newRow("masonry") << QStringLiteral("masonry");
    }

    void alignmentSleepsDuringScrollAndReturnsAtRest() {
        QFETCH(QString, mode);
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
#endif
        const QFont originalFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([originalFont] { QGuiApplication::setFont(originalFont); });
        QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("animation-alignment-" + mode);
        QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "animationSession", mode));
        QVERIFY(panel);
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
        panel->setX(13.2);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTest::qWait(100);
        qInfo() << "Alignment regression DPR" << view.devicePixelRatio()
                << "screen DPR" << view.screen()->devicePixelRatio()
                << "DPI" << view.screen()->logicalDotsPerInch()
                << "rounding" << int(QGuiApplication::highDpiScaleFactorRoundingPolicy());
        if (qEnvironmentVariableIsSet("F4_TEST_DPR"))
            QCOMPARE(view.devicePixelRatio(), qEnvironmentVariable("F4_TEST_DPR").toDouble());
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *animation = panel->findChild<QObject *>("galleryPanelScrollAnimation");
        QVERIFY(layout && animation);
        QQuickItem *label = nullptr;
        const QString labelPrefix = mode == "grid" ? "galleryGridLabel-" : "galleryMasonryLabel-";
        QTRY_VERIFY((label = panel->findChild<QQuickItem *>(labelPrefix + "0")) && label->isVisible());
        QVERIFY(!label->property("text").toString().isEmpty());
        auto *ancestor = label->parentItem();
        while (ancestor && !qobject_cast<GalleryDelegateItem *>(ancestor)) ancestor = ancestor->parentItem();
        auto *tile = qobject_cast<GalleryDelegateItem *>(ancestor);
        QVERIFY(tile);
        animation->setProperty("from", 0);
        animation->setProperty("to", 20);
        animation->setProperty("duration", 2000);
        QVERIFY(QMetaObject::invokeMethod(animation, "start"));
        QTRY_VERIFY(panel->property("cursorPixelAlignmentSuspended").toBool());
        QCOMPARE(tile->property("iconSceneOrigin").value<QPointF>(), QPointF());
        QCOMPARE(tile->property("iconPixelAlignmentRevision").toReal(), 0.0);
        if (mode == "grid") {
            auto *alignment = label->property("pixelCorrection").value<QObject *>();
            const QPointF offset = alignment
                ? QPointF(alignment->property("offsetX").toReal(),
                          alignment->property("offsetY").toReal()) : QPointF();
            QCOMPARE(offset, QPointF());
        }
        const QMetaProperty originProperty = tile->metaObject()->property(
            tile->metaObject()->indexOfProperty("iconSceneOrigin"));
        QSignalSpy originChanges(tile, originProperty.notifySignal());
        QTest::qWait(100);
        QCOMPARE(originChanges.count(), 0);
        QVERIFY(QMetaObject::invokeMethod(animation, "stop"));
        QTRY_VERIFY(!panel->property("cursorPixelAlignmentSuspended").toBool());
        QTest::qWait(50);
        int leaves = 0;
        int culledLeaves = 0;
        for (auto *leaf : panel->findChildren<QQuickItem *>()) {
            if (!leaf->isVisible() || !(leaf->objectName().startsWith(labelPrefix)
                || leaf->objectName().startsWith("galleryFallbackIcon-")
                || leaf->objectName().startsWith("gallerySourceColorIcon-"))) continue;
            // Native culling keeps QQuickItem::visible true without painting
            // its subtree. Validate every painted leaf, excluding only those
            // behind a blocked native root (not merely outside the viewport).
            if (!visibleInScene(leaf)) {
                if (++culledLeaves == 1)
                    qInfo() << "Culled leaf" << leaf->objectName()
                            << "physical origin" << leaf->mapToScene(QPointF()) * view.devicePixelRatio();
                continue;
            }
            ++leaves;
            const QPointF origin = leaf->mapToScene(QPointF());
            const qreal dpr = view.devicePixelRatio();
            QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01, qPrintable(leaf->objectName()));
            QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01, qPrintable(leaf->objectName()));
            QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin, QPointF(1,0));
            QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin, QPointF(0,1));
        }
        QVERIFY(leaves > 0);
        if (mode == "masonry" && tile->property("nativeCullingAvailable").toBool())
            QVERIFY(culledLeaves > 0);
        QVERIFY(view.grabWindow().save(mode + "-scroll-resting-175.png"));
        runtime->shutdown();
    }

    void gridCaptionMeasurementsAreCachedAndInvalidated() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("grid-caption-cache");
        auto catalog = plainCatalog(80);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        auto *panel = createPanel(view, session, "gridCaptionCacheSession", "grid", view.devicePixelRatio());
        QVERIFY(panel);
        QVERIFY(configureCaptionFont(panel));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(layout->iconCaptionMeasurementCount() > 0);
        layout->setContentY(1);
        const quint64 measured = layout->iconCaptionMeasurementCount();
        for (int offset = 2; offset < 10; ++offset) layout->setContentY(offset);
        QCOMPARE(layout->iconCaptionMeasurementCount(), measured);
        QFont font = layout->iconLabelFont();
        font.setPixelSize(font.pixelSize() + 2);
        layout->setIconLabelFont(font);
        QVERIFY(layout->iconCaptionMeasurementCount() > measured);
        const auto fontMeasured = layout->iconCaptionMeasurementCount();
        layout->setCellHorizontalPadding(layout->cellHorizontalPadding() + 3);
        QVERIFY(layout->iconCaptionMeasurementCount() > fontMeasured);
        const auto widthMeasured = layout->iconCaptionMeasurementCount();
        auto row = catalog[0].toMap();
        row["name"] = "renamed-long-grid-caption.txt";
        catalog[0] = row;
        QVERIFY(session->applyExternalCatalog(catalog, 2));
        QTRY_VERIFY(layout->iconCaptionMeasurementCount() > widthMeasured);
        auto *label = panel->findChild<QQuickItem *>("galleryGridLabel-0");
        QVERIFY(label);
        QVERIFY(label->property("text").toString().contains("renamed"));
        layout->setContentY(0);
        QTRY_VERIFY_WITH_TIMEOUT(viewportAtRest(panel, layout), 3000);
        const auto frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        if (qEnvironmentVariableIsSet("F4_GRID_CAPTION_CAPTURE"))
            QVERIFY(frame.save(qEnvironmentVariable("F4_GRID_CAPTION_CAPTURE")));
        QVERIFY(label->isVisible());
        QVERIFY(captionHasInk(frame, label));
        const auto origin = label->mapToScene(QPointF());
        const auto physical = origin * view.devicePixelRatio();
        QVERIFY2(qAbs(physical.x() - qRound(physical.x())) < 0.001
                 && qAbs(physical.y() - qRound(physical.y())) < 0.001,
                 qPrintable(QStringLiteral("galleryGridLabel-0 physical origin %1,%2")
                            .arg(physical.x()).arg(physical.y())));
        QCOMPARE(label->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(label->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        runtime->shutdown();
    }

    void gridLabelsWrapWithinPaddedCells() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("grid-wrapped-labels");
        QVariantList catalog = plainCatalog(8);
        QVariantMap entry = catalog[0].toMap();
        entry["name"] = QStringLiteral("A long descriptive filename with enough words "
                                       "to fill more than three lines and still need elision.txt");
        catalog[0] = entry;
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QObject *panel = createPanel(view, session, "gridWrappedSession", "grid");
        QVERIFY(panel);
        panel->setProperty("debugLayoutZones", true);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("density", 160.0);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_COMPARE(layout->count(), 8);
        QQuickItem *label = nullptr;
        QTRY_VERIFY((label = panel->findChild<QQuickItem *>("galleryGridLabel-0")));
        QTRY_COMPARE(label->property("maximumLineCount").toInt(), 2);
        QTRY_COMPARE(label->property("lineCount").toInt(), 2);
        QVERIFY(label->property("text").toString().contains(QChar(0x2026)));
        QVERIFY(label->property("text").toString().endsWith("elision.txt"));
        QCOMPARE(label->property("verticalAlignment").toInt(), int(Qt::AlignTop));
        auto *shortLabel = panel->findChild<QQuickItem *>("galleryGridLabel-1");
        QVERIFY(shortLabel);
        QCOMPARE(shortLabel->height(), label->height());
        const QRectF cell = layout->indexGeometry(0);
        const QRectF preview = layout->indexPreviewGeometry(0);
        auto *previewZone = panel->findChild<QQuickItem *>("galleryPreviewZone-0");
        auto *textZone = panel->findChild<QQuickItem *>("galleryGridTextZone-0");
        auto *cellZone = panel->findChild<QQuickItem *>("galleryCellZone-0");
        QVERIFY(previewZone && textZone && cellZone);
        QVERIFY(previewZone->isVisible() && textZone->isVisible());
        QVERIFY(qAbs(previewZone->width() - preview.width()) < 1 / view.devicePixelRatio());
        QVERIFY(qAbs(previewZone->height() - preview.height()) < 1 / view.devicePixelRatio());
        QCOMPARE(textZone->size(), label->size());
        QCOMPARE(textZone->mapToScene(QPointF()), label->mapToScene(QPointF()));
        QCOMPARE(cellZone->size(), label->parentItem()->size());
        const qreal verticalInset = ZoinGallery::PixelGrid::cellVerticalInset(
            cell.height(), layout->cellVerticalPadding(), view.devicePixelRatio());
        QCOMPARE(preview.top() - cell.top(), verticalInset);
        QVERIFY(label->height() >= label->implicitHeight() - 0.6);
        QVERIFY(label->y() + label->height() <= label->parentItem()->height());
        QVERIFY(label->parentItem()->height() - label->y() - label->height()
                <= verticalInset + 1 / view.devicePixelRatio());
        for (const int index : {0, 1}) {
            QQuickItem *leaf = panel->findChild<QQuickItem *>(
                QStringLiteral("galleryGridLabel-%1").arg(index));
            QVERIFY(leaf);
            const QPointF origin = leaf->mapToScene(QPointF());
            const qreal dpr = view.devicePixelRatio();
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.01);
            QCOMPARE(leaf->mapToScene(QPointF(1, 1)) - origin, QPointF(1, 1));
        }
        QTemporaryDir capture;
        QVERIFY(view.grabWindow().save(visualCapturePath(
            "gallery-grid-wrapped-labels.png", capture.filePath("grid.png"))));
        QFont largerFont = layout->iconLabelFont();
        largerFont.setPixelSize(24);
        layout->setIconLabelFont(largerFont);
        QTRY_VERIFY(layout->indexPreviewGeometry(0).height() < preview.height());
        QCOMPARE(layout->indexGeometry(0), cell);
        QTRY_VERIFY(!label->property("text").toString().isEmpty());
        QVERIFY(label->property("lineCount").toInt() <= 2);
        QVERIFY(label->property("text").toString().contains(QChar(0x2026)));
        QVERIFY(label->height() >= label->implicitHeight() - 0.6);
        runtime->shutdown();
    }

    void cachedSparseMetadataBatchSnapsWithoutGeometryAnimation() {
        constexpr int imageCount = 6;
        QVariantList catalog;
        catalog.reserve(imageCount);
        for (int row = 0; row < imageCount; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("cached-layout-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("cached-layout-%1.png").arg(row)},
                {QStringLiteral("localPath"),
                 QStringLiteral("/virtual/cache/layout-%1.png").arg(row)},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("mtimeNs"),
                 qint64(1'700'000'000'000'000'000LL + row)},
                {QStringLiteral("size"), qint64(4096 + row)},
            });
        }

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("cached-layout-batch"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("cachedLayoutSession"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), imageCount, 3000);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);

        auto metadataForRows = [&](const QList<int> &rows, bool cached) {
            QList<ImageInfo> infos;
            infos.reserve(rows.size());
            for (qsizetype position = 0; position < rows.size(); ++position) {
                const int row = rows.at(position);
                ImageFile *image = session->model()
                    ->data(session->model()->index(row, 0),
                           FileListModel::ImageFileRole)
                    .value<ImageFile *>();
                Q_ASSERT(image);
                ImageInfo info = image->info();
                info.imageSize = cached
                    ? QSize(480 + row * 120, 900 - row * 70)
                    : QSize(800 + row * 40, 600 + row * 30);
                info.isCached = cached;
                info.isLast = position == rows.size() - 1;
                info.requestNamespace = session->sessionId();
                infos.append(std::move(info));
            }
            return infos;
        };

        decodeManager->imagesInfoReady(
            metadataForRows({0, 1, 2, 3, 4, 5}, false));
        QTest::qWait(550);
        QCoreApplication::processEvents();

        QQuickItem *surface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(surface);
        QQuickItem *brick = surface->parentItem();
        QVERIFY(brick);
        auto *animation =
            brick->findChild<QParallelAnimationGroup *>();
        QVERIFY(!animation
                || animation->state() == QAbstractAnimation::Stopped);

        // Rows 0 and 2 form one sparse dataChanged range. Row 1 deliberately
        // retains valid, non-cached metadata; scanning the whole range used to
        // misclassify the cached batch and animate every visible brick for
        // 500 ms.
        decodeManager->imagesInfoReady(metadataForRows({0, 2}, true));
        QVERIFY(!animation
                || animation->state() == QAbstractAnimation::Stopped);
        const QRectF target = layout->indexGeometry(0).adjusted(
            0, layout->paddingTop(), 0, 0);
        const QRectF actual(brick->x(), brick->y(), brick->width(),
                            brick->height());
        QCOMPARE(actual.toRect(), target.toRect());

        runtime->shutdown();
    }

    void presentationSwitchInstantlyRevealsStableCurrentItem() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-mode-switch-reveal"));
        QVERIFY(session);
        constexpr int entryCount = 240;
        constexpr int selectedIndex = 137;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));
        session->setCurrentIndex(selectedIndex);

        QObject *panel = createPanel(
            view, session, QStringLiteral("modeSwitchSession"),
            QStringLiteral("icons"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QVERIFY(layout);
        QVERIFY(scrollAnimation);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Icons, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            indexIntersectsViewport(layout, selectedIndex), 3000);
        QVERIFY(!scrollAnimation->property("running").toBool());

        // Put the cursor at an unambiguous interior viewport Y. The old Icons
        // contentY addresses a completely different Grid row, but the cursor
        // itself should remain at this screen coordinate after rewrap.
        const QRectF initialIconGeometry =
            layout->indexGeometry(selectedIndex);
        constexpr qreal requestedViewportY = 80.0;
        layout->setContentY(initialIconGeometry.top() - requestedViewportY);
        session->setPanelScrollOffset(layout->contentY());
        const qreal iconCursorViewportY =
            layout->indexGeometry(selectedIndex).top() - layout->contentY();
        QVERIFY(qAbs(iconCursorViewportY - requestedViewportY) < 0.51);
        QQuickItem *const initialIconDelegate = layout->currentItem();
        QVERIFY(initialIconDelegate);
        // The old Icons contentY addresses a completely different Grid row.
        // Switching must not restore that raw number or animate toward the
        // selected item after the new mode has already painted.
        const qreal iconsContentY = layout->contentY();
        // Reproduce the host adapter's one transaction around mode, saved
        // density and chrome geometry. A same-mode zoom deliberately keeps
        // the leading viewport brick; the enclosing mode transaction owns
        // the stronger cross-presentation cursor anchor.
        QVERIFY(QMetaObject::invokeMethod(
            panel, "beginPresentationStateUpdate", Q_ARG(QVariant, true)));
        panel->setProperty("presentationMode", QStringLiteral("grid"));
        panel->setProperty("density", 176.0);
        QVERIFY(QMetaObject::invokeMethod(
            panel, "endPresentationStateUpdate", Q_ARG(QVariant, true)));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Grid, 3000);
        QCoreApplication::processEvents();
        const QRectF switchedGeometry = layout->indexGeometry(selectedIndex);
        QVERIFY2(indexIntersectsViewport(layout, selectedIndex),
                 qPrintable(QStringLiteral(
                     "selected=%1 geometry=(%2,%3 %4x%5) contentY=%6 "
                     "viewport=%7 contentHeight=%8 visibleCount=%9")
                     .arg(selectedIndex)
                     .arg(switchedGeometry.x()).arg(switchedGeometry.y())
                     .arg(switchedGeometry.width())
                     .arg(switchedGeometry.height())
                     .arg(layout->contentY()).arg(layout->height())
                     .arg(layout->contentHeight())
                     .arg(layout->visibleIndexes().size())));
        QVERIFY(!scrollAnimation->property("running").toBool());
        QVERIFY(qAbs(layout->contentY() - iconsContentY) > 0.5);
        const qreal gridCursorViewportY =
            layout->indexGeometry(selectedIndex).top() - layout->contentY();
        QVERIFY(qAbs(gridCursorViewportY - iconCursorViewportY) < 0.51);
        QCOMPARE(session->currentIndex(), selectedIndex);
        QCOMPARE(layout->currentIndex(), selectedIndex);
        QQuickItem *selectedDelegate = nullptr;
        for (QQuickItem *candidate :
             layout->findChildren<QQuickItem *>()) {
            if (candidate->isVisible()
                && candidate->property("viewIndex").toInt()
                       == selectedIndex) {
                selectedDelegate = candidate;
                break;
            }
        }
        QVERIFY(selectedDelegate);
        int activeGridSlots = 0;
        int hiddenOutgoingModeSlots = 0;
        for (BrickItem *slot : layout->findChildren<BrickItem *>()) {
            if (slot->isVisible()) {
                ++activeGridSlots;
                QCOMPARE(slot->property("mode").toString(),
                         QStringLiteral("grid"));
            }
            else if (slot->property("mode").toString()
                     == QStringLiteral("icons")) {
                ++hiddenOutgoingModeSlots;
            }
        }
        QVERIFY(activeGridSlots > 0);
        QCOMPARE(hiddenOutgoingModeSlots, 0);
        const auto delegateGeometry = [selectedDelegate] {
            return QRectF(selectedDelegate->x(), selectedDelegate->y(),
                          selectedDelegate->width(),
                          selectedDelegate->height());
        };
        QCOMPARE(delegateGeometry().toRect(),
                 layout->indexGeometry(selectedIndex).toRect());
        const QRectF settledGridGeometry = delegateGeometry();
        QTest::qWait(80);
        QCOMPARE(delegateGeometry(), settledGridGeometry);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(session->panelScrollOffset() - layout->contentY()) < 0.51,
            1000);

        const qreal gridContentY = layout->contentY();
        panel->setProperty("presentationMode", QStringLiteral("icons"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Icons, 3000);
        QCoreApplication::processEvents();
        QVERIFY(indexIntersectsViewport(layout, selectedIndex));
        QVERIFY(!scrollAnimation->property("running").toBool());
        QVERIFY(qAbs(layout->contentY() - gridContentY) > 0.5);
        const qreal restoredIconCursorViewportY =
            layout->indexGeometry(selectedIndex).top() - layout->contentY();
        QVERIFY(qAbs(restoredIconCursorViewportY
                     - gridCursorViewportY) < 0.51);
        QCOMPARE(session->currentIndex(), selectedIndex);
        QVERIFY(layout->currentItem());
    }

    void shiftRangeNavigationMatchesOriginalInEveryMode() {
        const QStringList modes = {
            QStringLiteral("masonry"), QStringLiteral("grid"),
            QStringLiteral("icons"), QStringLiteral("details"),
            QStringLiteral("columns")};
        const QList<Qt::Key> keys = {
            Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down,
            Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Home, Qt::Key_End};

        for (const QString &mode : modes) {
            QQuickView view;
            ZoinGallery::RuntimeOptions options;
            options.persistentCache = false;
            auto *runtime = ZoinGallery::GalleryRuntime::install(
                view.engine(), options);
            QVERIFY(runtime);
            auto *session = runtime->createExternalSession(
                QStringLiteral("shift-range-%1").arg(mode));
            QVERIFY(session);
            QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));
            session->setCurrentIndex(40);
            QObject *panel = createPanel(
                view, session, QStringLiteral("shiftRangeSession"), mode);
            QVERIFY(panel);
            auto *panelItem = qobject_cast<QQuickItem *>(panel);
            auto *layout = panel->findChild<MasonryLayout *>(
                QStringLiteral("galleryViewportItem"));
            QVERIFY(panelItem);
            QVERIFY(layout);
            QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 80, 3000);
            panelItem->forceActiveFocus();
            view.requestActivate();
            QSignalSpy transactionSpy(
                panel, SIGNAL(selectionTransactionRequested(
                    QVariant,QString,int)));
            QVERIFY(transactionSpy.isValid());
            qulonglong selectionRevision = 1;

            for (Qt::Key key : keys) {
                QVERIFY(session->applyExternalState(
                    session->entryIdAt(40), 40, {}, ++selectionRevision));
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                QVERIFY(QMetaObject::invokeMethod(
                    panel, "cancelCursorChromeTransition",
                    Qt::DirectConnection));
                transactionSpy.clear();

                QKeyEvent shiftPress(QEvent::KeyPress, Qt::Key_Shift,
                                     Qt::ShiftModifier);
                QCoreApplication::sendEvent(&view, &shiftPress);
                QKeyEvent keyPress(QEvent::KeyPress, key,
                                   Qt::ShiftModifier);
                QCoreApplication::sendEvent(&view, &keyPress);
                QVERIFY2(keyPress.isAccepted(), qPrintable(mode));
                QVERIFY2(session->currentIndex() != 40,
                         qPrintable(mode + QStringLiteral(" key %1")
                                              .arg(int(key))));
                QCOMPARE(transactionSpy.size(), 0);
                QVERIFY(panel->property(
                    "keyboardShiftSelectionActive").toBool());

                QKeyEvent keyRelease(QEvent::KeyRelease, key,
                                     Qt::ShiftModifier);
                QCoreApplication::sendEvent(&view, &keyRelease);
                QCOMPARE(transactionSpy.size(), 0);
                QKeyEvent shiftRelease(QEvent::KeyRelease, Qt::Key_Shift,
                                       Qt::NoModifier);
                QCoreApplication::sendEvent(&view, &shiftRelease);
                QCOMPARE(transactionSpy.size(), 1);
                const QList<QVariant> transaction =
                    transactionSpy.constFirst();
                const QVariantList changes = transaction.at(0).toList();
                QVERIFY(!changes.isEmpty());
                QStringList acknowledged;
                for (const QVariant &value : changes) {
                    const QVariantMap change = value.toMap();
                    QVERIFY(change.value(QStringLiteral("selected")).toBool());
                    acknowledged.push_back(
                        change.value(QStringLiteral("entryId")).toString());
                }
                QCOMPARE(transaction.at(1).toString(),
                         session->cursorEntryId());
                QCOMPARE(transaction.at(2).toInt(),
                         session->currentIndex());
                QVERIFY(!panel->property(
                    "keyboardShiftSelectionActive").toBool());
                QVERIFY(session->applyExternalState(
                    session->cursorEntryId(), session->currentIndex(),
                    acknowledged, ++selectionRevision));
            }
        }
    }

    void shiftRangeNavigationRemovesWhenAnchorIsSelectedInEveryMode() {
        const QStringList modes = {
            QStringLiteral("masonry"), QStringLiteral("grid"),
            QStringLiteral("icons"), QStringLiteral("details"),
            QStringLiteral("columns")};
        const QList<Qt::Key> keys = {
            Qt::Key_Left, Qt::Key_Right, Qt::Key_Up, Qt::Key_Down,
            Qt::Key_PageUp, Qt::Key_PageDown, Qt::Key_Home, Qt::Key_End};

        for (const QString &mode : modes) {
            QQuickView view;
            ZoinGallery::RuntimeOptions options;
            options.persistentCache = false;
            auto *runtime = ZoinGallery::GalleryRuntime::install(
                view.engine(), options);
            QVERIFY(runtime);
            auto *session = runtime->createExternalSession(
                QStringLiteral("shift-remove-range-%1").arg(mode));
            QVERIFY(session);
            QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));
            QObject *panel = createPanel(
                view, session, QStringLiteral("shiftRemoveRangeSession"), mode);
            QVERIFY(panel);
            auto *panelItem = qobject_cast<QQuickItem *>(panel);
            auto *layout = panel->findChild<MasonryLayout *>(
                QStringLiteral("galleryViewportItem"));
            QVERIFY(panelItem);
            QVERIFY(layout);
            QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 80, 3000);
            panelItem->forceActiveFocus();
            view.requestActivate();
            QSignalSpy transactionSpy(
                panel, SIGNAL(selectionTransactionRequested(
                    QVariant,QString,int)));
            QVERIFY(transactionSpy.isValid());

            qulonglong selectionRevision = 1;
            const QString anchorId = session->entryIdAt(40);
            QVERIFY(!anchorId.isEmpty());
            for (Qt::Key key : keys) {
                // A selected anchor fixes this gesture to removal, including
                // when the cursor crosses rows that are not selected.
                QVERIFY(session->applyExternalState(
                    anchorId, 40, QStringList{anchorId},
                    ++selectionRevision));
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                QVERIFY(QMetaObject::invokeMethod(
                    panel, "cancelCursorChromeTransition",
                    Qt::DirectConnection));
                transactionSpy.clear();

                QKeyEvent shiftPress(QEvent::KeyPress, Qt::Key_Shift,
                                     Qt::ShiftModifier);
                QCoreApplication::sendEvent(&view, &shiftPress);
                QKeyEvent keyPress(QEvent::KeyPress, key,
                                   Qt::ShiftModifier);
                QCoreApplication::sendEvent(&view, &keyPress);
                QVERIFY2(keyPress.isAccepted(), qPrintable(mode));
                QVERIFY2(session->currentIndex() != 40,
                         qPrintable(mode + QStringLiteral(" key %1")
                                              .arg(int(key))));
                QCOMPARE(transactionSpy.size(), 0);
                QVERIFY(panel->property(
                    "keyboardShiftSelectionActive").toBool());
                QVERIFY(!panel->property(
                    "keyboardShiftSelectionAdds").toBool());

                QVariant anchorSelected;
                QVERIFY(QMetaObject::invokeMethod(
                    panel, "effectiveEntrySelected", Qt::DirectConnection,
                    Q_RETURN_ARG(QVariant, anchorSelected),
                    Q_ARG(QVariant, anchorId),
                    Q_ARG(QVariant, true)));
                QVERIFY2(!anchorSelected.toBool(), qPrintable(mode));
                // Moving onto an unselected target must not change the mode
                // while Shift is still held.
                QCoreApplication::sendEvent(&view, &keyPress);
                QVERIFY(!panel->property("keyboardShiftSelectionAdds").toBool());


                QKeyEvent keyRelease(QEvent::KeyRelease, key,
                                     Qt::ShiftModifier);
                QCoreApplication::sendEvent(&view, &keyRelease);
                QCOMPARE(transactionSpy.size(), 0);
                QKeyEvent shiftRelease(QEvent::KeyRelease, Qt::Key_Shift,
                                       Qt::NoModifier);
                QCoreApplication::sendEvent(&view, &shiftRelease);
                QVERIFY(!panel->property(
                    "keyboardShiftSelectionActive").toBool());
                QCOMPARE(transactionSpy.size(), 1);
                const QVariantList changes = transactionSpy.constFirst().at(0).toList();
                QCOMPARE(changes.size(), 1);
                QCOMPARE(changes.first().toMap().value("entryId").toString(), anchorId);
                QVERIFY(!changes.first().toMap().value("selected").toBool());
                const QStringList acknowledged;
                QVERIFY(session->applyExternalState(
                    session->cursorEntryId(), session->currentIndex(),
                    acknowledged,
                    ++selectionRevision));
                // A new physical Shift press starts a fresh gesture.
                QCoreApplication::sendEvent(&view, &shiftPress);
                QVERIFY(panel->property("keyboardShiftSelectionAdds").toBool());
                QCoreApplication::sendEvent(&view, &shiftRelease);
            }
        }
    }

    void heldInsertPreviewsEveryVisitedRowAndCommitsOnceInEveryMode_data() {
        QTest::addColumn<bool>("liveUpdates");
        QTest::newRow("deferred") << false;
        QTest::newRow("live") << true;
    }

    void heldInsertPreviewsEveryVisitedRowAndCommitsOnceInEveryMode() {
        QFETCH(bool, liveUpdates);
        const QStringList modes = {
            QStringLiteral("masonry"), QStringLiteral("grid"),
            QStringLiteral("icons"), QStringLiteral("details"),
            QStringLiteral("columns")};

        for (const QString &mode : modes) {
            QQuickView view;
            ZoinGallery::RuntimeOptions options;
            options.persistentCache = false;
            auto *runtime = ZoinGallery::GalleryRuntime::install(
                view.engine(), options);
            QVERIFY(runtime);
            auto *session = runtime->createExternalSession(
                QStringLiteral("held-insert-%1").arg(mode));
            QVERIFY(session);
            QVERIFY(session->applyExternalCatalog(plainCatalog(12), 1));
            session->setCurrentIndex(1);
            QObject *panel = createPanel(
                view, session, QStringLiteral("heldInsertSession"), mode);
            QVERIFY(panel);
            QVERIFY(panel->setProperty("liveSelectionUpdates", liveUpdates));
            auto *panelItem = qobject_cast<QQuickItem *>(panel);
            auto *layout = panel->findChild<MasonryLayout *>(
                QStringLiteral("galleryViewportItem"));
            QVERIFY(panelItem);
            QVERIFY(layout);
            QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 12, 3000);
            panelItem->forceActiveFocus();
            view.requestActivate();

            QSignalSpy immediateSelectionSpy(
                panel, SIGNAL(selectionRequested(QString,QVariant)));
            QSignalSpy transactionSpy(
                panel, SIGNAL(selectionTransactionRequested(
                    QVariant,QString,int)));
            QSignalSpy cursorSpy(
                panel, SIGNAL(cursorRequested(QString,int,bool)));
            QVERIFY(immediateSelectionSpy.isValid());
            QVERIFY(transactionSpy.isValid());
            QVERIFY(cursorSpy.isValid());

            const auto sendInsertPress = [&](bool autoRepeat) {
                QKeyEvent event(QEvent::KeyPress, Qt::Key_Insert,
                                Qt::NoModifier, QString(), autoRepeat, 1);
                QCoreApplication::sendEvent(&view, &event);
                QVERIFY(event.isAccepted());
            };
            sendInsertPress(false);
            QCOMPARE(session->currentIndex(), 2);
            for (int repeat = 0; repeat < 4; ++repeat) {
                QKeyEvent repeatRelease(
                    QEvent::KeyRelease, Qt::Key_Insert, Qt::NoModifier,
                    QString(), true, 1);
                QCoreApplication::sendEvent(&view, &repeatRelease);
                sendInsertPress(true);
                QCOMPARE(session->currentIndex(), 3 + repeat);
            }
            QCOMPARE(immediateSelectionSpy.size(), 0);
            QCOMPARE(transactionSpy.size(), 0);
            QVERIFY(panel->property("keyboardToggleSelectionActive").toBool());
            for (const QList<QVariant> &request : std::as_const(cursorSpy))
                QVERIFY(request.at(2).toBool());

            if (liveUpdates) {
                QTRY_COMPARE_WITH_TIMEOUT(transactionSpy.size(), 1, 250);
                QVERIFY(panel->property("keyboardToggleSelectionActive").toBool());
            }
            QKeyEvent release(QEvent::KeyRelease, Qt::Key_Insert,
                              Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &release);
            QVERIFY(release.isAccepted());
            QVERIFY(!panel->property(
                "keyboardToggleSelectionActive").toBool());
            QCOMPARE(transactionSpy.size(), 1);
            QCOMPARE(immediateSelectionSpy.size(), 0);

            const QList<QVariant> transaction = transactionSpy.constFirst();
            const QVariantList changes = transaction.at(0).toList();
            QCOMPARE(changes.size(), 5);
            QSet<QString> changedIds;
            for (const QVariant &value : changes) {
                const QVariantMap change = value.toMap();
                QVERIFY(change.value(QStringLiteral("selected")).toBool());
                changedIds.insert(
                    change.value(QStringLiteral("entryId")).toString());
            }
            for (int index = 1; index <= 5; ++index)
                QVERIFY(changedIds.contains(session->entryIdAt(index)));
            QCOMPARE(transaction.at(1).toString(), session->entryIdAt(6));
            QCOMPARE(transaction.at(2).toInt(), 6);
            for (const QList<QVariant> &request : std::as_const(cursorSpy))
                QVERIFY(request.at(2).toBool());
        }
    }

    void masonryVerticalNavigationRetainsOriginalHorizontalAnchor() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        // At the test viewport/density these aspect ratios deterministically
        // wrap as four square tiles, one full-width panorama, then two square
        // tiles. A final panorama only closes/justifies that third row. The
        // first panorama is the important trap: using its center for the
        // second Down would lose the fourth-column anchor selected above it.
        const QList<QSize> sizes{
            QSize(200, 200), QSize(200, 200), QSize(200, 200),
            QSize(200, 200), QSize(1400, 200),
            QSize(200, 200), QSize(200, 200), QSize(1400, 200),
        };
        QVariantList catalog;
        for (int index = 0; index < sizes.size(); ++index) {
            const QString path = directory.filePath(
                QStringLiteral("anchor-%1.png").arg(index));
            QImage image(sizes.at(index), QImage::Format_RGB32);
            image.fill(QColor::fromHsv((index * 47) % 360, 180, 210));
            QVERIFY(image.save(path));
            catalog.append(catalogEntry(index, path));
        }

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("masonry-horizontal-anchor"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        session->setCurrentIndex(2);

        QObject *panel = createPanel(
            view, session, QStringLiteral("anchorSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        layout->setDensity(150);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), sizes.size(), 5000);
        for (int index = 0; index < sizes.size(); ++index) {
            QTRY_COMPARE_WITH_TIMEOUT(layout->indexOriginalSize(index),
                                      sizes.at(index), 10000);
        }

        const auto sameRow = [&](int left, int right) {
            return qAbs(layout->indexGeometry(left).y() -
                        layout->indexGeometry(right).y()) <= 0.51;
        };
        QTRY_VERIFY_WITH_TIMEOUT(sameRow(0, 1) && sameRow(1, 2) &&
                                 sameRow(2, 3), 5000);
        QVERIFY(layout->indexGeometry(4).y() >
                layout->indexGeometry(3).y() + 0.51);
        QVERIFY(layout->indexGeometry(5).y() >
                layout->indexGeometry(4).y() + 0.51);
        QVERIFY(sameRow(5, 6));

        // contentHeight used to be an int.  Keep Masonry's terminal endpoint
        // truncated exactly as before while Details alone opts into qreal row
        // phase and extent.
        const QRectF lastGeometry = layout->indexGeometry(sizes.size() - 1);
        QVERIFY(lastGeometry.isValid() && !lastGeometry.isEmpty());
        QCOMPARE(layout->contentHeight(), qreal(static_cast<int>(
            lastGeometry.y() + lastGeometry.height())));

        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());
        const auto sendKey = [&](Qt::Key key) {
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &press);
            QVERIFY(press.isAccepted());
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &release);
        };

        // Explicit horizontal movement selects the fourth tile and establishes
        // the anchor that both following vertical moves must retain.
        sendKey(Qt::Key_Right);
        QCOMPARE(session->currentIndex(), 3);
        const qreal anchorX = panel->property("currentItemCenterX").toReal();
        QVERIFY(qAbs(anchorX - layout->indexGeometry(3).center().x()) <= 0.51);

        sendKey(Qt::Key_Down);
        QCOMPARE(session->currentIndex(), 4);
        QCOMPARE(panel->property("currentItemCenterX").toReal(), anchorX);

        sendKey(Qt::Key_Down);
        QCOMPARE(session->currentIndex(), 6);
        QCOMPARE(panel->property("currentItemCenterX").toReal(), anchorX);
    }

    void masonryPageNavigationMatchesStandaloneAnchorsAndEdges() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("masonry-page-parity"));
        QVERIFY(session);

        // Twenty-nine complete four-item rows plus one final leftmost tile.
        // The missing rightmost tile gives PageDown the same deterministic
        // indexAt() miss/final-index fallback exercised by MasonryMode.
        constexpr int entryCount = 117;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));
        session->setCurrentIndex(2);

        QObject *panel = createPanel(
            view, session, QStringLiteral("pageParitySession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QObject *animation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QObject *chromeAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryCursorChromeGeometryAnimation"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        QVERIFY(animation);
        QVERIFY(chromeAnimation);
        layout->setDensity(150);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->contentHeight() > layout->height() * 4,
                                 5000);

        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());
        QSignalSpy cursorSpy(panel, SIGNAL(cursorRequested(QString,int,bool)));
        QSignalSpy transactionSpy(
            panel, SIGNAL(selectionTransactionRequested(
                QVariant,QString,int)));
        QVERIFY(cursorSpy.isValid());
        QVERIFY(transactionSpy.isValid());

        const auto finalCommitCount = [&]() {
            int count = 0;
            for (const QList<QVariant> &arguments : cursorSpy) {
                if (!arguments.at(2).toBool()) {
                    ++count;
                }
            }
            return count;
        };
        const auto sendPress = [&](Qt::Key key,
                                   Qt::KeyboardModifiers modifiers =
                                       Qt::NoModifier,
                                   bool autoRepeat = false) {
            QKeyEvent event(QEvent::KeyPress, key, modifiers, QString(),
                            autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto sendRelease = [&](Qt::Key key,
                                     Qt::KeyboardModifiers modifiers =
                                         Qt::NoModifier) {
            QKeyEvent event(QEvent::KeyRelease, key, modifiers);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto waitForScrollAndCommit = [&]() {
            QTRY_VERIFY_WITH_TIMEOUT(
                !animation->property("running").toBool(), 1000);
            QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);
        };

        layout->setContentY(0);
        QCoreApplication::processEvents();
        // Horizontal movement adopts both anchors exactly like
        // MasonryMode.setCurrentIndex(..., false, false).
        sendPress(Qt::Key_Right);
        sendRelease(Qt::Key_Right);
        QCOMPARE(session->currentIndex(), 3);
        cursorSpy.clear();
        const qreal anchorX = panel->property("currentItemCenterX").toReal();
        const qreal anchorY = panel->property("currentItemCenterY").toReal();
        QVERIFY(qAbs(anchorX - layout->indexGeometry(3).center().x()) <= 0.51);
        QVERIFY(qAbs(anchorY - layout->indexGeometry(3).center().y()) <= 0.51);

        // An interior page retains both physical anchors and chooses the real
        // Masonry row boundary nearest seven eighths of a page. Native repeats
        // start from animation.to rather than an intermediate rendered frame.
        const qreal deltaY = layout->height() - layout->height() / 8.0;
        const qreal maximum = qMax<qreal>(
            0, layout->contentHeight() - layout->height());
        const QVariantMap firstPlan = layout->masonryPagePlan(
            3, anchorX, anchorY, 0,
            std::numeric_limits<qreal>::quiet_NaN(), 1, deltaY);
        QVERIFY(firstPlan.value(QStringLiteral("valid")).toBool());
        const qreal rowViewportY =
            firstPlan.value(QStringLiteral("rowViewportY")).toReal();
        const qreal expectedScroll =
            firstPlan.value(QStringLiteral("contentY")).toReal();
        const int expectedIndex =
            firstPlan.value(QStringLiteral("targetIndex")).toInt();
        QVERIFY(expectedIndex > 3 && expectedIndex < entryCount - 1);
        sendPress(Qt::Key_PageDown);
        QCOMPARE(session->currentIndex(), expectedIndex);
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                     anchorX) <= 0.01);
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() -
                     anchorY) <= 0.01);
        QCOMPARE(animation->property("duration").toInt(), 150);
        QVERIFY(animation->property("running").toBool());
        QVERIFY(qAbs(animation->property("to").toReal() - expectedScroll)
                <= 0.51);
        QCOMPARE(finalCommitCount(), 0);
        const QVariantMap repeatedPlan = layout->masonryPagePlan(
            expectedIndex, anchorX, anchorY, expectedScroll,
            rowViewportY, 1, deltaY);
        QVERIFY(repeatedPlan.value(QStringLiteral("valid")).toBool());
        const qreal repeatedScroll =
            repeatedPlan.value(QStringLiteral("contentY")).toReal();
        const int repeatedIndex =
            repeatedPlan.value(QStringLiteral("targetIndex")).toInt();
        QVERIFY(repeatedIndex > expectedIndex);
        QVERIFY(repeatedIndex < entryCount - 1);
        sendPress(Qt::Key_PageDown, Qt::NoModifier, true);
        QCOMPARE(session->currentIndex(), repeatedIndex);
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                     anchorX) <= 0.01);
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() -
                     anchorY) <= 0.01);
        QVERIFY(qAbs(animation->property("to").toReal() - repeatedScroll)
                <= 0.51);
        QCOMPARE(finalCommitCount(), 0);
        sendRelease(Qt::Key_PageDown);
        QCOMPARE(finalCommitCount(), 0);
        waitForScrollAndCommit();
        QVERIFY(qAbs(layout->contentY() - repeatedScroll) <= 0.51);

        // Shift keeps the same page geometry and paints its range locally.
        // Selection and cursor are committed atomically on physical Shift
        // release, never once per autorepeat.
        cursorSpy.clear();
        transactionSpy.clear();
        const int selectedBeforeShift = session->currentIndex();
        const qreal beforeShiftX =
            panel->property("currentItemCenterX").toReal();
        const qreal beforeShiftY =
            panel->property("currentItemCenterY").toReal();
        sendPress(Qt::Key_PageDown, Qt::ShiftModifier);
        QVERIFY(session->currentIndex() > selectedBeforeShift);
        QCOMPARE(transactionSpy.size(), 0);
        QCOMPARE(finalCommitCount(), 0);
        sendPress(Qt::Key_PageDown, Qt::ShiftModifier, true);
        QCOMPARE(transactionSpy.size(), 0);
        QCOMPARE(finalCommitCount(), 0);
        sendRelease(Qt::Key_PageDown, Qt::ShiftModifier);
        QCOMPARE(transactionSpy.size(), 0);
        sendRelease(Qt::Key_Shift);
        QCOMPARE(transactionSpy.size(), 1);
        const QList<QVariant> transaction = transactionSpy.constFirst();
        const QVariantList changes = transaction.at(0).toList();
        QVERIFY(changes.size() >= 2);
        QVERIFY(std::any_of(
            changes.cbegin(), changes.cend(), [&](const QVariant &value) {
                const QVariantMap change = value.toMap();
                return change.value(QStringLiteral("entryId")).toString()
                           == QStringLiteral("layout-entry-%1")
                                  .arg(selectedBeforeShift)
                    && change.value(QStringLiteral("selected")).toBool();
            }));
        QCOMPARE(transaction.at(1).toString(), session->cursorEntryId());
        QCOMPARE(transaction.at(2).toInt(), session->currentIndex());
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                     beforeShiftX) <= 0.01);
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() -
                     beforeShiftY) <= 0.01);
        QCOMPARE(finalCommitCount(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !animation->property("running").toBool(), 1000);
        QCOMPARE(finalCommitCount(), 0);

        // Scrolling alone does not change the cursor anchors. From a viewport
        // near the bottom the first probe still lands in the last complete row
        // at the retained X. Once that row is current, a second PageDown uses
        // standalone's same-item terminal fallback: the right-column probe
        // misses the partial final row, so the last item is selected and its
        // center becomes the new anchor.
        cursorSpy.clear();
        const qreal retainedX =
            panel->property("currentItemCenterX").toReal();
        layout->setContentY(qMax<qreal>(0, maximum - deltaY / 2));
        QCoreApplication::processEvents();
        QCOMPARE(panel->property("currentItemCenterX").toReal(), retainedX);
        sendPress(Qt::Key_PageDown);
        const int lastCompleteRowIndex = session->currentIndex();
        QVERIFY(lastCompleteRowIndex > 0);
        QVERIFY(lastCompleteRowIndex < entryCount - 1);
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                     retainedX) <= 0.01);
        sendRelease(Qt::Key_PageDown);
        waitForScrollAndCommit();
        cursorSpy.clear();
        sendPress(Qt::Key_PageDown);
        QCOMPARE(session->currentIndex(), entryCount - 1);
        const int requestsAtTerminal = cursorSpy.size();
        sendPress(Qt::Key_PageDown, Qt::NoModifier, true);
        QCOMPARE(session->currentIndex(), entryCount - 1);
        QCOMPARE(cursorSpy.size(), requestsAtTerminal + 1);
        QVERIFY(cursorSpy.constLast().at(2).toBool());
        const QRectF lastGeometry = layout->indexGeometry(entryCount - 1);
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                     lastGeometry.center().x()) <= 0.51);
        const qreal plannedBottom = animation->property("running").toBool()
            ? animation->property("to").toReal() : layout->contentY();
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() -
                     (lastGeometry.center().y() - plannedBottom)) <= 0.51);
        sendRelease(Qt::Key_PageDown);
        waitForScrollAndCommit();
        QVERIFY(qAbs(layout->contentY() - maximum) <= 0.51);

        // At the top, PageUp's same-item fallback probes y=1 and deliberately
        // adopts the first item rather than retaining an obsolete page anchor.
        cursorSpy.clear();
        session->setCurrentIndex(0);
        QTRY_COMPARE(layout->currentIndex(), 0);
        layout->setContentY(0);
        QCoreApplication::processEvents();
        for (int index = 0; index < 4; ++index) {
            sendPress(Qt::Key_Right);
            sendRelease(Qt::Key_Right);
        }
        QCOMPARE(session->currentIndex(), 4);
        cursorSpy.clear();
        sendPress(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), 0);
        const QRectF firstGeometry = layout->indexGeometry(0);
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                     firstGeometry.center().x()) <= 0.51);
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() -
                     firstGeometry.center().y()) <= 0.51);
        sendRelease(Qt::Key_PageUp);
        QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);

        runtime->shutdown();
    }

    void masonryShortCatalogPagesBetweenTerminalItemsWithoutScrollHistory() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("masonry-short-terminal-pages"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(4), 1));
        session->setCurrentIndex(1);

        QObject *panel = createPanel(
            view, session, QStringLiteral("shortPageSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        layout->setDensity(150);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 4, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->contentHeight() > 0, 5000);
        QVERIFY2(layout->contentHeight() <= layout->height(),
                 qPrintable(QStringLiteral("short catalog unexpectedly scrolls: %1 > %2")
                                .arg(layout->contentHeight())
                                .arg(layout->height())));
        QCOMPARE(layout->contentY(), 0.0);

        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());
        const auto clickPage = [&](Qt::Key key) {
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &press);
            QVERIFY(press.isAccepted());
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &release);
            QVERIFY(release.isAccepted());
        };

        // With no scrollable viewport, Page keys retain the original terminal
        // semantics. The cursor-only PageUp must not create a reversible page
        // history node that turns the following PageDown into 0 -> 1.
        clickPage(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), 0);
        QCOMPARE(layout->contentY(), 0.0);
        clickPage(Qt::Key_PageDown);
        QCOMPARE(session->currentIndex(), 3);
        QCOMPARE(layout->contentY(), 0.0);
        clickPage(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), 0);
        QCOMPARE(layout->contentY(), 0.0);

        runtime->shutdown();
    }

    void masonryPageNavigationAlignsVariableRowBands() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("masonry-variable-page-bands"));
        QVERIFY(session);

        constexpr int entryCount = 180;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));
        const QList<QSize> aspectCycle{
            QSize(1800, 180), QSize(220, 900), QSize(640, 640),
            QSize(1200, 320), QSize(260, 1000), QSize(900, 500),
            QSize(1600, 260), QSize(480, 900), QSize(700, 700),
            QSize(1100, 240), QSize(300, 1200), QSize(800, 460),
        };
        for (int index = 0; index < entryCount; ++index) {
            auto *image = session->model()
                ->data(session->model()->index(index, 0),
                       FileListModel::ImageFileRole)
                .value<ImageFile *>();
            QVERIFY(image);
            image->setFullSize(aspectCycle.at(index % aspectCycle.size()));
        }
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("variableBandSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QObject *animation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QObject *chromeAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryCursorChromeGeometryAnimation"));
        QVERIFY(panelItem && layout && animation && chromeAnimation);
        panelItem->setWidth(711.5);
        panelItem->setHeight(433.25);
        layout->setDensity(142);
        layout->setSpacing(9);
        layout->setPaddingTop(3.25);
        layout->setPaddingBottom(2.5);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->layoutBands().size() > 25, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->contentHeight() > layout->height() * 6, 5000);
        // Width changes schedule one bounded thumbnail-tier refresh. Let its
        // deliberate layoutReset complete before starting a paging sequence.
        QTest::qWait(400);
        QCoreApplication::processEvents();

        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());

        const auto sendPress = [&](Qt::Key key, bool autoRepeat = false) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier,
                            QString(), autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto sendRelease = [&](Qt::Key key,
                                     bool autoRepeat = false) {
            QKeyEvent event(QEvent::KeyRelease, key, Qt::NoModifier,
                            QString(), autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto waitSettled = [&]() {
            QTRY_VERIFY_WITH_TIMEOUT(
                !animation->property("running").toBool() &&
                    !chromeAnimation->property("running").toBool(), 1500);
            QTRY_VERIFY_WITH_TIMEOUT(
                !panel->property("cursorChromeTransitionActive").toBool(),
                1500);
        };
        const auto setFixture = [&](qreal contentY, int index) {
            session->setCurrentIndex(index);
            QCoreApplication::processEvents();
            QVERIFY(QMetaObject::invokeMethod(
                panel, "setPanelContentY", Qt::DirectConnection,
                Q_ARG(QVariant, QVariant(contentY)),
                Q_ARG(QVariant, QVariant(false))));
            panel->setProperty("pendingVisualCursorIndex", -1);
            panel->setProperty("visualCursorIndex", index);
            QVERIFY(QMetaObject::invokeMethod(
                panel, "resetCurrentItemCenter", Qt::DirectConnection,
                Q_ARG(QVariant, QVariant(index))));
            QCoreApplication::processEvents();
        };
        const auto bandMap = [layout](int bandIndex) {
            return layout->layoutBands().at(bandIndex).toMap();
        };
        const auto firstIndexInBand = [&](int bandIndex) {
            const QVariantList indexes =
                bandMap(bandIndex).value(QStringLiteral("indexes")).toList();
            return indexes.at(indexes.size() / 2).toInt();
        };

        // Align the first actual row top with viewport y=0. The selected
        // destination is the strict later row whose boundary displacement is
        // nearest the established 7/8-page pace, and that row top must also
        // land at exactly viewport y=0.
        const QVariantMap firstBand = bandMap(0);
        const qreal startY = firstBand.value(QStringLiteral("top")).toReal();
        const int startIndex = firstIndexInBand(0);
        setFixture(startY, startIndex);
        const qreal anchorX = panel->property("currentItemCenterX").toReal();
        const qreal anchorY = panel->property("currentItemCenterY").toReal();
        const qreal nominalDistance = layout->height() * 7.0 / 8.0;
        const QVariantMap firstPlan = layout->masonryPagePlan(
            startIndex, anchorX, anchorY, startY,
            std::numeric_limits<qreal>::quiet_NaN(), 1,
            nominalDistance);
        QVERIFY(firstPlan.value(QStringLiteral("valid")).toBool());
        QCOMPARE(firstPlan.value(QStringLiteral("rowViewportY")).toReal(),
                 0.0);
        const int targetBand =
            firstPlan.value(QStringLiteral("targetBandIndex")).toInt();
        QVERIFY(targetBand > 0);
        const qreal targetBandTop =
            firstPlan.value(QStringLiteral("targetBandTop")).toReal();
        const qreal plannedDown =
            firstPlan.value(QStringLiteral("contentY")).toReal();
        QVERIFY(qAbs(targetBandTop - plannedDown) < 1e-6);
        const qreal chosenError =
            qAbs((targetBandTop - startY) - nominalDistance);
        for (int band = 1; band < layout->layoutBands().size(); ++band) {
            const qreal candidateTop =
                bandMap(band).value(QStringLiteral("top")).toReal();
            QVERIFY(chosenError <=
                    qAbs((candidateTop - startY) - nominalDistance) + 1e-6);
        }

        sendPress(Qt::Key_PageDown);
        QCOMPARE(session->currentIndex(),
                 firstPlan.value(QStringLiteral("targetIndex")).toInt());
        QVERIFY(qAbs(animation->property("to").toReal() - plannedDown) < 1e-6);
        QVERIFY(qAbs(panel->property("masonryPageRowViewportY").toReal())
                < 1e-6);
        sendRelease(Qt::Key_PageDown);
        waitSettled();

        // Reciprocal page nodes, rather than a fresh nearest-row search, make
        // variable-height rows exactly reversible.
        sendPress(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), startIndex);
        QVERIFY(qAbs(animation->property("to").toReal() - startY) < 1e-6);
        sendRelease(Qt::Key_PageUp);
        waitSettled();
        QVERIFY(qAbs(layout->contentY() - startY) < 1e-6);
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() - anchorX)
                < 1e-6);
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() - anchorY)
                < 1e-6);

        // Held repeats always start from the prior animation destination.
        // Reversing the same number of repeats restores every exact node and
        // cannot accumulate variable-row phase drift.
        setFixture(startY, startIndex);
        QList<qreal> downDestinations;
        for (int page = 0; page < 3; ++page) {
            sendPress(Qt::Key_PageDown, page > 0);
            const qreal destination =
                animation->property("to").toReal();
            QVERIFY(downDestinations.isEmpty() ||
                    destination > downDestinations.constLast());
            downDestinations.append(destination);
        }
        sendRelease(Qt::Key_PageDown);
        waitSettled();
        for (int page = 0; page < 3; ++page) {
            sendPress(Qt::Key_PageUp, page > 0);
        }
        sendRelease(Qt::Key_PageUp);
        waitSettled();
        QCOMPARE(session->currentIndex(), startIndex);
        QVERIFY(qAbs(layout->contentY() - startY) < 1e-6);

        // Reflow invalidates exact band coordinates even when contentHeight is
        // coincidentally unchanged. A live Page animation is stopped against
        // the new revision and the next sequence re-anchors to new row tops.
        setFixture(startY, startIndex);
        const quint64 revisionBeforeResize = layout->layoutRevision();
        sendPress(Qt::Key_PageDown);
        QVERIFY(animation->property("running").toBool());
        panelItem->setWidth(panelItem->width() + 83.75);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->layoutRevision() > revisionBeforeResize, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!animation->property("running").toBool(),
                                 1000);
        QCOMPARE(panel->property("masonryPageOrdinal").toInt(), 0);
        QVERIFY(!std::isfinite(
            panel->property("masonryPageRowViewportY").toReal()));
        waitSettled();
        QTest::qWait(400);
        QCoreApplication::processEvents();

        const QVariantMap resizedFirstBand = bandMap(0);
        const qreal resizedStartY =
            resizedFirstBand.value(QStringLiteral("top")).toReal();
        const int resizedStartIndex = firstIndexInBand(0);
        setFixture(resizedStartY, resizedStartIndex);
        sendPress(Qt::Key_PageDown);
        const qreal resizedDownY = animation->property("to").toReal();
        QVERIFY(resizedDownY > resizedStartY);
        sendRelease(Qt::Key_PageDown);
        waitSettled();
        sendPress(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), resizedStartIndex);
        QVERIFY(qAbs(animation->property("to").toReal() - resizedStartY)
                < 1e-6);
        sendRelease(Qt::Key_PageUp);
        waitSettled();

        // Masonry's intentionally truncated contentHeight generally creates
        // an off-band maximum. The terminal node is explicit and reciprocal:
        // PageUp restores the exact pre-clamp viewport and cursor.
        const qreal maximum = qMax<qreal>(
            0, layout->contentHeight() - layout->height());
        const qreal beforeTerminalY = qMax<qreal>(0, maximum - 1.0);
        int beforeTerminalIndex = layout->indexAt(
            layout->width() / 2, beforeTerminalY + layout->height() / 2);
        if (beforeTerminalIndex < 0) {
            beforeTerminalIndex = layout->visibleIndexes().isEmpty()
                ? 0 : layout->visibleIndexes().constLast().toInt();
        }
        setFixture(beforeTerminalY, beforeTerminalIndex);
        const qreal terminalAnchorX =
            panel->property("currentItemCenterX").toReal();
        const qreal terminalAnchorY =
            panel->property("currentItemCenterY").toReal();
        sendPress(Qt::Key_PageDown);
        QVERIFY(qAbs(animation->property("to").toReal() - maximum) < 1e-6);
        sendRelease(Qt::Key_PageDown);
        waitSettled();
        sendPress(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), beforeTerminalIndex);
        QVERIFY(qAbs(animation->property("to").toReal()
                     - beforeTerminalY) < 1e-6);
        sendRelease(Qt::Key_PageUp);
        waitSettled();
        QVERIFY(qAbs(panel->property("currentItemCenterX").toReal()
                     - terminalAnchorX) < 1e-6);
        QVERIFY(qAbs(panel->property("currentItemCenterY").toReal()
                     - terminalAnchorY) < 1e-6);

        runtime->shutdown();
    }

    void navigationCommitsAfterBoundaryScroll() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-repeat-scroll"));
        QVERIFY(session);
        constexpr int entryCount = 240;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("repeatScrollSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QObject *animation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QObject *chromeAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryCursorChromeGeometryAnimation"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        QVERIFY(animation);
        QVERIFY(chromeAnimation);
        QSignalSpy cursorSpy(panel, SIGNAL(cursorRequested(QString,int,bool)));
        QVERIFY(cursorSpy.isValid());
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->height() > 100, 5000);
        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());

        const auto stopAnimation = [&]() {
            QVERIFY(QMetaObject::invokeMethod(
                panel, "cancelCursorChromeTransition", Qt::DirectConnection));
            QVERIFY(QMetaObject::invokeMethod(
                animation, "stop", Qt::DirectConnection));
            QCoreApplication::processEvents();
        };
        const auto sendPress = [&](Qt::Key key, bool autoRepeat) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier,
                            QString(), autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto sendRelease = [&](Qt::Key key, bool autoRepeat = false) {
            QKeyEvent event(QEvent::KeyRelease, key, Qt::NoModifier,
                            QString(), autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
        };
        const auto finalCommitCount = [&]() {
            int count = 0;
            for (const QList<QVariant> &arguments : cursorSpy) {
                if (!arguments.at(2).toBool()) {
                    ++count;
                }
            }
            return count;
        };
        const auto boundaryIndex = [&](MasonryLayout::NavigationDirection direction) {
            const qreal top = layout->contentY();
            const qreal bottom = top + layout->height();
            const QVariantList visible = layout->visibleIndexes();
            for (const QVariant &value : visible) {
                const int index = value.toInt();
                const int target = layout->neighborIndex(index, direction);
                if (target == index) {
                    continue;
                }
                const QRectF current = layout->indexGeometry(index);
                const QRectF next = layout->indexGeometry(target);
                if (direction == MasonryLayout::NavigateDown &&
                    current.bottom() <= bottom + 0.51 &&
                    next.bottom() > bottom + 0.51) {
                    return index;
                }
                if (direction == MasonryLayout::NavigateUp &&
                    current.top() >= top - 0.51 &&
                    next.top() < top - 0.51) {
                    return index;
                }
            }
            return -1;
        };

        const auto verifyMode = [&](const QString &mode,
                                    MasonryLayout::PresentationMode nativeMode,
                                    qreal density) {
            panel->setProperty("presentationMode", mode);
            QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(), nativeMode,
                                      3000);
            layout->setDensity(density);

            // Moving wholly inside the viewport has no scroll to protect and
            // retains the established synchronous release commit contract.
            stopAnimation();
            cursorSpy.clear();
            layout->setContentY(0);
            QCoreApplication::processEvents();
            int noScrollStart = -1;
            for (const QVariant &value : layout->visibleIndexes()) {
                const int candidate = value.toInt();
                const int next = layout->neighborIndex(
                    candidate, MasonryLayout::NavigateDown);
                if (next == candidate) {
                    continue;
                }
                const QRectF nextGeometry = layout->indexGeometry(next);
                if (nextGeometry.top() >= layout->contentY() - 0.51 &&
                    nextGeometry.bottom() <=
                        layout->contentY() + layout->height() + 0.51) {
                    noScrollStart = candidate;
                    break;
                }
            }
            QVERIFY2(noScrollStart >= 0,
                     qPrintable(mode + QStringLiteral(
                         " has no wholly visible downward neighbor")));
            session->setCurrentIndex(noScrollStart);
            QVERIFY(invokeEnsureCurrentVisible(panel, false));
            sendPress(Qt::Key_Down, false);
            QVERIFY(!animation->property("running").toBool());
            QCOMPARE(finalCommitCount(), 0);
            sendRelease(Qt::Key_Down);
            QCOMPARE(finalCommitCount(), 1);

            if (nativeMode == MasonryLayout::Details) {
                // Compact row modes deliberately do not animate their
                // viewport.  Boundary and page moves must land synchronously
                // and release can commit immediately because there is no
                // in-flight scroll to protect from a host redraw.
                stopAnimation();
                cursorSpy.clear();
                layout->setContentY(0);
                QCoreApplication::processEvents();
                const int instantStart = boundaryIndex(
                    MasonryLayout::NavigateDown);
                QVERIFY(instantStart >= 0);
                session->setCurrentIndex(instantStart);
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                sendPress(Qt::Key_Down, false);
                QVERIFY(!animation->property("running").toBool());
                QVERIFY(!chromeAnimation->property("running").toBool());
                QVERIFY(!panel->property(
                             "cursorChromeTransitionActive").toBool());
                QCOMPARE(panel->property("visualCursorIndex").toInt(),
                         session->currentIndex());
                QVERIFY(indexHasPaintedAreaInViewport(
                    layout, session->currentIndex()));
                sendRelease(Qt::Key_Down);
                QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);

                stopAnimation();
                cursorSpy.clear();
                layout->setContentY(0);
                session->setCurrentIndex(0);
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                sendPress(Qt::Key_PageDown, false);
                QVERIFY(session->currentIndex() > 0);
                QVERIFY(!animation->property("running").toBool());
                QVERIFY(!chromeAnimation->property("running").toBool());
                QVERIFY(!panel->property(
                             "cursorChromeTransitionActive").toBool());
                QCOMPARE(panel->property("visualCursorIndex").toInt(),
                         session->currentIndex());
                QVERIFY(layout->contentY() > 0);
                QVERIFY(indexHasPaintedAreaInViewport(
                    layout, session->currentIndex()));
                sendRelease(Qt::Key_PageDown);
                QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);
                stopAnimation();
                return;
            }

            // A physical initial press and its repeats keep the established
            // 150 ms reveal. Native macOS repeat releases must not commit an
            // expensive semantic scene while that animation is in flight;
            // the one final non-repeat release commits after scrolling stops.
            stopAnimation();
            cursorSpy.clear();
            layout->setContentY(0);
            QCoreApplication::processEvents();
            const int downStart = boundaryIndex(
                MasonryLayout::NavigateDown);
            QVERIFY2(downStart >= 0,
                     qPrintable(mode + QStringLiteral(
                         " has no downward viewport boundary")));
            session->setCurrentIndex(downStart);
            QVERIFY(invokeEnsureCurrentVisible(panel, false));
            sendPress(Qt::Key_Down, false);
            const int firstDown = layout->neighborIndex(
                downStart, MasonryLayout::NavigateDown);
            QCOMPARE(session->currentIndex(), firstDown);
            QCOMPARE(animation->property("duration").toInt(), 150);
            QVERIFY(animation->property("running").toBool());
            QVERIFY(panel->property("cursorChromeTransitionActive").toBool());
            QVERIFY(chromeAnimation->property("running").toBool());
            sendRelease(Qt::Key_Down, true);
            QCOMPARE(finalCommitCount(), 0);
            QVERIFY(panel->property("navigationKeyHeld").toBool());
            QTest::qWait(24);
            const QRectF liveChromeBeforeRepeat = panel->property(
                "cursorChromeRect").toRectF();
            sendPress(Qt::Key_Down, true);
            QCOMPARE(session->currentIndex(), layout->neighborIndex(
                firstDown, MasonryLayout::NavigateDown));
            QCOMPARE(animation->property("duration").toInt(), 150);
            // A repeat retarget starts at the currently painted rectangle; it
            // must never snap back to the original key-down source.
            const QRectF liveChromeAfterRepeat = panel->property(
                "cursorChromeRect").toRectF();
            QVERIFY(qAbs(liveChromeAfterRepeat.x()
                         - liveChromeBeforeRepeat.x()) < 0.05);
            QVERIFY(qAbs(liveChromeAfterRepeat.y()
                         - liveChromeBeforeRepeat.y()) < 0.05);
            QVERIFY(qAbs(liveChromeAfterRepeat.width()
                         - liveChromeBeforeRepeat.width()) < 0.05);
            QVERIFY(qAbs(liveChromeAfterRepeat.height()
                         - liveChromeBeforeRepeat.height()) < 0.05);
            sendRelease(Qt::Key_Down, true);
            QCOMPARE(finalCommitCount(), 0);
            sendRelease(Qt::Key_Down);
            QCOMPARE(finalCommitCount(), 0);
            QVERIFY(panel->property("cursorCommitAfterScroll").toBool());
            QTRY_VERIFY_WITH_TIMEOUT(
                !animation->property("running").toBool()
                    && !chromeAnimation->property("running").toBool(), 1000);
            QTRY_VERIFY_WITH_TIMEOUT(
                !panel->property("cursorChromeTransitionActive").toBool(), 1000);
            QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);

            // Exercise the symmetric top-edge path from a partially scrolled
            // viewport; it used to accumulate the same 150 ms backlog.
            stopAnimation();
            cursorSpy.clear();
            const qreal maximum = qMax<qreal>(
                0, layout->contentHeight() - layout->height());
            layout->setContentY(qMin(maximum, density * 5.25));
            QCoreApplication::processEvents();
            const int upStart = boundaryIndex(MasonryLayout::NavigateUp);
            QVERIFY2(upStart >= 0,
                     qPrintable(mode + QStringLiteral(
                         " has no upward viewport boundary")));
            session->setCurrentIndex(upStart);
            QVERIFY(invokeEnsureCurrentVisible(panel, false));
            sendPress(Qt::Key_Up, false);
            const int firstUp = layout->neighborIndex(
                upStart, MasonryLayout::NavigateUp);
            QCOMPARE(session->currentIndex(), firstUp);
            QCOMPARE(animation->property("duration").toInt(), 150);
            QVERIFY(animation->property("running").toBool());
            QVERIFY(panel->property("cursorChromeTransitionActive").toBool());
            QVERIFY(chromeAnimation->property("running").toBool());
            sendRelease(Qt::Key_Up, true);
            QCOMPARE(finalCommitCount(), 0);
            sendPress(Qt::Key_Up, true);
            QCOMPARE(session->currentIndex(), layout->neighborIndex(
                firstUp, MasonryLayout::NavigateUp));
            QCOMPARE(animation->property("duration").toInt(), 150);
            sendRelease(Qt::Key_Up, true);
            QCOMPARE(finalCommitCount(), 0);
            sendRelease(Qt::Key_Up);
            QCOMPARE(finalCommitCount(), 0);
            QTRY_VERIFY_WITH_TIMEOUT(
                !animation->property("running").toBool()
                    && !chromeAnimation->property("running").toBool(), 1000);
            QTRY_VERIFY_WITH_TIMEOUT(
                !panel->property("cursorChromeTransitionActive").toBool(), 1000);
            QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);

            if (nativeMode != MasonryLayout::Masonry) {
                // Page navigation uses the same post-animation commit
                // lifecycle and, like original MasonryMode, retains the
                // viewport-relative cursor anchor while moving by 7/8 page.
                stopAnimation();
                cursorSpy.clear();
                layout->setContentY(0);
                session->setCurrentIndex(0);
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                const QRectF pageStartGeometry = layout->indexGeometry(0);
                panel->setProperty("currentItemCenterX",
                                   pageStartGeometry.center().x());
                panel->setProperty("currentItemCenterY",
                                   pageStartGeometry.center().y());
                const qreal pageAnchorX =
                    panel->property("currentItemCenterX").toReal();
                const qreal pageAnchorY =
                    panel->property("currentItemCenterY").toReal();
                sendPress(Qt::Key_PageDown, false);
                QVERIFY(session->currentIndex() > 0);
                const QRectF pageGeometry =
                    layout->indexGeometry(session->currentIndex());
                QVERIFY(qAbs(panel->property("currentItemCenterX").toReal() -
                             pageAnchorX) <= 0.51);
                QCOMPARE(animation->property("duration").toInt(), 150);
                QVERIFY(animation->property("running").toBool());
                QVERIFY(qAbs(panel->property("currentItemCenterY").toReal() -
                             pageAnchorY) <= 0.51);
                QVERIFY(qAbs(pageGeometry.center().y() -
                             animation->property("to").toReal() -
                             pageAnchorY) <= qMax<qreal>(0.51, density));
                sendRelease(Qt::Key_PageDown);
                QCOMPARE(finalCommitCount(), 0);
                QTRY_VERIFY_WITH_TIMEOUT(
                    !animation->property("running").toBool(), 1000);
                QTRY_COMPARE_WITH_TIMEOUT(finalCommitCount(), 1, 1000);
            }
        };

        verifyMode(QStringLiteral("details"), MasonryLayout::Details, 30);
        verifyMode(QStringLiteral("grid"), MasonryLayout::Grid, 120);
        verifyMode(QStringLiteral("icons"), MasonryLayout::Icons, 120);
        verifyMode(QStringLiteral("masonry"), MasonryLayout::Masonry, 120);
    }

    void gridPageNavigationPreservesFractionalRowPhase() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("grid-page-quantization"));
        QVERIFY(session);
        constexpr int entryCount = 403;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("gridPageSession"),
            QStringLiteral("grid"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QObject *scrollAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QObject *chromeAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryCursorChromeGeometryAnimation"));
        QVERIFY(panelItem && layout && scrollAnimation && chromeAnimation);

        // A fractional zoom is rounded to whole device pixels by the layout.
        // Page distances must follow that row pitch from any wheel offset.
        const qreal dpr = view.devicePixelRatio();
        panel->setProperty("devicePixelRatio", dpr);
        constexpr qreal requestedDensity = 101.25;
        const qreal density = qRound(requestedDensity * dpr) / dpr;
        const qreal paddingTop = qRound(2.75 * dpr) / dpr;
        const qreal paddingBottom = qRound(1.5 * dpr) / dpr;
        panelItem->setWidth(713.5);
        panelItem->setHeight(447.75);
        layout->setDensity(requestedDensity);
        layout->setSpacing(7);
        layout->setPaddingTop(paddingTop);
        layout->setPaddingBottom(paddingBottom);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Grid, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->height() > density * 3, 3000);
        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());

        const auto columns = [&]() {
            return qMax(1, int(std::floor(
                (layout->width() - layout->paddingLeft()
                 - layout->paddingRight()) / requestedDensity)));
        };
        const auto rowsPerPage = [&]() {
            const qreal usable = qMax<qreal>(
                1, layout->height() - layout->paddingTop()
                   - layout->paddingBottom());
            return qMax(1, static_cast<int>(std::floor(
                (usable * 7.0 / 8.0) / density)));
        };
        const auto maximumY = [&]() {
            return qMax<qreal>(0, layout->contentHeight() - layout->height());
        };
        const auto phase = [](qreal value, qreal origin, qreal stride) {
            qreal result = std::fmod(value - origin, stride);
            if (result < 0) {
                result += stride;
            }
            return result;
        };
        const auto setContentY = [&](qreal value) {
            QVERIFY(QMetaObject::invokeMethod(
                panel, "setPanelContentY", Qt::DirectConnection,
                Q_ARG(QVariant, QVariant(value)),
                Q_ARG(QVariant, QVariant(false))));
            QCoreApplication::processEvents();
        };
        const auto setFixture = [&](int row, int column,
                                    qreal contentY) -> int {
            const int index = qBound(
                0, row * columns() + column, layout->count() - 1);
            session->setCurrentIndex(index);
            QCoreApplication::processEvents();
            setContentY(contentY);
            panel->setProperty("pendingVisualCursorIndex", -1);
            panel->setProperty("visualCursorIndex", index);
            if (!QMetaObject::invokeMethod(
                    panel, "resetCurrentItemCenter", Qt::DirectConnection,
                    Q_ARG(QVariant, QVariant(index)))) {
                return -1;
            }
            QCoreApplication::processEvents();
            return index;
        };
        const auto sendPress = [&](Qt::Key key, bool autoRepeat = false) {
            QKeyEvent event(QEvent::KeyPress, key, Qt::NoModifier,
                            QString(), autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto sendRelease = [&](Qt::Key key, bool autoRepeat = false) {
            QKeyEvent event(QEvent::KeyRelease, key, Qt::NoModifier,
                            QString(), autoRepeat, 1);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto waitSettled = [&]() {
            QTRY_VERIFY_WITH_TIMEOUT(
                !scrollAnimation->property("running").toBool()
                    && !chromeAnimation->property("running").toBool(), 1200);
            QTRY_VERIFY_WITH_TIMEOUT(
                !panel->property("cursorChromeTransitionActive").toBool(), 1200);
        };

        // The common top-aligned case is exact as well: when row zero starts
        // at viewport y=0, an interior PageDown lands the next lattice row at
        // the same viewport y and PageUp returns without a sub-pixel phase
        // change. Non-zero padding makes this a stronger check than y=0 alone.
        const qreal alignedY = paddingTop;
        const int alignedColumn = 1;
        const int alignedIndex = setFixture(0, alignedColumn, alignedY);
        QVERIFY(alignedIndex >= 0);
        const int alignedPageRows = rowsPerPage();
        const qreal alignedPageDistance = alignedPageRows * density;
        sendPress(Qt::Key_PageDown);
        const int alignedDownIndex =
            alignedPageRows * columns() + alignedColumn;
        QCOMPARE(session->currentIndex(), alignedDownIndex);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - (alignedY + alignedPageDistance)) < 1e-6);
        const QRectF alignedDownGeometry =
            layout->indexGeometry(alignedDownIndex);
        QVERIFY(qAbs(alignedDownGeometry.y()
                     - scrollAnimation->property("to").toReal()) < 1e-6);
        sendRelease(Qt::Key_PageDown);
        waitSettled();
        sendPress(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), alignedIndex);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - alignedY) < 1e-6);
        sendRelease(Qt::Key_PageUp);
        waitSettled();

        // Start at a deliberately fractional point in the native qreal row
        // lattice. Every interior page must preserve this exact phase and keep
        // the cursor rectangle at its original viewport Y.
        const qreal initialY = paddingTop + density * 0.375;
        const int initialColumn = 1;
        const int initialRow = 2;
        const int initialIndex = setFixture(
            initialRow, initialColumn, initialY);
        QVERIFY(initialIndex >= 0);
        const int pageRows = rowsPerPage();
        const qreal pageDistance = pageRows * density;
        const QRectF initialGeometry = layout->indexGeometry(initialIndex);
        const qreal initialCursorViewportY = initialGeometry.y() - initialY;

        sendPress(Qt::Key_PageDown);
        QCOMPARE(session->currentIndex(),
                 (initialRow + pageRows) * columns() + initialColumn);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - (initialY + pageDistance)) < 1e-6);
        QVERIFY(qAbs(phase(scrollAnimation->property("to").toReal(),
                           paddingTop, density)
                     - phase(initialY, paddingTop, density)) < 1e-6);
        const QRectF downChromeTarget = panel->property(
            "cursorChromeTargetRect").toRectF();
        QVERIFY(qAbs(downChromeTarget.y()
                     - (initialCursorViewportY + 2.0)) < 1e-6);
        sendRelease(Qt::Key_PageDown);
        waitSettled();

        sendPress(Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), initialIndex);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - initialY) < 1e-6);
        sendRelease(Qt::Key_PageUp);
        waitSettled();
        QVERIFY(qAbs(layout->contentY() - initialY) < 1e-6);

        // Native repeat events must accumulate from the previous planned
        // destination, never from an in-between rendered animation frame.
        QVERIFY(setFixture(initialRow, initialColumn, initialY) >= 0);
        sendPress(Qt::Key_PageDown);
        const qreal firstPlannedY = scrollAnimation->property("to").toReal();
        sendRelease(Qt::Key_PageDown, true);
        sendPress(Qt::Key_PageDown, true);
        const qreal secondPlannedY = scrollAnimation->property("to").toReal();
        QVERIFY(qAbs(firstPlannedY - (initialY + pageDistance)) < 1e-6);
        QVERIFY(qAbs(secondPlannedY
                     - (initialY + pageDistance * 2)) < 1e-6);
        QVERIFY(qAbs(phase(secondPlannedY, paddingTop, density)
                     - phase(initialY, paddingTop, density)) < 1e-6);
        sendRelease(Qt::Key_PageDown, true);
        sendRelease(Qt::Key_PageDown);
        waitSettled();
        sendPress(Qt::Key_PageUp);
        const qreal firstRepeatedUpY =
            scrollAnimation->property("to").toReal();
        sendRelease(Qt::Key_PageUp, true);
        sendPress(Qt::Key_PageUp, true);
        const qreal secondRepeatedUpY =
            scrollAnimation->property("to").toReal();
        QVERIFY(qAbs(firstRepeatedUpY
                     - (initialY + pageDistance)) < 1e-6);
        QVERIFY(qAbs(secondRepeatedUpY - initialY) < 1e-6);
        sendRelease(Qt::Key_PageUp, true);
        sendRelease(Qt::Key_PageUp);
        waitSettled();
        QVERIFY(qAbs(layout->contentY() - initialY) < 1e-6);

        // Spacing only insets a preview. It must not leak into the Grid row
        // pitch or page destination.
        layout->setSpacing(17);
        QVERIFY(setFixture(initialRow, initialColumn, initialY) >= 0);
        sendPress(Qt::Key_PageDown);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - (initialY + pageDistance)) < 1e-6);
        sendRelease(Qt::Key_PageDown);
        waitSettled();
        layout->setSpacing(7);

        // Height resize changes the integer page-row count. Width resize may
        // change both columns and cell centers; the live native geometry must
        // replace any stale cached X anchor before probing the target.
        panelItem->setHeight(density * 3.25);
        panelItem->setWidth(521.4);
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(layout->height() < 400, 1000);
        const int resizedColumns = columns();
        const int resizedPageRows = rowsPerPage();
        QVERIFY(resizedColumns >= 2);
        QVERIFY(resizedPageRows != pageRows);
        const int resizedColumn = qMin(1, resizedColumns - 1);
        const int resizedIndex = setFixture(
            initialRow, resizedColumn, initialY);
        QVERIFY(resizedIndex >= 0);
        panel->setProperty("currentItemCenterX", 9999.0);
        sendPress(Qt::Key_PageDown);
        QCOMPARE(session->currentIndex(),
                 (initialRow + resizedPageRows) * resizedColumns
                     + resizedColumn);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - (initialY + resizedPageRows * density)) < 1e-6);
        const QRectF resizedSource = layout->indexGeometry(resizedIndex);
        const QRectF resizedChromeTarget = panel->property(
            "cursorChromeTargetRect").toRectF();
        QVERIFY(qAbs(resizedChromeTarget.x()
                     - (layout->paddingLeft() + resizedSource.x() + 2.0))
                < 1e-6);
        sendRelease(Qt::Key_PageDown);
        waitSettled();

        // The final viewport clamp is allowed to leave the row lattice. A
        // PageUp from it first chooses a full page from the last aligned base,
        // then all following pages are phase-stable again. The partial final
        // row retains the column when present and otherwise uses the last item.
        const int gridColumns = columns();
        const int totalRows = (layout->count() + gridColumns - 1) / gridColumns;
        const int terminalColumn = gridColumns - 1;
        const qreal maxY = maximumY();
        const qreal nearEndY = qMax<qreal>(0, maxY - density * 1.25);
        QVERIFY(setFixture(qMax(0, totalRows - 2), terminalColumn,
                           nearEndY) >= 0);
        sendPress(Qt::Key_PageDown);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal() - maxY) < 1e-6);
        const int lastRowStart = (totalRows - 1) * gridColumns;
        const int expectedTerminalIndex = qMin(
            layout->count() - 1, lastRowStart + terminalColumn);
        QCOMPARE(session->currentIndex(), expectedTerminalIndex);
        sendRelease(Qt::Key_PageDown);
        waitSettled();

        const qreal latticePhase = phase(nearEndY, paddingTop, density);
        const qreal latticeOrigin = paddingTop + latticePhase;
        const qreal alignedBase = latticeOrigin + std::floor(
            (maxY - latticeOrigin + 0.01) / density) * density;
        const qreal expectedTerminalUp = qMax<qreal>(
            0, alignedBase - resizedPageRows * density);
        sendPress(Qt::Key_PageUp);
        QVERIFY(qAbs(scrollAnimation->property("to").toReal()
                     - expectedTerminalUp) < 1e-6);
        QVERIFY(qAbs(phase(scrollAnimation->property("to").toReal(),
                           paddingTop, density) - latticePhase) < 1e-6);
        sendRelease(Qt::Key_PageUp);
        waitSettled();

        // A short catalog has no scroll range and Page keys remain exact no-ops.
        QVERIFY(session->applyExternalCatalog(plainCatalog(2), 2));
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 2, 3000);
        QVERIFY(setFixture(0, 0, 0) >= 0);
        QCOMPARE(maximumY(), 0.0);
        sendPress(Qt::Key_PageDown);
        QCOMPARE(scrollAnimation->property("to").toReal(), 0.0);
        sendRelease(Qt::Key_PageDown);
        waitSettled();

        runtime->shutdown();
    }

    void settledCursorUsesPhysicalPixelGridButAnimationsStaySmooth() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("cursor-physical-pixel-grid"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(80), 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("pixelGridSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        panel->setProperty("devicePixelRatio", 1.75);
        // Include a fractional ancestor offset: snapping only the delegate's
        // local coordinates would still leave its rendered edges between
        // physical pixels in this case.
        panelItem->setX(0.2);
        panelItem->setY(0.3);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 80, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(
            panel->property("visualCursorIndex").toInt(), 0, 5000);

        auto *surface = findVisualItem(
            panelItem, QStringLiteral("gallerySelectionSurface-0"));
        QTRY_VERIFY_WITH_TIMEOUT(surface, 5000);
        auto *brick = qobject_cast<BrickItem *>(surface->parentItem());
        QVERIFY(brick);

        constexpr qreal dpr = 1.75;
        const auto onPhysicalPixel = [dpr](qreal logicalCoordinate) {
            return qAbs(logicalCoordinate * dpr
                        - qRound(logicalCoordinate * dpr)) < 0.001;
        };
        const auto cursorEdgesAreAligned = [&]() {
            const QPointF topLeft = surface->mapToScene(QPointF(0, 0));
            const QPointF bottomRight = surface->mapToScene(
                QPointF(surface->width(), surface->height()));
            return onPhysicalPixel(topLeft.x())
                && onPhysicalPixel(topLeft.y())
                && onPhysicalPixel(bottomRight.x())
                && onPhysicalPixel(bottomRight.y());
        };

        QTRY_VERIFY_WITH_TIMEOUT(
            surface->property("pixelAlignedCursorGeometry").toBool(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(cursorEdgesAreAligned(), 3000);
        QVERIFY(surface->property("visualBorderPixelAligned").toBool());
        QVERIFY(surface->antialiasing());
        QCOMPARE(surface->property("visualBorderWidth").toReal(), 1.0);
        QVERIFY(qAbs(surface->x() - 2.0) > 0.01
                || qAbs(surface->y() - 2.0) > 0.01);

        QObject *chromeAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryCursorChromeGeometryAnimation"));
        QVERIFY(chromeAnimation);
        const QRectF startRect(11.13, 14.27, 100.37, 80.19);
        const QRectF targetRect(74.61, 63.44, 117.83, 92.57);
        QVariant started;
        QVERIFY(QMetaObject::invokeMethod(
            panel, "startCursorChromeGeometry", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, started),
            Q_ARG(QVariant, QVariant::fromValue(startRect)),
            Q_ARG(QVariant, QVariant::fromValue(targetRect)),
            Q_ARG(QVariant, QVariant(0))));
        QVERIFY(started.toBool());
        QTRY_VERIFY_WITH_TIMEOUT(chromeAnimation->property("running").toBool(),
                                 1000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !surface->property("pixelAlignedCursorGeometry").toBool(), 1000);
        QVERIFY(surface->property("visualBorderPixelAligned").toBool());
        QVERIFY(surface->antialiasing());
        QVERIFY(qAbs(surface->x() - 2.0) < 0.001);
        QVERIFY(qAbs(surface->y() - 2.0) < 0.001);

        auto *animatedBorder = findVisualItem(
            panelItem, QStringLiteral("galleryCursorChromeBorder"));
        QVERIFY(animatedBorder);
        QVERIFY(animatedBorder->property(
                    "visualBorderPixelAligned").toBool());
        QVERIFY(animatedBorder->antialiasing());

        // The independent animation keeps its exact fractional endpoints;
        // only the delegate that replaces it after settling is quantized.
        QCOMPARE(panel->property("cursorChromeRect").toRectF(), startRect);
        QCOMPARE(panel->property("cursorChromeTargetRect").toRectF(),
                 targetRect);
        const QPointF animatedTopLeft = layout->mapToScene(
            startRect.topLeft());
        QVERIFY(!onPhysicalPixel(animatedTopLeft.x())
                || !onPhysicalPixel(animatedTopLeft.y()));

        QVERIFY(QMetaObject::invokeMethod(
            panel, "cancelCursorChromeTransition", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            surface->property("pixelAlignedCursorGeometry").toBool(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(cursorEdgesAreAligned(), 1000);
        QVERIFY(surface->property("visualBorderPixelAligned").toBool());
        QVERIFY(surface->antialiasing());

        const QRectF animatedBrickGeometry(
            brick->x() + 13.37, brick->y() + 7.19,
            brick->width() + 4.25, brick->height() + 3.75);
        brick->setGeometry(animatedBrickGeometry, true, false);
        QTRY_VERIFY_WITH_TIMEOUT(brick->geometryAnimationRunning(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !surface->property("pixelAlignedCursorGeometry").toBool(), 1000);
        QVERIFY(surface->property("visualBorderPixelAligned").toBool());
        QVERIFY(surface->antialiasing());
        QVERIFY(qAbs(surface->x() - 2.0) < 0.001);
        QCOMPARE(surface->property("visualBorderWidth").toReal(), 1.0);
        QTRY_VERIFY_WITH_TIMEOUT(!brick->geometryAnimationRunning(), 1500);
        QTRY_VERIFY_WITH_TIMEOUT(
            surface->property("pixelAlignedCursorGeometry").toBool(), 1000);
        QTRY_VERIFY_WITH_TIMEOUT(cursorEdgesAreAligned(), 1000);
        QVERIFY(surface->property("visualBorderPixelAligned").toBool());
        QVERIFY(surface->antialiasing());

        runtime->shutdown();
    }

    void settledDetailsCursorRendersSolidPhysicalBorderPixels() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-cursor-raster-grid"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(20), 1));
        session->setCurrentIndex(1);

        QObject *panel = createPanel(
            view, session, QStringLiteral("detailsCursorRasterSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        const qreal renderDpr = view.devicePixelRatio();
        QVERIFY(renderDpr > 0);
        panel->setProperty("devicePixelRatio", renderDpr);
        // Keep the sampled vertical edge away from the window/panel clip so
        // antialiasing outside the Rectangle cannot be discarded by clipping.
        layout->setPaddingLeft(24.0);
        layout->setPaddingRight(24.0);
        panel->setProperty("showDetailsHeader", false);
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("cursorBackground"),
             QStringLiteral("#18456e")},
            {QStringLiteral("cursorBorder"), QStringLiteral("#1d5888")},
        }));
        panelItem->setX(0.2);
        panelItem->setY(0.3);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 20, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(
            panel->property("visualCursorIndex").toInt(), 1, 5000);

        auto *surface = findVisualItem(
            panelItem, QStringLiteral("gallerySelectionSurface-1"));
        QTRY_VERIFY_WITH_TIMEOUT(surface, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            surface->property("pixelAlignedCursorGeometry").toBool(), 3000);
        QVERIFY(surface->property("visualBorderPixelAligned").toBool());
        QVERIFY(surface->antialiasing());
        QTRY_VERIFY_WITH_TIMEOUT(surface->width() > 20
                                 && surface->height() > 8, 3000);

        view.update();
        QTest::qWait(50);
        const QImage raster = view.grabWindow().convertToFormat(
            QImage::Format_RGBA8888);
        QVERIFY(!raster.isNull());
        QVERIFY(raster.width() > 20 && raster.height() > 8);
        const qreal rasterScale = qreal(raster.width()) / qreal(view.width());
        QVERIFY2(qAbs(rasterScale - renderDpr) < 0.01,
                 qPrintable(QStringLiteral(
                     "grab=%1x%2 view=%3x%4 scale=%5 windowDpr=%6")
                     .arg(raster.width()).arg(raster.height())
                     .arg(view.width()).arg(view.height())
                     .arg(rasterScale).arg(view.devicePixelRatio())));

        const QColor border = surface->property(
            "visualBorderColor").value<QColor>();
        const QColor fill = surface->property("color").value<QColor>();
        QVERIFY(border.isValid());
        QVERIFY(fill.isValid());
        QVERIFY(border != fill);
        const auto closeColor = [](const QColor &actual,
                                   const QColor &expected) {
            constexpr int tolerance = 2;
            return qAbs(actual.red() - expected.red()) <= tolerance
                && qAbs(actual.green() - expected.green()) <= tolerance
                && qAbs(actual.blue() - expected.blue()) <= tolerance
                && qAbs(actual.alpha() - expected.alpha()) <= tolerance;
        };
        const QPointF surfaceTopLeft = surface->mapToScene(QPointF(0, 0));
        const int surfaceTop = qRound(surfaceTopLeft.y() * rasterScale);
        const int sampleX = qRound(
            (surfaceTopLeft.x() + surface->width() / 2) * rasterScale);
        const int borderPixels = qMax(
            1, qRound(surface->property("visualBorderWidth").toReal()
                      * renderDpr));

        const int surfaceLeft = qRound(surfaceTopLeft.x() * rasterScale);
        const int sampleY = qRound(
            (surfaceTopLeft.y() + surface->height() / 2) * rasterScale);
        QVERIFY(surfaceLeft >= 0
                && surfaceLeft + borderPixels < raster.width());
        QVERIFY(sampleY >= 0 && sampleY < raster.height());
        for (int x = 0; x < borderPixels; ++x) {
            const QColor actual = raster.pixelColor(surfaceLeft + x, sampleY);
            QVERIFY2(closeColor(actual, border),
                     qPrintable(QStringLiteral(
                         "left border pixel %1 is %2, expected solid %3")
                         .arg(x).arg(actual.name(QColor::HexArgb),
                                     border.name(QColor::HexArgb))));
        }
        const QColor firstHorizontalFill = raster.pixelColor(
            surfaceLeft + borderPixels, sampleY);
        QVERIFY2(closeColor(firstHorizontalFill, fill),
                 qPrintable(QStringLiteral(
                     "first horizontal fill pixel is %1, expected solid %2")
                     .arg(firstHorizontalFill.name(QColor::HexArgb),
                          fill.name(QColor::HexArgb))));

        QVERIFY(surfaceTop >= 0
                && surfaceTop + borderPixels < raster.height());
        QVERIFY(sampleX >= 0 && sampleX < raster.width());
        for (int y = 0; y < borderPixels; ++y) {
            const QColor actual = raster.pixelColor(sampleX, surfaceTop + y);
            QVERIFY2(closeColor(actual, border),
                     qPrintable(QStringLiteral(
                         "border pixel %1 is %2, expected solid %3")
                         .arg(y).arg(actual.name(QColor::HexArgb),
                                     border.name(QColor::HexArgb))));
        }
        const QColor firstFill = raster.pixelColor(
            sampleX, surfaceTop + borderPixels);
        QVERIFY2(closeColor(firstFill, fill),
                 qPrintable(QStringLiteral(
                     "first fill pixel is %1, expected solid %2")
                     .arg(firstFill.name(QColor::HexArgb),
                          fill.name(QColor::HexArgb))));

        runtime->shutdown();
    }

    void cursorHighlightRemainsVisibleDuringRevealNavigation() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("cursor-reveal-visibility"));
        QVERIFY(session);
        constexpr int entryCount = 260;
        QVariantList catalog = plainCatalog(entryCount);
        QStringList selectedIds;
        QVariantList appearance;
        selectedIds.reserve(entryCount);
        appearance.reserve(entryCount);
        const QVariantMap cursorStyle{
            {QStringLiteral("normal"), QVariantMap{
                 {QStringLiteral("background"), QStringLiteral("#102030")}}},
            {QStringLiteral("selected"), QVariantMap{
                 {QStringLiteral("background"), QStringLiteral("#405060")}}},
            {QStringLiteral("cursor"), QVariantMap{
                 {QStringLiteral("background"), QStringLiteral("#203040")}}},
            {QStringLiteral("selectedCursor"), QVariantMap{
                 {QStringLiteral("background"), QStringLiteral("#304050")}}},
        };
        for (int index = 0; index < catalog.size(); ++index) {
            QVariantMap entry = catalog.at(index).toMap();
            entry.insert(QStringLiteral("selected"), true);
            catalog[index] = entry;
            selectedIds.append(entry.value(QStringLiteral("entryId")).toString());
            appearance.append(QVariantMap{
                {QStringLiteral("entryId"),
                 entry.value(QStringLiteral("entryId"))},
                {QStringLiteral("highlightStyle"), cursorStyle},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalAppearance(appearance, 1));
        QVERIFY(session->applyExternalState(QStringLiteral("layout-entry-0"),
                                            0, selectedIds, 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("cursorRevealSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QObject *animation = panel->findChild<QObject *>(
            QStringLiteral("galleryPanelScrollAnimation"));
        QObject *chromeAnimation = panel->findChild<QObject *>(
            QStringLiteral("galleryCursorChromeGeometryAnimation"));
        QVERIFY(panelItem);
        QVERIFY(layout);
        QVERIFY(animation);
        QVERIFY(chromeAnimation);
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("cursorBackground"), QStringLiteral("#18456e")},
            {QStringLiteral("cursorBorder"), QStringLiteral("#1d5888")},
            {QStringLiteral("markedBackground"), QStringLiteral("#4f5037")},
        }));
        QSignalSpy selectionSpy(
            panel, SIGNAL(selectionRequested(QString,QVariant)));
        QVERIFY(selectionSpy.isValid());
        panel->setProperty("showDetailsHeader", false);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->height() > 100, 5000);
        panelItem->forceActiveFocus();
        view.requestActivate();
        QVERIFY(panelItem->hasActiveFocus());

        const auto stopAnimation = [&]() {
            QVERIFY(QMetaObject::invokeMethod(
                panel, "cancelCursorChromeTransition", Qt::DirectConnection));
            QVERIFY(QMetaObject::invokeMethod(
                animation, "stop", Qt::DirectConnection));
            QCoreApplication::processEvents();
        };
        const auto sendKey = [&](QEvent::Type type, Qt::Key key,
                                 Qt::KeyboardModifiers modifiers =
                                     Qt::NoModifier) {
            QKeyEvent event(type, key, modifiers);
            QCoreApplication::sendEvent(&view, &event);
            QVERIFY(event.isAccepted());
        };
        const auto assertPaintedCursorVisible = [&](const QString &context) {
            const int visual = panel->property("visualCursorIndex").toInt();
            QVERIFY2(visual >= 0 && visual < layout->count(),
                     qPrintable(context + QStringLiteral(
                         ": invalid visual cursor %1").arg(visual)));
            QVERIFY2(indexHasPaintedAreaInViewport(layout, visual),
                     qPrintable(context + QStringLiteral(
                         ": visual cursor %1 at %2,%3 %4x%5 outside %6..%7")
                         .arg(visual)
                         .arg(layout->indexGeometry(visual).x())
                         .arg(layout->indexGeometry(visual).y())
                         .arg(layout->indexGeometry(visual).width())
                         .arg(layout->indexGeometry(visual).height())
                         .arg(layout->contentY())
                         .arg(layout->contentY() + layout->height())));
            auto *surface = findVisualItem(
                panelItem,
                QStringLiteral("gallerySelectionSurface-%1").arg(visual));
            QVERIFY2(surface,
                     qPrintable(context + QStringLiteral(
                         ": no delegate selection surface for visual cursor %1")
                         .arg(visual)));
            QVERIFY(surface->isVisible());
            QVERIFY(surface->parentItem());
            QVERIFY2(surface->parentItem()->property("current").toBool(),
                     qPrintable(context + QStringLiteral(
                         ": delegate %1 is not painted as current")
                         .arg(visual)));
        };
        const auto waitForCoordinatedReveal = [&](int logicalTarget,
                                                  const QString &context) {
            QVERIFY2(panel->property(
                         "cursorChromeTransitionActive").toBool(),
                     qPrintable(context + QStringLiteral(
                         ": independent cursor transition did not start")));
            const QRectF sourceRect = panel->property(
                "cursorChromeRect").toRectF();
            const QRectF targetRect = panel->property(
                "cursorChromeTargetRect").toRectF();
            QVERIFY(sourceRect.isValid() && !sourceRect.isEmpty());
            QVERIFY(targetRect.isValid() && !targetRect.isEmpty());
            const int mode = layout->presentationMode();
            const qreal margin = mode == MasonryLayout::Details ? 0.0
                : (mode == MasonryLayout::Columns ? 1.0 : 2.0);
            const qreal plannedContentY = animation->property(
                    "running").toBool()
                ? animation->property("to").toReal() : layout->contentY();
            const QRectF targetGeometry = layout->indexGeometry(logicalTarget);
            const QRectF expectedTarget(
                layout->property("paddingLeft").toReal()
                    + targetGeometry.x() + margin,
                targetGeometry.y() - plannedContentY + margin,
                targetGeometry.width() - margin * 2,
                targetGeometry.height() - margin * 2);
            QVERIFY(qAbs(targetRect.x() - expectedTarget.x()) < 0.05);
            QVERIFY(qAbs(targetRect.y() - expectedTarget.y()) < 0.05);
            QVERIFY(qAbs(targetRect.width() - expectedTarget.width()) < 0.05);
            QVERIFY(qAbs(targetRect.height() - expectedTarget.height()) < 0.05);
            QCOMPARE(panel->property("cursorChromeRadius").toReal(),
                     mode == MasonryLayout::Details
                             || mode == MasonryLayout::Columns ? 4.0 : 6.0);
            QCOMPARE(panel->property("cursorChromeBorderWidth").toReal(), 1.0);
            if (mode == MasonryLayout::Details) {
                QCOMPARE(panel->property("cursorChromeFillColor")
                             .value<QColor>(), QColor(QStringLiteral("#304050")));
                QCOMPARE(panel->property("cursorChromeBorderColor")
                             .value<QColor>(), QColor(QStringLiteral("#1d5888")));
            } else {
                // All entries in this fixture are marked, including the
                // destination of the animated cursor.
                QCOMPARE(panel->property("cursorChromeFillColor")
                             .value<QColor>(),
                         panel->property("markedBackgroundColor").value<QColor>());
            }
            auto *underlay = findVisualItem(
                panelItem, QStringLiteral("galleryCursorChromeUnderlay"));
            auto *border = findVisualItem(
                panelItem, QStringLiteral("galleryCursorChromeBorder"));
            QVERIFY(underlay && border);

            const auto between = [](qreal value, qreal from, qreal to) {
                return value >= qMin(from, to) - 0.05
                    && value <= qMax(from, to) + 0.05;
            };
            QElapsedTimer elapsed;
            elapsed.start();
            int sampledFrames = 0;
            while ((animation->property("running").toBool()
                    || chromeAnimation->property("running").toBool())
                   && elapsed.elapsed() < 1200) {
                QTest::qWait(4);
                assertPaintedCursorVisible(context);
                if (panel->property(
                        "cursorChromeTransitionActive").toBool()) {
                    const QRectF rect = panel->property(
                        "cursorChromeRect").toRectF();
                    QVERIFY(between(rect.x(), sourceRect.x(), targetRect.x()));
                    QVERIFY(between(rect.y(), sourceRect.y(), targetRect.y()));
                    QVERIFY(between(rect.width(), sourceRect.width(),
                                    targetRect.width()));
                    QVERIFY(between(rect.height(), sourceRect.height(),
                                    targetRect.height()));
                    QVERIFY(qAbs(underlay->x() - rect.x()) < 0.001);
                    QVERIFY(qAbs(underlay->y() - rect.y()) < 0.001);
                    QVERIFY(qAbs(underlay->width() - rect.width()) < 0.001);
                    QVERIFY(qAbs(underlay->height() - rect.height()) < 0.001);
                    QVERIFY(qAbs(border->x() - rect.x()) < 0.001);
                    QVERIFY(qAbs(border->y() - rect.y()) < 0.001);
                    QVERIFY(underlay->parentItem()->isVisible());
                    QVERIFY(border->parentItem()->isVisible());

                    const int visual = panel->property(
                        "visualCursorIndex").toInt();
                    auto *rowSurface = findVisualItem(
                        panelItem, QStringLiteral("gallerySelectionSurface-%1")
                                       .arg(visual));
                    QVERIFY(rowSurface);
                    QVERIFY(rowSurface->parentItem()->property(
                                "cursorChromeSuppressed").toBool());
                    const int covered = panel->property(
                        "cursorChromeCoveredIndex").toInt();
                    auto *coveredSurface = findVisualItem(
                        panelItem, QStringLiteral("gallerySelectionSurface-%1")
                                       .arg(covered));
                    if (coveredSurface) {
                        QCOMPARE(coveredSurface->property(
                                     "visualBorderWidth").toReal(), 0.0);
                        QCOMPARE(coveredSurface->property(
                                     "color").value<QColor>(),
                                 QColor(Qt::transparent));
                    }
                }
                ++sampledFrames;
            }
            QVERIFY2(sampledFrames > 1,
                     qPrintable(context + QStringLiteral(
                         ": reveal did not produce animation frames")));
            QVERIFY2(!animation->property("running").toBool()
                         && !chromeAnimation->property("running").toBool(),
                     qPrintable(context + QStringLiteral(
                         ": coordinated animations did not settle")));
            QTRY_VERIFY_WITH_TIMEOUT(
                !panel->property("cursorChromeTransitionActive").toBool(), 1000);
            assertPaintedCursorVisible(context + QStringLiteral(" final"));
            QCOMPARE(panel->property("visualCursorIndex").toInt(),
                     logicalTarget);
            auto *surface = findVisualItem(
                panelItem, QStringLiteral("gallerySelectionSurface-%1")
                               .arg(logicalTarget));
            QVERIFY(surface);
            QVERIFY(!surface->parentItem()->property(
                         "cursorChromeSuppressed").toBool());
        };

        const QList<std::tuple<QString, MasonryLayout::PresentationMode,
                               qreal>> modes{
            {QStringLiteral("grid"), MasonryLayout::Grid, 120},
            {QStringLiteral("icons"), MasonryLayout::Icons, 120},
            {QStringLiteral("masonry"), MasonryLayout::Masonry, 120},
        };
        for (const auto &[modeName, nativeMode, density] : modes) {
            panel->setProperty("presentationMode", modeName);
            QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(), nativeMode,
                                      3000);
            layout->setDensity(density);
            stopAnimation();

            // Align a complete current row exactly with the viewport bottom.
            // Its downward neighbour is then wholly clipped at key-down time,
            // which deterministically reproduces the old disappearing cursor.
            int boundary = -1;
            int downTarget = -1;
            for (int candidate = 1; candidate < entryCount - 1; ++candidate) {
                const int next = layout->neighborIndex(
                    candidate, MasonryLayout::NavigateDown);
                if (next == candidate) {
                    continue;
                }
                const QRectF current = layout->indexGeometry(candidate);
                const QRectF target = layout->indexGeometry(next);
                const qreal desiredY = current.bottom() - layout->height();
                const qreal maximumY = qMax<qreal>(
                    0, layout->contentHeight() - layout->height());
                if (current.isEmpty() || target.isEmpty() || desiredY <= 0
                    || desiredY >= maximumY
                    || target.top() + 0.01 < current.bottom()) {
                    continue;
                }
                layout->setContentY(desiredY);
                session->setCurrentIndex(candidate);
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                QCoreApplication::processEvents();
                if (indexHasPaintedAreaInViewport(layout, candidate)
                    && !indexHasPaintedAreaInViewport(layout, next)) {
                    boundary = candidate;
                    downTarget = next;
                    break;
                }
            }
            QVERIFY2(boundary >= 0,
                     qPrintable(modeName + QStringLiteral(
                         ": no exact bottom-edge navigation fixture")));
            // Fixture construction moves content and the session directly,
            // bypassing GalleryPanel's normal navigation function. Clear any
            // pending hand-off left by the preceding mode before exercising
            // the actual key path under test.
            panel->setProperty("pendingVisualCursorIndex", -1);
            panel->setProperty("visualCursorIndex", boundary);
            QCoreApplication::processEvents();
            QVERIFY2(panel->property("visualCursorIndex").toInt() == boundary,
                     qPrintable(modeName + QStringLiteral(
                         ": fixture visual cursor changed from %1 to %2, "
                         "pending %3, contentY %4")
                         .arg(boundary)
                         .arg(panel->property("visualCursorIndex").toInt())
                         .arg(panel->property(
                                  "pendingVisualCursorIndex").toInt())
                         .arg(layout->contentY())));
            assertPaintedCursorVisible(modeName + QStringLiteral(" Down start"));

            const Qt::KeyboardModifiers navigationModifiers = Qt::NoModifier;
            sendKey(QEvent::KeyPress, Qt::Key_Down, navigationModifiers);
            QCOMPARE(session->currentIndex(), downTarget);
            // The authoritative target is still outside on this synchronous
            // press, proving that painting it directly would leave no cursor.
            QVERIFY(!indexHasPaintedAreaInViewport(layout, downTarget));
            QVERIFY(panel->property("visualCursorIndex").toInt()
                    != downTarget);
            assertPaintedCursorVisible(modeName + QStringLiteral(" Down press"));
            sendKey(QEvent::KeyRelease, Qt::Key_Down, navigationModifiers);
            waitForCoordinatedReveal(
                downTarget, modeName + QStringLiteral(" Down reveal"));

            // Mirror the fixture at the viewport top. The logical Up target
            // starts wholly clipped, so the visual cursor must traverse the
            // same preserved anchor in the opposite direction.
            stopAnimation();
            int topBoundary = -1;
            int upTarget = -1;
            for (int candidate = entryCount - 2; candidate > 0; --candidate) {
                const int previous = layout->neighborIndex(
                    candidate, MasonryLayout::NavigateUp);
                if (previous == candidate) {
                    continue;
                }
                const QRectF current = layout->indexGeometry(candidate);
                const QRectF target = layout->indexGeometry(previous);
                const qreal desiredY = current.top();
                const qreal maximumY = qMax<qreal>(
                    0, layout->contentHeight() - layout->height());
                if (current.isEmpty() || target.isEmpty() || desiredY <= 0
                    || desiredY >= maximumY
                    || target.bottom() - 0.01 > current.top()) {
                    continue;
                }
                layout->setContentY(desiredY);
                session->setCurrentIndex(candidate);
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                QCoreApplication::processEvents();
                if (indexHasPaintedAreaInViewport(layout, candidate)
                    && !indexHasPaintedAreaInViewport(layout, previous)) {
                    topBoundary = candidate;
                    upTarget = previous;
                    break;
                }
            }
            QVERIFY2(topBoundary >= 0,
                     qPrintable(modeName + QStringLiteral(
                         ": no exact top-edge navigation fixture")));
            panel->setProperty("pendingVisualCursorIndex", -1);
            panel->setProperty("visualCursorIndex", topBoundary);
            QCoreApplication::processEvents();
            assertPaintedCursorVisible(modeName + QStringLiteral(" Up start"));
            sendKey(QEvent::KeyPress, Qt::Key_Up, navigationModifiers);
            QCOMPARE(session->currentIndex(), upTarget);
            QVERIFY(!indexHasPaintedAreaInViewport(layout, upTarget));
            QVERIFY(panel->property("visualCursorIndex").toInt()
                    != upTarget);
            assertPaintedCursorVisible(modeName + QStringLiteral(" Up press"));
            sendKey(QEvent::KeyRelease, Qt::Key_Up, navigationModifiers);
            waitForCoordinatedReveal(
                upTarget, modeName + QStringLiteral(" Up reveal"));

            // PageDown deliberately selects a target almost one viewport away.
            // Keep the old visible highlight until the page target enters,
            // while navigation and deferred host commit already use the target.
            stopAnimation();
            layout->setContentY(0);
            session->setCurrentIndex(0);
            QVERIFY(invokeEnsureCurrentVisible(panel, false));
            QCoreApplication::processEvents();
            QTRY_COMPARE_WITH_TIMEOUT(
                panel->property("visualCursorIndex").toInt(), 0, 1000);
            sendKey(QEvent::KeyPress, Qt::Key_PageDown,
                    navigationModifiers);
            const int pageTarget = session->currentIndex();
            QVERIFY2(pageTarget > 0,
                     qPrintable(modeName + QStringLiteral(
                         ": PageDown did not advance")));
            if (animation->property("running").toBool()) {
                // Depending on the retained vertical anchor, the page target
                // can already touch the old viewport. If it is still clipped,
                // the visual cursor must remain on an intermediate item; if it
                // is visible, handing off immediately is equally correct.
                if (!indexHasPaintedAreaInViewport(layout, pageTarget)) {
                    QVERIFY(panel->property("visualCursorIndex").toInt()
                            != pageTarget);
                }
            }
            assertPaintedCursorVisible(
                modeName + QStringLiteral(" PageDown press"));
            sendKey(QEvent::KeyRelease, Qt::Key_PageDown,
                    navigationModifiers);
            waitForCoordinatedReveal(
                pageTarget, modeName + QStringLiteral(" PageDown reveal"));

            sendKey(QEvent::KeyPress, Qt::Key_PageUp,
                    navigationModifiers);
            const int previousPageTarget = session->currentIndex();
            QVERIFY2(previousPageTarget < pageTarget,
                     qPrintable(modeName + QStringLiteral(
                         ": PageUp did not move toward the start")));
            assertPaintedCursorVisible(
                modeName + QStringLiteral(" PageUp press"));
            sendKey(QEvent::KeyRelease, Qt::Key_PageUp,
                    navigationModifiers);
            waitForCoordinatedReveal(
                previousPageTarget,
                modeName + QStringLiteral(" PageUp reveal"));

            sendKey(QEvent::KeyPress, Qt::Key_End, navigationModifiers);
            QCOMPARE(session->currentIndex(), entryCount - 1);
            QVERIFY(panel->property("cursorChromeTransitionActive").toBool());
            sendKey(QEvent::KeyRelease, Qt::Key_End, navigationModifiers);
            waitForCoordinatedReveal(
                entryCount - 1, modeName + QStringLiteral(" End reveal"));
            sendKey(QEvent::KeyPress, Qt::Key_Home, navigationModifiers);
            QCOMPARE(session->currentIndex(), 0);
            QVERIFY(panel->property("cursorChromeTransitionActive").toBool());
            sendKey(QEvent::KeyRelease, Qt::Key_Home, navigationModifiers);
            waitForCoordinatedReveal(
                0, modeName + QStringLiteral(" Home reveal"));

            // A pointer press supersedes a still-running keyboard destination.
            // Freeze the animated frame, select a fully visible center item,
            // and verify that no stale pending target carries it offscreen.
            sendKey(QEvent::KeyPress, Qt::Key_PageDown,
                    navigationModifiers);
            sendKey(QEvent::KeyRelease, Qt::Key_PageDown,
                    navigationModifiers);
            QVERIFY(animation->property("running").toBool()
                    || chromeAnimation->property("running").toBool());
            if (nativeMode == MasonryLayout::Details) {
                QVERIFY(panel->property(
                            "cursorChromeTransitionActive").toBool());
                const QRectF liveRect = panel->property(
                    "cursorChromeRect").toRectF();
                layout->setDensity(25.2);
                QCoreApplication::processEvents();
                QVERIFY(panel->property(
                            "cursorChromeTransitionActive").toBool());
                QVERIFY(panel->property("cursorChromeRect").toRectF().isValid());
                QVERIFY(liveRect.isValid());
                layout->setDensity(24.2);
                QCoreApplication::processEvents();
                QVERIFY(panel->property(
                            "cursorChromeTransitionActive").toBool());
            }
            int clickedIndex = layout->indexAt(
                layout->width() / 2,
                layout->contentY() + layout->height() / 2);
            if (clickedIndex < 0) {
                const QVariantList visible = layout->visibleIndexes();
                QVERIFY(!visible.isEmpty());
                clickedIndex = visible.at(visible.size() / 2).toInt();
            }
            QVERIFY(indexHasPaintedAreaInViewport(layout, clickedIndex));
            QVERIFY(QMetaObject::invokeMethod(
                panel, "handlePointerPress", Qt::DirectConnection,
                Q_ARG(QVariant, QVariant(clickedIndex)),
                Q_ARG(QVariant, QVariant::fromValue(int(Qt::LeftButton))),
                Q_ARG(QVariant, QVariant::fromValue(int(Qt::NoModifier)))));
            QCOMPARE(session->currentIndex(), clickedIndex);
            QCOMPARE(panel->property("visualCursorIndex").toInt(),
                     clickedIndex);
            QCOMPARE(panel->property("pendingVisualCursorIndex").toInt(), -1);
            QVERIFY(!animation->property("running").toBool());
            QVERIFY(!panel->property(
                        "cursorChromeTransitionActive").toBool());
            assertPaintedCursorVisible(
                modeName + QStringLiteral(" pointer interruption"));

            if (nativeMode == MasonryLayout::Details) {
                // A manual wheel gesture has no keyboard destination. It
                // cancels both chrome and the intermediate visual identity,
                // then resumes ordinary logical-cursor scrolling semantics.
                sendKey(QEvent::KeyPress, Qt::Key_PageDown,
                        navigationModifiers);
                sendKey(QEvent::KeyRelease, Qt::Key_PageDown,
                        navigationModifiers);
                QVERIFY(panel->property(
                            "cursorChromeTransitionActive").toBool());
                QVariant wheelHandled;
                QVERIFY(QMetaObject::invokeMethod(
                    panel, "handlePanelWheel", Qt::DirectConnection,
                    Q_RETURN_ARG(QVariant, wheelHandled),
                    Q_ARG(QVariant, QVariant(18.0)),
                    Q_ARG(QVariant, QVariant(120.0)),
                    Q_ARG(QVariant, QVariant::fromValue(
                        int(Qt::NoModifier))),
                    Q_ARG(QVariant, QVariant(0.0)),
                    Q_ARG(QVariant, QVariant(0.0))));
                QVERIFY(wheelHandled.toBool());
                QVERIFY(!panel->property(
                            "cursorChromeTransitionActive").toBool());
                QCOMPARE(panel->property("pendingVisualCursorIndex").toInt(),
                         -1);
                QCOMPARE(panel->property("visualCursorIndex").toInt(),
                         session->currentIndex());
                stopAnimation();

                // Inactive panels never paint cursor chrome. Cancellation must
                // leave the row's selected/normal state intact and restoring
                // activity must return the ordinary delegate-owned cursor.
                sendKey(QEvent::KeyPress, Qt::Key_PageDown,
                        navigationModifiers);
                sendKey(QEvent::KeyRelease, Qt::Key_PageDown,
                        navigationModifiers);
                QVERIFY(animation->property("running").toBool());
                QVERIFY(panel->property(
                            "cursorChromeTransitionActive").toBool());
                panel->setProperty("showCursor", false);
                QCoreApplication::processEvents();
                QVERIFY(!panel->property(
                            "cursorChromeTransitionActive").toBool());
                auto *underlay = findVisualItem(
                    panelItem, QStringLiteral("galleryCursorChromeUnderlay"));
                auto *border = findVisualItem(
                    panelItem, QStringLiteral("galleryCursorChromeBorder"));
                QVERIFY(underlay && border);
                QVERIFY(!underlay->parentItem()->isVisible());
                QVERIFY(!border->parentItem()->isVisible());
                int visual = panel->property("visualCursorIndex").toInt();
                auto *inactiveSurface = findVisualItem(
                    panelItem, QStringLiteral("gallerySelectionSurface-%1")
                                   .arg(visual));
                if (!inactiveSurface) {
                    const QVariantList visible = layout->visibleIndexes();
                    QVERIFY(!visible.isEmpty());
                    visual = visible.at(visible.size() / 2).toInt();
                    inactiveSurface = findVisualItem(
                        panelItem,
                        QStringLiteral("gallerySelectionSurface-%1")
                            .arg(visual));
                }
                QVERIFY(inactiveSurface);
                QCOMPARE(inactiveSurface->property(
                             "visualBorderWidth").toReal(), 0.0);
                QCOMPARE(inactiveSurface->property("color").value<QColor>(),
                         QColor(QStringLiteral("#405060")));
                stopAnimation();
                session->setCurrentIndex(visual);
                panel->setProperty("visualCursorIndex", visual);
                QVERIFY(invokeEnsureCurrentVisible(panel, false));
                panel->setProperty("showCursor", true);
                QCoreApplication::processEvents();
                assertPaintedCursorVisible(
                    modeName + QStringLiteral(" active cursor restored"));
            }
        }

        // Columns swaps a bounded virtual window instead of changing contentY.
        // Compact modes deliberately settle both that window and their cursor
        // chrome atomically, without leaving an independent overlay animation.
        panel->setProperty("presentationMode", QStringLiteral("columns"));
        panel->setProperty("columnCount", 2);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Columns, 3000);
        layout->setDensity(30);
        layout->setWindowTopIndex(0);
        session->setCurrentIndex(0);
        panel->setProperty("pendingVisualCursorIndex", -1);
        panel->setProperty("visualCursorIndex", 0);
        QCoreApplication::processEvents();
        assertPaintedCursorVisible(QStringLiteral("columns PageDown start"));
        const auto assertColumnsAtomic = [&](int target,
                                              const QString &context) {
            QVERIFY2(!animation->property("running").toBool(),
                     qPrintable(context + QStringLiteral(
                         ": viewport animation is running")));
            QVERIFY2(!chromeAnimation->property("running").toBool(),
                     qPrintable(context + QStringLiteral(
                         ": cursor animation is running")));
            QVERIFY(!panel->property(
                         "cursorChromeTransitionActive").toBool());
            QCOMPARE(panel->property("pendingVisualCursorIndex").toInt(), -1);
            QCOMPARE(panel->property("visualCursorIndex").toInt(), target);
            assertPaintedCursorVisible(context);
        };

        // A three-column viewport must remain stationary while the cursor
        // traverses columns that are already visible. Only crossing from the
        // rightmost visible column into the next one advances the horizontal
        // strip, by exactly one column width.
        panel->setProperty("columnCount", 3);
        layout->setWindowTopIndex(0);
        session->setCurrentIndex(0);
        panel->setProperty("pendingVisualCursorIndex", -1);
        panel->setProperty("visualCursorIndex", 0);
        QCoreApplication::processEvents();
        const int threeColumnRows = qMax(
            1, int(std::floor((layout->height()
                - layout->paddingTop() - layout->paddingBottom())
                / layout->density())));
        const qreal threeColumnOffset = layout->columnStride();
        for (int visibleColumn = 1; visibleColumn <= 2; ++visibleColumn) {
            sendKey(QEvent::KeyPress, Qt::Key_Right);
            QCOMPARE(session->currentIndex(),
                     visibleColumn * threeColumnRows);
            QCOMPARE(layout->contentY(), 0.0);
            assertColumnsAtomic(session->currentIndex(),
                                QStringLiteral("columns visible Right"));
            sendKey(QEvent::KeyRelease, Qt::Key_Right);
        }
        sendKey(QEvent::KeyPress, Qt::Key_Right);
        QCOMPARE(session->currentIndex(), 3 * threeColumnRows);
        QVERIFY(qAbs(layout->contentY() - threeColumnOffset) < 0.01);
        assertColumnsAtomic(session->currentIndex(),
                            QStringLiteral("columns edge Right"));
        sendKey(QEvent::KeyRelease, Qt::Key_Right);

        panel->setProperty("columnCount", 2);
        layout->setWindowTopIndex(0);
        session->setCurrentIndex(0);
        panel->setProperty("pendingVisualCursorIndex", -1);
        panel->setProperty("visualCursorIndex", 0);
        QCoreApplication::processEvents();

        sendKey(QEvent::KeyPress, Qt::Key_PageDown);
        const int columnsPageTarget = session->currentIndex();
        QVERIFY(columnsPageTarget > 0);
        QVERIFY(layout->windowTopIndex() > 0);
        assertColumnsAtomic(columnsPageTarget,
                            QStringLiteral("columns PageDown"));
        sendKey(QEvent::KeyRelease, Qt::Key_PageDown);

        sendKey(QEvent::KeyPress, Qt::Key_PageUp);
        QCOMPARE(session->currentIndex(), 0);
        QCOMPARE(layout->windowTopIndex(), 0);
        assertColumnsAtomic(0, QStringLiteral("columns PageUp"));
        sendKey(QEvent::KeyRelease, Qt::Key_PageUp);

        const QVariantList firstWindow = layout->visibleIndexes();
        QVERIFY(firstWindow.size() >= 4);
        const int rightEdge = firstWindow.constLast().toInt();
        session->setCurrentIndex(rightEdge);
        panel->setProperty("pendingVisualCursorIndex", -1);
        panel->setProperty("visualCursorIndex", rightEdge);
        QCoreApplication::processEvents();
        const int firstWindowTop = layout->windowTopIndex();
        sendKey(QEvent::KeyPress, Qt::Key_Right);
        const int rightPageTarget = session->currentIndex();
        QVERIFY(rightPageTarget > rightEdge);
        QVERIFY(layout->windowTopIndex() > firstWindowTop);
        assertColumnsAtomic(rightPageTarget,
                            QStringLiteral("columns Right page"));
        sendKey(QEvent::KeyRelease, Qt::Key_Right);

        const int rightWindowTop = layout->windowTopIndex();
        session->setCurrentIndex(rightWindowTop);
        panel->setProperty("pendingVisualCursorIndex", -1);
        panel->setProperty("visualCursorIndex", rightWindowTop);
        QCoreApplication::processEvents();
        sendKey(QEvent::KeyPress, Qt::Key_Left);
        const int leftPageTarget = session->currentIndex();
        QVERIFY(leftPageTarget < rightWindowTop);
        QVERIFY(layout->windowTopIndex() < rightWindowTop);
        assertColumnsAtomic(leftPageTarget,
                            QStringLiteral("columns Left page"));
        sendKey(QEvent::KeyRelease, Qt::Key_Left);

        sendKey(QEvent::KeyPress, Qt::Key_End);
        QCOMPARE(session->currentIndex(), entryCount - 1);
        assertColumnsAtomic(entryCount - 1,
                            QStringLiteral("columns End"));
        sendKey(QEvent::KeyRelease, Qt::Key_End);
        sendKey(QEvent::KeyPress, Qt::Key_Home);
        QCOMPARE(session->currentIndex(), 0);
        assertColumnsAtomic(0, QStringLiteral("columns Home"));
        sendKey(QEvent::KeyRelease, Qt::Key_Home);

        runtime->shutdown();
    }

    void offscreenEntryIsReplannedForALargerPresentationTier() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString templatePath = directory.filePath(
            QStringLiteral("template.png"));
        QImage source(QSize(1024, 768), QImage::Format_RGB32);
        source.fill(QColor(QStringLiteral("#4285b4")));
        QVERIFY(source.save(templatePath));

        constexpr int entryCount = 72;
        QVariantList catalog;
        catalog.reserve(entryCount);
        for (int index = 0; index < entryCount; ++index) {
            const QString path = directory.filePath(
                QStringLiteral("image-%1.png").arg(index, 3, 10,
                                                    QLatin1Char('0')));
            QVERIFY(QFile::copy(templatePath, path));
            catalog.append(catalogEntry(index, path));
        }

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        options.thumbnailCacheByteBudget = 128 * 1024 * 1024;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-offscreen-tier"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        QObject *panel = createPanel(view, session,
                                     QStringLiteral("tierSession"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        auto *lastImage = session->model()
            ->data(session->model()->index(entryCount - 1, 0),
                   FileListModel::ImageFileRole)
            .value<ImageFile *>();
        QVERIFY(lastImage);
        QTRY_VERIFY_WITH_TIMEOUT(lastImage->fullSize().isValid(), 10000);

        panel->setProperty("presentationMode", QStringLiteral("columns"));
        layout->setDensity(22);
        layout->setColumnCount(2);
        const int columnCapacity = qMax(
            1, int(std::floor(layout->height() / layout->density()))) * 2;
        layout->setWindowTopIndex(entryCount - columnCapacity);
        layout->reReadAndDecodeThumbnails();
        QTRY_VERIFY_WITH_TIMEOUT(!lastImage->imageIdUrl().isEmpty(), 10000);
        const QString smallProviderUrl = lastImage->imageIdUrl();

        layout->setWindowTopIndex(0);
        panel->setProperty("presentationMode", QStringLiteral("grid"));
        layout->setDensity(320);
        layout->reReadAndDecodeThumbnails();
        QTest::qWait(50);
        QCOMPARE(lastImage->imageIdUrl(), smallProviderUrl);
        const quint64 storesBeforeLargeTier =
            runtime->thumbnailCacheStoreCount();

        const qreal maximumY = qMax<qreal>(
            0, layout->contentHeight() - layout->height());
        // Repeated disjoint jumps exercise the desired-set generation gate;
        // stale pages must be canceled rather than accumulating 72 requests.
        for (int iteration = 0; iteration < 6; ++iteration) {
            layout->setContentY(iteration % 2 == 0 ? maximumY : 0);
            QCoreApplication::processEvents();
        }
        layout->setContentY(maximumY);
        QCoreApplication::processEvents();
        QVERIFY(runtime->thumbnailCachePendingRequestCount() <=
                layout->overscanIndexes().size());
        QTRY_VERIFY_WITH_TIMEOUT(
            lastImage->imageIdUrl() != smallProviderUrl, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(
            runtime->thumbnailCacheStoreCount() > storesBeforeLargeTier,
            10000);
        QVERIFY(runtime->thumbnailCachePendingRequestCount() <=
                layout->overscanIndexes().size());
    }

    void cappedPanoramaFillsMasonryBrickAt175Percent() {
        if (!qEnvironmentVariableIsSet("ZOIN_TEST_NATIVE_RENDERER"))
            QSKIP("Requires the native renderer for ShaderEffect pixel validation");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString path = qEnvironmentVariable("ZOIN_TEST_MASONRY_PANORAMA");
        const bool synthetic = path.isEmpty();
        if (synthetic) {
            path = directory.filePath("panorama.png");
            // Reproduce the dimensions of the texture restored from disk.
            QImage pixels(ZoinGallery::MaximumPanelThumbnailEdge, 195, QImage::Format_RGB32);
            pixels.fill(QColor(180, 110, 50));
            QVERIFY(pixels.save(path));
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("capped-panorama");
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "cappedPanoramaSession"));
        QVERIFY(panel);
        const qreal dpr = view.devicePixelRatio();
        QCOMPARE(dpr, 1.75);
        panel->setProperty("devicePixelRatio", dpr);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDensity(240);

        QQuickItem *image = nullptr;
        QQuickItem *shader = nullptr;
        QTRY_VERIFY((image = findVisualItem(panel, "galleryThumbnailImage-0"))
                    && (shader = findVisualItem(panel, "galleryThumbnailShader-0")));
        QTRY_COMPARE(image->property("status").toInt(), 1);
        QTRY_COMPARE(qRound(image->implicitWidth()), ZoinGallery::MaximumPanelThumbnailEdge);
        const auto *layer = shader->parentItem();
        const int brickWidth = qRound(layer->width() * dpr);
        QVERIFY(brickWidth > ZoinGallery::MaximumPanelThumbnailEdge);
        QCOMPARE(qRound(shader->width() * dpr), brickWidth);
        QCOMPARE(qRound(shader->height() * dpr), qRound(layer->height() * dpr));

        auto *caption = findVisualItem(panel, "galleryMasonryLabel-0");
        QVERIFY(caption);
        const QImage frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        for (auto *leaf : {shader, caption}) {
            const QPointF origin = leaf->mapToScene(QPointF());
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        if (synthetic) {
            for (qreal x : {8 / dpr, shader->width() - 8 / dpr}) {
                const QPoint pos = (shader->mapToScene(QPointF(x, shader->height() / 2)) * dpr).toPoint();
                QVERIFY(frame.rect().contains(pos));
                const QColor color = frame.pixelColor(pos);
                QVERIFY2(color.red() > 150 && color.blue() < 80, qPrintable(color.name()));
            }
        }
        const QString captureDir = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!captureDir.isEmpty())
            QVERIFY(frame.save(captureDir + "/masonry-capped-panorama-175.png"));
        runtime->shutdown();
    }

    void opaquePngThumbnailRendersPixels() {
        if (!qEnvironmentVariableIsSet("ZG_NATIVE_RENDER"))
            QSKIP("Requires the native renderer for ShaderEffect pixel validation");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString path = qEnvironmentVariable("ZG_PNG_PROBE");
        if (path.isEmpty()) {
            path = directory.filePath("opaque.png");
            QImage image(688, 992, QImage::Format_RGB888);
            image.fill(QColor(180, 110, 50));
            QVERIFY(image.save(path));
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("opaque-png");
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 1));
        QObject *panel = createPanel(view, session, "opaquePngSession", "grid");
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDensity(240);
        QQuickItem *image = nullptr;
        QQuickItem *shader = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (image = panel->findChild<QQuickItem *>("galleryThumbnailImage-0"))
            && (shader = panel->findChild<QQuickItem *>("galleryThumbnailShader-0")), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(image->property("status").toInt(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(shader->isVisible(), 10000);
        const auto hasPixels = [&] {
            const QImage frame = view.grabWindow();
            const QPoint center = (shader->mapToScene(
                QPointF(shader->width()/2, shader->height()/2)) * view.devicePixelRatio()).toPoint();
            if (!frame.rect().contains(center)) return false;
            const QColor pixel = frame.pixelColor(center);
            return pixel.red() > pixel.blue() + 20;
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasPixels(), 10000);
        runtime->shutdown();
    }

    void vectorSourceAdmissionDoesNotRequireBitmapDimensions_data() {
        QTest::addColumn<int>("mode");
        QTest::addColumn<bool>("lightweight");
        QTest::addColumn<QString>("kind");
        for (int mode : {int(MasonryLayout::Details), int(MasonryLayout::Columns),
                         int(MasonryLayout::Grid), int(MasonryLayout::Icons),
                         int(MasonryLayout::Masonry)}) {
            for (bool lightweight : {false, true}) {
                for (const QString &kind : {QString("svg"), QString("svgz"),
                                            QString("mime"), QString("bitmap")}) {
                    const auto tag = QString("%1-%2-%3").arg(mode)
                        .arg(lightweight ? "pod" : "facade", kind).toLatin1();
                    QTest::newRow(tag.constData()) << mode << lightweight << kind;
                }
            }
        }
    }

    void vectorSourceAdmissionDoesNotRequireBitmapDimensions() {
        QFETCH(int, mode);
        QFETCH(bool, lightweight);
        QFETCH(QString, kind);
        const bool vector = kind != "bitmap";
        ImageFile image;
        ImageInfo info;
        info.path = "opaque-source-identity";
        info.source.resourceId = "opaque-resource";
        info.source.sourceKey = info.path;
        info.source.displayName = kind == "mime" ? "source.dat"
            : QString("PlayerControl+icons.%1").arg(kind == "bitmap" ? "png" : kind);
        if (kind == "mime") info.source.mimeType = "image/svg+xml";
        image.setInfo(info);
        image.setIsImage(true);
        QVERIFY(!image.fullSize().isValid());

        QStandardItemModel model(1, 1);
        model.setData(model.index(0, 0), QVariant::fromValue(&image), FileListModel::ImageFileRole);
        constexpr int snapshotRole = Qt::UserRole + 1000;
        model.setData(model.index(0, 0), QVariantMap{{"isVector", vector}}, snapshotRole);
        QQuickWindow window;
        MasonryLayout layout(window.contentItem());
        layout._model = &model;
        layout._presentationMode = MasonryLayout::PresentationMode(mode);
        layout._bricks.resize(1);
        layout._bricks[0].modelIsImage = true;
        layout._bricks[0].previewGeometry = QRectF(0, 0, 120, 80);
        layout._bricks[0].image = lightweight ? nullptr : &image;
        layout._delegateRefreshPending = false;
        layout._visualSnapshotRefresh = false;
        layout._delegateMaterializationPending = false;
        if (lightweight) {
            layout._entryIdRole = snapshotRole + 1;
            layout._sourceIndexRole = snapshotRole + 2;
            layout._localPathRole = snapshotRole + 3;
            layout._entryNameRole = snapshotRole + 4;
            layout._knownImageSizeRole = snapshotRole + 5;
            layout._visualSnapshotRole = snapshotRole;
            QVERIFY(layout.canUseLightweightRows());
        }
        QList<ImageDecodeRequest> requests;
        layout.planThumbnailForIndex(0, true, requests, false);
        QCOMPARE(requests.size(), vector ? qsizetype(1) : qsizetype(0));
        if (vector) {
            QVERIFY(requests[0].targetSize.isValid());
            QVERIFY(!requests[0].targetSize.isEmpty());
            QVERIFY(requests[0].highPriority);
            QVERIFY(!requests[0].viewerRequest);
            QCOMPARE(requests[0].info.sourceIdentity(), info.sourceIdentity());
        } else if (lightweight) {
            QVERIFY(!layout._bricks[0].image);
        }
        layout._model = nullptr;
    }

    void svgThumbnailsRetainVectorGeometryAcrossPreviewResizes() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString svgPath = directory.filePath(
            QStringLiteral("vector-thumbnail.svg"));
        QFile svgFile(svgPath);
        QVERIFY(svgFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const QByteArray svg = R"SVG(<svg xmlns="http://www.w3.org/2000/svg" width="24" height="24" viewBox="0 0 24 24"><rect width="24" height="24" fill="#4f9bd8"/><circle cx="12" cy="12" r="7" fill="#f4d35e"/></svg>)SVG";
        QCOMPARE(svgFile.write(svg), qint64(svg.size()));
        svgFile.close();

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 1;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("svg-thumbnail-resolution"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(
            {catalogEntry(0, svgPath)}, 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("svgThumbnailSession"),
            QStringLiteral("grid"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", 1.75);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        layout->setDensity(180);

        QQuickItem *vector = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (vector = panel->findChild<QQuickItem *>("galleryVectorSurface")), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(vector->parentItem()->property("sourceStatus").toInt(), 1, 10000);
        QVERIFY(!panel->findChild<QQuickItem *>("galleryThumbnailImage-0"));
        QVERIFY(!panel->findChild<QQuickItem *>("galleryThumbnailShader-0"));
        QPointer<QQuickItem> retained(vector);
        // The generated geometry is hosted by a Loader using sourceComponent.
        // Its URL belongs to the enclosing vector surface, not Loader::source.
        auto *surface = vector->parentItem();
        const QUrl source = surface->property("source").toUrl();
        QVERIFY(!source.isEmpty());
        QCOMPARE(source, session->vectorSourceAt(0));
        const auto sourceProperty = surface->metaObject()->property(
            surface->metaObject()->indexOfProperty("source"));
        QSignalSpy changes(surface, sourceProperty.notifySignal());
        QVERIFY(changes.isValid());
        const qreal initialWidth = vector->width();
        layout->setDensity(240);
        QTRY_VERIFY(vector->width() > initialWidth);
        QCOMPARE(panel->findChild<QQuickItem *>("galleryVectorSurface"), retained.data());
        QCOMPARE(surface->property("source").toUrl(), source);
        QCOMPARE(changes.count(), 0);
        QVERIFY(!panel->findChild<QQuickItem *>("galleryThumbnailImage-0"));
        QVERIFY(!panel->findChild<QQuickItem *>("galleryThumbnailShader-0"));

        runtime->shutdown();
    }

    void sparseExternalMetadataCompletionPublishesThumbnailWithoutViewportChange() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const QString templatePath = directory.filePath(
            QStringLiteral("template.png"));
        const QString delayedPath = directory.filePath(
            QStringLiteral("delayed.png"));
        QImage source(QSize(256, 256), QImage::Format_RGB32);
        source.fill(QColor(QStringLiteral("#4f7cac")));
        QVERIFY(source.save(templatePath));
        const QFileInfo templateInfo(templatePath);
        QVERIFY(templateInfo.size() > 0);
        QVERIFY(!QFileInfo::exists(delayedPath));

        // Keep the delayed row in the bounded one-row Masonry metadata
        // overscan. The planner no longer prefetches an entire extra viewport
        // on each side merely to exercise this completion path.
        constexpr int imageRow = 6;
        constexpr qint64 sourceVersion = 7'654'321'000'000;
        QVariantList catalog;
        catalog.reserve(imageRow + 1);
        for (int row = 0; row < imageRow; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("sparse-folder-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("Folder %1").arg(row)},
                {QStringLiteral("isDir"), true},
                {QStringLiteral("isImage"), false},
                {QStringLiteral("selected"), false},
                {QStringLiteral("mtimeNs"), qint64(row + 1)},
                {QStringLiteral("size"), qint64(0)},
            });
        }
        catalog.append(QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("delayed-image")},
            {QStringLiteral("index"), imageRow},
            {QStringLiteral("name"), QStringLiteral("delayed.png")},
            {QStringLiteral("localPath"), delayedPath},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("selected"), false},
            {QStringLiteral("mtimeNs"), sourceVersion},
            {QStringLiteral("size"), templateInfo.size()},
        });

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 1;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-sparse-delayed-metadata"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        auto *external = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(external);
        auto *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QObject *panel = createPanel(
            view, session, QStringLiteral("sparseMetadataSession"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), imageRow + 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->width() > 100 &&
                                 layout->height() > 100, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->overscanIndexes().contains(imageRow), 5000);

        auto *image = session->model()
            ->data(session->model()->index(imageRow, 0),
                   FileListModel::ImageFileRole)
            .value<ImageFile *>();
        QVERIFY(image);

        // Let the missing-file metadata probe and GalleryPanel's one-time
        // callLater re-read both finish. This leaves the image in the active
        // viewport plan with no fullSize and therefore no decode request.
        QTRY_VERIFY_WITH_TIMEOUT(
            external->metadataSubmittedBatchCount() > 0, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(external->metadataPendingRequestCount(),
                                  qsizetype(0), 5000);
        // Also let the 120 ms initial width-settle decode timer expire; it is
        // an independent forced re-read and would mask the missing metadata
        // completion re-plan this test targets.
        QTest::qWait(200);
        QVERIFY(!image->fullSize().isValid());
        QVERIFY(image->imageIdUrl().isEmpty());

        const QVariantList visibleBefore = layout->visibleIndexes();
        const QVariantList overscanBefore = layout->overscanIndexes();
        const qreal contentYBefore = layout->contentY();

        // Materialize the source only after the automatic probe is known to
        // be complete, then inject the same completion a delayed decoder
        // would publish. The square dimensions deliberately match the
        // placeholder aspect ratio so rewrap keeps the viewport index sets
        // unchanged; metadata completion itself must re-plan the thumbnail.
        QVERIFY(QFile::copy(templatePath, delayedPath));
        ImageInfo info;
        info.path = delayedPath;
        info.lastModified = QDateTime::fromMSecsSinceEpoch(
            sourceVersion / 1'000'000, QTimeZone::UTC);
        info.fileSize = templateInfo.size();
        info.sourceVersionToken = QString::number(sourceVersion);
        info.imageSize = source.size();
        info.orientation = ExifOrientation::Horizontal;
        info.requestNamespace = session->sessionId();
        decodeManager->imageInfoReady(info);

        QTRY_COMPARE_WITH_TIMEOUT(image->fullSize(), source.size(), 5000);
        QVERIFY(external->data(external->index(imageRow, 0),
            ZoinGallery::ExternalCatalogModel::VisualSnapshotRole).toMap()
            .value("imageDimensionsKnown").toBool());
        QCOMPARE(layout->contentY(), contentYBefore);
        QCOMPARE(layout->visibleIndexes(), visibleBefore);
        QCOMPARE(layout->overscanIndexes(), overscanBefore);
        QTRY_VERIFY_WITH_TIMEOUT(!image->imageIdUrl().isEmpty(), 10000);
    }

    void masonryThumbnailsConvergeAfterCatalogReorder() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QString sourceDirectory = qEnvironmentVariable("ZOIN_THUMBNAIL_REGRESSION_DIR");
        if (sourceDirectory.isEmpty()) {
            sourceDirectory = directory.path();
            for (int i = 0; i < 80; ++i) {
                QImage image(i % 4 == 1 ? QSize(384, 512) : QSize(512, 384),
                             QImage::Format_RGB32);
                image.fill(QColor::fromHsv(i * 13 % 360, 160, 200));
                QVERIFY(image.save(directory.filePath(QStringLiteral("image-%1.png")
                                                     .arg(i, 3, 10, QLatin1Char('0')))));
            }
        }
        const QFileInfoList files = QDir(sourceDirectory).entryInfoList(
            {QStringLiteral("*.jpg"), QStringLiteral("*.png")}, QDir::Files, QDir::Name);
        QVERIFY(files.size() >= 20);
        QVariantList catalog;
        for (int row = 0; row < files.size(); ++row) {
            catalog.append(catalogEntry(row, files.at(row).absoluteFilePath()));
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 4;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *left = runtime->createExternalSession(QStringLiteral("convergence-left"));
        auto *right = runtime->createExternalSession(QStringLiteral("convergence-right"));
        QVariantList provisionalCatalog;
        for (int row = 0; row < catalog.size(); row += 3) {
            auto entry = catalog.at(row).toMap();
            entry.insert(QStringLiteral("index"), provisionalCatalog.size());
            provisionalCatalog.append(entry);
        }
        QVERIFY(left->applyExternalCatalog(provisionalCatalog, 1));
        QVERIFY(right->applyExternalCatalog(catalog, 1));
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        view.engine()->rootContext()->setContextProperty(QStringLiteral("leftSession"), left);
        view.engine()->rootContext()->setContextProperty(QStringLiteral("rightSession"), right);
        auto *component = new QQmlComponent(view.engine(), &view);
        const QUrl url(QStringLiteral("inline:ThumbnailConvergence.qml"));
        component->setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            Item {
                width: 1280; height: 720
                GalleryPanel {
                    objectName: "leftPanel"
                    width: 640; height: 720
                    session: leftSession
                    presentationMode: "masonry"
                    autoFocus: false
                }
                GalleryPanel {
                    objectName: "rightPanel"
                    x: 640; width: 640; height: 720
                    session: rightSession
                    presentationMode: "masonry"
                    autoFocus: false
                }
            }
        )QML", url);
        QTRY_VERIFY_WITH_TIMEOUT(component->isReady(), 5000);
        QObject *root = component->create();
        QVERIFY(root);
        view.setContent(url, component, root);
        view.show();
        auto *panel = root->findChild<QQuickItem *>(QStringLiteral("leftPanel"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleIndexes().isEmpty(), 5000);
        const auto missingThumbnails = [&]() {
            QStringList missing;
            for (const QVariant &value : layout->visibleIndexes()) {
                const int row = value.toInt();
                const QModelIndex index = left->model()->index(row, 0);
                auto *brick = layout->itemForIndex(row);
                auto *thumbnail = brick ? brick->findChild<QQuickItem *>(
                    QStringLiteral("galleryThumbnail-%1").arg(row)) : nullptr;
                const QString modelUrl = index.data(FileListModel::ImageIdUrlRole).toString();
                const QString visualUrl = thumbnail ? thumbnail->property("source").toUrl().toString() : QString();
                if (modelUrl.isEmpty() || visualUrl != modelUrl) {
                    missing.append(QStringLiteral("row=%1 model=%2 visual=%3 size=%4x%5")
                        .arg(row).arg(modelUrl, visualUrl)
                        .arg(index.data(FileListModel::ImageFullSizeRole).toSize().width())
                        .arg(index.data(FileListModel::ImageFullSizeRole).toSize().height()));
                }
            }
            return missing.join(QLatin1Char('\n'));
        };
        QTRY_VERIFY2_WITH_TIMEOUT(missingThumbnails().isEmpty(), qPrintable(missingThumbnails()), 15000);
        // Directory enumeration adds rows between already visible entries.
        // Rewraps during these insertions must keep the same image facades.
        QVERIFY(left->applyExternalCatalog(catalog, 2));
        QTRY_VERIFY2_WITH_TIMEOUT(missingThumbnails().isEmpty(), qPrintable(missingThumbnails()), 15000);
        for (int cycle = 0; cycle < 3; ++cycle) {
            std::reverse(catalog.begin(), catalog.end());
            for (int row = 0; row < catalog.size(); ++row) {
                auto entry = catalog.at(row).toMap();
                entry.insert(QStringLiteral("index"), row);
                catalog[row] = entry;
            }
            QVERIFY(left->applyExternalCatalog(catalog, cycle + 3));
            for (qreal fraction : {0.1, 0.3, 0.1, 0.0}) {
                layout->setContentY(qMax<qreal>(0, layout->contentHeight() - layout->height()) * fraction);
                QTRY_VERIFY2_WITH_TIMEOUT(missingThumbnails().isEmpty(), qPrintable(missingThumbnails()), 15000);
            }
        }
    }

    void metadataPlanningIsViewportScopedAndBounded() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString templatePath = directory.filePath(
            QStringLiteral("template.png"));
        QImage source(QSize(24, 18), QImage::Format_RGB32);
        source.fill(QColor(QStringLiteral("#6b7280")));
        QVERIFY(source.save(templatePath));

        constexpr int entryCount = 180;
        QVariantList catalog;
        catalog.reserve(entryCount);
        for (int index = 0; index < entryCount; ++index) {
            const QString path = directory.filePath(
                QStringLiteral("metadata-%1.png").arg(
                    index, 3, 10, QLatin1Char('0')));
            QVERIFY(QFile::copy(templatePath, path));
            catalog.append(catalogEntry(index, path));
        }

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 1;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-metadata-window"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        int metadataResults = 0;
        int metadataFlushResults = 0;
        connect(decodeManager, &DecodeManager::imageInfoReady, this,
                [&](const ImageInfo &info) {
                    if (info.requestNamespace != session->sessionId()) {
                        return;
                    }
                    ++metadataResults;
                    if (info.isLast) {
                        ++metadataFlushResults;
                    }
                });
        auto *external = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(external);

        // Construct the renderer directly in a fixed mode. In particular,
        // GallerySession::ensurePreviews must not enqueue a catalog scan before
        // the declarative presentation binding has reached MasonryLayout.
        QObject *panel = createPanel(
            view, session, QStringLiteral("metadataSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Details, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->overscanIndexes().isEmpty(), 5000);

        const auto imageAt = [session](int row) {
            return session->model()
                ->data(session->model()->index(row, 0),
                       FileListModel::ImageFileRole)
                .value<ImageFile *>();
        };
        ImageFile *first = imageAt(0);
        ImageFile *last = imageAt(entryCount - 1);
        QVERIFY(first);
        QVERIFY(last);
        QTRY_VERIFY_WITH_TIMEOUT(first->fullSize().isValid(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!first->imageIdUrl().isEmpty(), 10000);
        QVERIFY2(!first->image().isNull() ||
                     !first->imageIdUrl().isEmpty(),
                 "Details did not publish its visible image thumbnail");
        QVERIFY2(!last->fullSize().isValid(),
                 "Details queued metadata outside visible + overscan");
        QVERIFY(external->metadataPeakPendingRequestCount() > 0);
        QVERIFY(external->metadataPeakPendingRequestCount() <=
                external->metadataRequestLimit());

        // Masonry needs catalog aspect ratios, but its background scan keeps
        // no more than a fixed admission window in DecodeManager while
        // visible rows retain priority.
        panel->setProperty("presentationMode", QStringLiteral("masonry"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Masonry, 5000);
        layout->reReadAndDecodeThumbnails();
        QCoreApplication::processEvents();
        QVERIFY(external->metadataPendingRequestCount() > 0);

        // Leaving Masonry revokes that catalog-wide lease. Already admitted
        // work may finish, but a fixed renderer must not refill the queue or
        // probe the distant tail of the catalog.
        panel->setProperty("presentationMode", QStringLiteral("details"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Details, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(external->metadataPendingRequestCount(),
                                  qsizetype(0), 10000);
        QVERIFY2(!last->fullSize().isValid(),
                 "Details kept the previous Masonry catalog scan alive");

        // Re-entering Masonry resumes the saved catalog cursor. Repeated
        // viewport/dataChanged plans keep renewing the cheap true marker, so
        // the scan cannot be paused by its own incremental results.
        panel->setProperty("presentationMode", QStringLiteral("masonry"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Masonry, 5000);
        layout->reReadAndDecodeThumbnails();
        QTRY_VERIFY_WITH_TIMEOUT(last->fullSize().isValid(), 15000);
        QTRY_COMPARE_WITH_TIMEOUT(metadataResults, entryCount, 5000);
        QVERIFY(external->metadataPeakPendingRequestCount() <=
                external->metadataRequestLimit());
        // Low-watermark admission must produce chunky metadata batches. A
        // one-item refill would mark practically every result TimeToFlush and
        // repeatedly finalize/re-wrap the incremental Masonry row.
        QVERIFY2(metadataFlushResults <= 16,
                 qPrintable(QStringLiteral(
                     "metadata scan produced %1 flush batches for %2 rows")
                     .arg(metadataFlushResults).arg(entryCount)));
        QCOMPARE(quint64(metadataFlushResults),
                 external->metadataSubmittedBatchCount());
        QVERIFY(external->metadataSubmittedBatchCount() <= 16);
    }

    void detailsExtensionsReserveThreeCharacters_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<int>("columns");
        QTest::newRow("details") << QString("details") << 2;
        QTest::newRow("columns-2") << QString("columns") << 2;
        QTest::newRow("columns-3") << QString("columns") << 3;
    }

    void detailsExtensionsReserveThreeCharacters() {
        QFETCH(QString, mode);
        QFETCH(int, columns);
        const QStringList extensions{"c", "gz", "jpg", "iiii", "markdown", "verylongextension"};
        QVariantList catalog;
        for (int i = 0; i < extensions.size(); ++i) {
            catalog.append(QVariantMap{{"entryId", QString::number(i)}, {"index", i},
                {"name", "file." + extensions[i]}, {"displayBaseName", "file"},
                {"displayExtension", extensions[i]}, {"isDir", false}, {"isImage", false}});
        }
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("details-extension-alignment");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = createPanel(view, session, "extensionAlignmentSession", mode);
        QVERIFY(panel);
        panel->setProperty("columnCount", columns);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("separateFileExtensions", true);
        const qreal dpr = view.devicePixelRatio();
        for (const int fontSize : {12, 18}) {
            QVERIFY(setPanelObjectProperties(panel, "metrics", {
                {"detailsSecondaryFontPixelSize", fontSize},
                {"panelFontPixelSize", fontSize}}));
            QTest::qWait(100);
            QQuickItem *first = nullptr;
            QTRY_VERIFY((first = panel->findChild<QQuickItem *>("galleryExtension-0")));
            const QFontMetricsF metrics(first->property("font").value<QFont>());
            const qreal expectedWidth = qRound(metrics.horizontalAdvance("MMM") * 57 / 67 * dpr) / dpr;
            QVERIFY2(qAbs(first->width() - expectedWidth) <= 1 / dpr,
                     qPrintable(QString("extension lane %1, expected %2; font %3")
                         .arg(first->width()).arg(expectedWidth).arg(fontSize)));
            const qreal left = first->mapToScene(QPointF()).x();
            const qreal right = left + first->width();
            if (mode == "details") {
                auto *size = panel->findChild<QQuickItem *>("gallerySize-0");
                QVERIFY(size);
                const qreal inset = panel->property("detailsRowInset").toReal();
                QVERIFY(qAbs(size->mapToScene(QPointF()).x() - right - inset * 2) <= 1 / dpr);
            }
            for (int i = 0; i < extensions.size(); ++i) {
                auto *label = panel->findChild<QQuickItem *>(QString("galleryExtension-%1").arg(i));
                QVERIFY(label);
                QCOMPARE(label->property("text").toString(), extensions[i]);
                const QPointF origin = label->mapToScene(QPointF());
                auto *bounds = label->findChild<QQuickItem *>(QString("galleryExtensionBounds-%1").arg(i));
                QVERIFY(!bounds);
                const bool fits = metrics.horizontalAdvance(extensions[i]) <= first->width();
                QCOMPARE(label->property("horizontalAlignment").toInt(),
                         int(fits ? Qt::AlignLeft : Qt::AlignRight));
                if (fits)
                    QCOMPARE(origin.x(), left);
                QVERIFY(qAbs(origin.x() + label->width() - right) < .01);
                QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
                QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
                QCOMPARE(label->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
                QCOMPARE(label->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
            }
            QVERIFY(view.grabWindow().save(QDir::temp().filePath(
                QString("f4-%1-%2-extensions-%3.png").arg(mode).arg(columns).arg(fontSize))));
        }
        runtime->shutdown();
    }

    void separateExtensionsUseADedicatedRightAlignedField() {
        const QVariantList catalog{
            QVariantMap{
                {QStringLiteral("entryId"), QStringLiteral("archive")},
                {QStringLiteral("index"), 0},
                {QStringLiteral("name"), QStringLiteral("archive.tar.gz")},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), false},
                {QStringLiteral("size"), qint64(4096)},
                {QStringLiteral("displayBaseName"),
                 QStringLiteral("archive.tar")},
                {QStringLiteral("displayExtension"), QStringLiteral("gz")},
                {QStringLiteral("sizeText"), QStringLiteral("4 KiB")},
            },
            QVariantMap{
                {QStringLiteral("entryId"), QStringLiteral("photo")},
                {QStringLiteral("index"), 1},
                {QStringLiteral("name"), QStringLiteral("photo.js")},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), false},
                {QStringLiteral("size"), qint64(8192)},
                {QStringLiteral("displayBaseName"), QStringLiteral("photo")},
                {QStringLiteral("displayExtension"),
                 QStringLiteral("js")},
                {QStringLiteral("sizeText"), QStringLiteral("8 KiB")},
            },
        };

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("layout-separated-extensions"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QObject *panel = createPanel(
            view, session, QStringLiteral("extensionSession"),
            QStringLiteral("details"));
        QVERIFY(panel);

        auto findItem = [panel](const QString &name) {
            return panel->findChild<QQuickItem *>(name);
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            findItem(QStringLiteral("galleryBaseName-0")), 5000);
        QQuickItem *base0 = findItem(QStringLiteral("galleryBaseName-0"));
        QQuickItem *extension0 = findItem(
            QStringLiteral("galleryExtension-0"));
        QQuickItem *extension1 = findItem(
            QStringLiteral("galleryExtension-1"));
        QQuickItem *size0 = findItem(QStringLiteral("gallerySize-0"));
        QVERIFY(base0);
        QVERIFY(extension0);
        QVERIFY(extension1);
        QVERIFY(size0);

        // The standalone/default contract remains the combined filename.
        QCOMPARE(base0->property("text").toString(),
                 QStringLiteral("archive.tar.gz"));
        QVERIFY(!extension0->isVisible());

        panel->setProperty("separateFileExtensions", true);
        QTRY_COMPARE_WITH_TIMEOUT(base0->property("text").toString(),
                                  QStringLiteral("archive.tar"), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(extension0->isVisible(), 3000);
        QCOMPARE(extension0->property("text").toString(),
                 QStringLiteral("gz"));
        QCOMPARE(extension1->property("text").toString(),
                 QStringLiteral("js"));
        QCOMPARE(extension0->property("horizontalAlignment").toInt(),
                 int(Qt::AlignLeft));
        QTRY_VERIFY_WITH_TIMEOUT(
            extension0->x() + extension0->width() <=
                size0->x() + 0.51,
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(extension0->x() + extension0->width()
                 + panel->property("detailsRowInset").toReal()
                 + panel->property("detailsHeaderCellInset").toReal()
                 - size0->x()) <= 0.51,
            3000);
        QVERIFY(qAbs(extension0->x() - extension1->x()) <= 0.51);
        QVERIFY(qAbs(extension0->width() - extension1->width()) <= 0.51);

        // Columns uses the same split labels but no Size field; the extension
        // owns the trailing edge of each equal-width column cell.
        panel->setProperty("presentationMode", QStringLiteral("columns"));
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Columns, 3000);
        // A Loader releases the outgoing Details subtree with deleteLater().
        // During that event-loop turn QObject discovery can still see the
        // detached object. Wait for its disposal before looking up the new
        // label: alignment is now shared by both presentation modes.
        QTRY_COMPARE(panel->findChildren<QQuickItem *>(
            QStringLiteral("galleryExtension-0")).size(), 1);
        extension0 = nullptr;
        const auto extensionCandidates =
            panel->findChildren<QQuickItem *>(
                QStringLiteral("galleryExtension-0"));
        for (QQuickItem *candidate : extensionCandidates) {
            if (candidate->isVisible()) {
                extension0 = candidate;
                break;
            }
        }
        size0 = nullptr;
        const auto sizeCandidates = panel->findChildren<QQuickItem *>(
            QStringLiteral("gallerySize-0"));
        for (QQuickItem *candidate : sizeCandidates) {
            if (extension0 && candidate->parentItem()
                == extension0->parentItem()) {
                size0 = candidate;
                break;
            }
        }
        QVERIFY(extension0);
        QCOMPARE(extension0->property("text").toString(), QStringLiteral("gz"));
        QCOMPARE(extension0->property("horizontalAlignment").toInt(), int(Qt::AlignLeft));
        QVERIFY(size0);
        QTRY_VERIFY_WITH_TIMEOUT(!size0->isVisible(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(extension0->parentItem(), 3000);
        const qreal extensionRight = extension0->x() + extension0->width();
        const qreal extensionParentWidth = extension0->parentItem()->width();
        QVERIFY2(qAbs(extensionRight - extensionParentWidth) <= 0.51,
                 qPrintable(QStringLiteral(
                     "extension right=%1 parent width=%2 parent=%3")
                     .arg(extensionRight).arg(extensionParentWidth)
                     .arg(extension0->parentItem()->objectName())));
    }

    void detailsScrollCpuProfile() {
        if (!qEnvironmentVariableIsSet("F4_DETAILS_SCROLL_PROFILE"))
            QSKIP("Opt-in Details scrolling CPU experiment");
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("scroll-profile"));
        QVERIFY(session);
        const QVariantMap fields{
            {"exif.exposure_time", 1.0 / 125}, {"exif.iso", 800},
            {"exif.f_number", 2.8}, {"exif.focal_length_35mm", 42},
            {"exif.lens_focal_range", QVariantMap{{"min", 24}, {"max", 70}}},
            {"exif.camera_model", "Sony ILCE"}, {"exif.lens_model", "24-70mm"},
        };
        QVariantList catalog = plainCatalog(96);
        for (int index = 0; index < catalog.size(); ++index) {
            QVariantMap row = catalog[index].toMap();
            row["displayFields"] = fields;
            row["displayBaseName"] = QStringLiteral("IMG_20260919_%1").arg(index);
            row["displayExtension"] = "dng";
            catalog[index] = row;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1, {{"metadataDeferred", true}}));
        QObject *panel = createPanel(view, session, "scrollProfileSession", "details");
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("width", 1100);
        panel->setProperty("height", 1050);
        QVariantList columns{
            QVariantMap{{"id", "name"}, {"role", "name"}, {"width", 42}},
            QVariantMap{{"id", "size"}, {"role", "size"}, {"width", 12}},
        };
        QVariantList descriptors;
        for (auto field = fields.cbegin(); field != fields.cend(); ++field) {
            columns.append(QVariantMap{{"id", field.key()}, {"role", field.key()}, {"width", 10}});
            descriptors.append(QVariantMap{{"id", field.key()}, {"kind", "text"}});
        }
        panel->setProperty("fileFieldDescriptors", descriptors);
        panel->setProperty("columnSchema", columns);
        view.resize(1100, 1050);
        view.show();
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDensity(22);
        QTest::qWait(500);
        QVERIFY(layout->visibleIndexes().size() > 35);
        QVector<double> times;
        for (int pass = 0; pass < 4; ++pass) {
            for (int step = 0; step < 120; ++step) {
                QElapsedTimer timer;
                timer.start();
                layout->setContentY(200 + (pass % 2 ? 119 - step : step) * 2.4);
                times.append(timer.nsecsElapsed() / 1000000.0);
                QCoreApplication::processEvents();
            }
        }
        std::sort(times.begin(), times.end());
        double sum = 0;
        for (double milliseconds : times)
            sum += milliseconds;
        qInfo().nospace() << "SCROLL_PROFILE dpr=" << view.devicePixelRatio()
            << " rows=" << layout->visibleIndexes().size() << " samples=" << times.size()
            << " mean_ms=" << sum / times.size() << " p50_ms=" << times[times.size() / 2]
            << " p95_ms=" << times[times.size() * 95 / 100] << " max_ms=" << times.last();
        runtime->shutdown();
    }

    void hitTestingUsesCommittedViewportCamera();
    void nativeViewportCullingUsesCameraAt175Percent();
    void nativeViewportSvgUsesCameraAt175Percent();
    void nativeScrollRetargetKeepsOneJob();
    void nativeScrollStopsAndFallsBack();
    void preciseAnimationClockPreservesQtTimeline();
    void stockAnimationClockRestoresFractionalTicks();
    void nativeFiniteMotionUsesPreciseClock();
    void nativeIdenticalRetargetKeepsDeadline();
    void renderJobRegistrationFinishedAtFirstSync();
    void genericAnimatorCompletesAcrossRestarts();
    void nativeContinuousMotionSurvivesGuiPause();
    void nativeContinuousWindowSuspensionStopsMotion_data();
    void nativeContinuousWindowSuspensionStopsMotion();
    void masonryNativeDefaultHandlesPanelInput();
    void masonryResizePreservesFirstFullyVisibleRow_data();
    void masonryResizePreservesFirstFullyVisibleRow();
    void nativeMasonryWheelHidesStaleGeometryAt175Percent();
    void nativeMasonryPageRepeatSurvivesRewrap();
    void nativeScrollFirstFrameIncludesHandoffTime();
    void nativeScrollInterruptionPreservesPose_data();
    void nativeScrollInterruptionPreservesPose();
    void nativeScrollSurvivesMetadataRewrap();
    void nativeHomeEndKeepsItsDeadlineAcrossUnpreparedRows();
    void nativeScrollClampsShrinkingGeometry();
    void nativeScrollThumbFollowsCameraDuringGuiPause();
    void nativeScrollThumbFollowsCameraDuringGuiPause_data();

    void viewportAndBricksStayOnPhysicalPixelGridAt175Percent() {
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > 0.001)
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("pixel-grid-parents"));
        QVERIFY(session->applyExternalCatalog(plainCatalog(96), 1,
                                             {{"metadataDeferred", true}}));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, QStringLiteral("pixelGridParentsSession"),
            QStringLiteral("details")));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        view.resize(813, 473);
        view.show();
        QTRY_VERIFY(layout->viewport());

        // A host can move/reparent a panel without changing its own geometry.
        auto *host = new QQuickItem(view.contentItem());
        panel->setParentItem(host);
        const auto verifyItem = [&](QQuickItem *item, bool size) {
            const qreal dpr = view.devicePixelRatio();
            const QPointF origin = item->mapToItem(view.contentItem(), QPointF());
            for (const qreal coordinate : {origin.x(), origin.y()}) {
                QVERIFY2(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < 0.001,
                         qPrintable(QStringLiteral("%1 physical coordinate=%2 mode=%3")
                             .arg(item->objectName()).arg(coordinate * dpr, 0, 'f', 6)
                             .arg(layout->presentationMode())));
            }
            QCOMPARE(item->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(item->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
            if (size) {
                for (const qreal extent : {item->width(), item->height()})
                    QVERIFY(qAbs(extent * dpr - qRound(extent * dpr)) < 0.001);
            }
        };
        for (const QString &mode : {QStringLiteral("details"), QStringLiteral("columns"),
                                   QStringLiteral("icons"), QStringLiteral("grid"),
                                   QStringLiteral("masonry")}) {
            panel->setProperty("presentationMode", mode);
            layout->setDensity(mode == QStringLiteral("details") ? 24.2 : 132.3);
            QTest::qWait(100);
            for (const QPointF &position : {QPointF(0.37, 0.23), QPointF(1.13, 2.19)}) {
                host->setPosition(position);
                for (qreal offset : {0.0, 37.13, 113.71}) {
                    layout->setContentY(offset);
                    QCoreApplication::processEvents();
                    verifyItem(layout->viewport(), false);
                    for (const QVariant &value : layout->visibleIndexes()) {
                        const int index = value.toInt();
                        auto *brick = layout->itemForIndex(index);
                        QVERIFY(brick);
                        verifyItem(brick, true);
                        const QRectF cell = brick->mapRectToItem(layout, brick->boundingRect());
                        QPointF center = cell.center();
                        if (mode == QStringLiteral("columns")) {
                            // A partial column is visible even when its center is
                            // outside the panel. Only the painted slice accepts hits.
                            const QRectF clip(layout->paddingLeft(), 0,
                                layout->columnViewportWidth(), layout->height());
                            if (!clip.contains(center))
                                QCOMPARE(layout->indexAtViewport(center.x(), center.y()), -1);
                            const QRectF painted = cell.intersected(clip);
                            QVERIFY(!painted.isEmpty());
                            center = painted.center();
                        }
                        QCOMPARE(layout->indexAtViewport(center.x(), center.y()), index);
                    }
                }
            }
        }
        runtime->shutdown();
    }

    void detailsTextColumnsRespectEmbeddedInsetsAt175Percent() {
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > 0.001) {
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        }
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-embedded-insets-pixel-grid"));
        QVERIFY(session);
        QVariantList catalog;
        for (int index = 0; index < 4; ++index) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("inset-photo-%1").arg(index)},
                {QStringLiteral("index"), index},
                {QStringLiteral("name"),
                 QStringLiteral("IMG_20260912_%1.dng").arg(index)},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), false},
                {QStringLiteral("size"), qint64(47097052 + index)},
                {QStringLiteral("displayBaseName"),
                 QStringLiteral("IMG_20260912_%1").arg(index)},
                {QStringLiteral("displayExtension"), QStringLiteral("dng")},
                {QStringLiteral("sizeText"), QStringLiteral("47 097 052")},
                {QStringLiteral("displayFields"),
                 QVariantMap{{QStringLiteral("exif.iso"), 800}}},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QObject *panel = createPanel(
            view, session, QStringLiteral("detailsInsetSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("contentHorizontalInset", 8.0);
        panel->setProperty("showDetailsHeader", false);
        panel->setProperty("separateFileExtensions", true);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("fileFieldDescriptors", QVariantList{
            QVariantMap{{QStringLiteral("id"), QStringLiteral("exif.iso")},
                        {QStringLiteral("kind"), QStringLiteral("integer")}},
        });
        panel->setProperty("columnSchema", QVariantList{
            QVariantMap{{QStringLiteral("id"), QStringLiteral("name")},
                        {QStringLiteral("role"), QStringLiteral("name")},
                        {QStringLiteral("width"), 42}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("size")},
                        {QStringLiteral("role"), QStringLiteral("size")},
                        {QStringLiteral("width"), 14}},
        });
        panel->setProperty("width", 640.0);
        panel->setProperty("height", 360.0);
        view.resize(640, 360);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(layout && panelItem);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 4, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->needScroll(), 5000);
        QQuickItem *sizeText = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (sizeText = findVisualItem(panelItem,
                QStringLiteral("gallerySize-0"))) != nullptr,
            5000);
        QTRY_VERIFY_WITH_TIMEOUT(sizeText->isVisible(), 5000);
        QTest::qWait(100);

        QQuickItem *row = sizeText->parentItem();
        QVERIFY(row);
        QQuickItem *selection = findVisualItem(
            panelItem, QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(selection);
        QQuickItem *iconSlot = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsIconSlot-0"));
        QVERIFY(iconSlot);
        const qreal dpr = view.devicePixelRatio();
        const qreal viewportLeft = layout->mapToItem(
            view.contentItem(), QPointF()).x();
        const qreal viewportRight = layout->mapToItem(
            view.contentItem(), QPointF(layout->width(), 0)).x();
        const qreal selectionLeft = selection->mapToItem(
            view.contentItem(), QPointF()).x();
        const qreal selectionRight = selection->mapToItem(
            view.contentItem(), QPointF(selection->width(), 0)).x();
        const qreal selectionLeftMarginPhysical =
            (selectionLeft - viewportLeft) * dpr;
        const qreal selectionRightMarginPhysical =
            (viewportRight - selectionRight) * dpr;
        qInfo().nospace()
            << "DETAILS_SELECTION_MARGINS_DPR175 left-physical="
            << selectionLeftMarginPhysical
            << " right-physical=" << selectionRightMarginPhysical;
        const qreal gutter = panel->property("detailsScrollBarWidth").toReal();
        QVERIFY(panel->property("reserveScrollBarSpace").toBool());
        QCOMPARE(layout->paddingRight(), gutter);
        QVERIFY(qAbs(selectionRightMarginPhysical - selectionLeftMarginPhysical
                     - (gutter - layout->paddingLeft()) * dpr) < .001);
        const qreal rowLeft = row->mapToItem(
            view.contentItem(), QPointF()).x();
        const qreal sizeRight = sizeText->mapToItem(
            view.contentItem(), QPointF(sizeText->width(), 0)).x();
        const qreal rowRight = row->mapToItem(
            view.contentItem(), QPointF(row->width(), 0)).x();
        const qreal iconLeft = iconSlot->mapToItem(
            view.contentItem(), QPointF()).x();
        const qreal leftInsetPhysical = (iconLeft - rowLeft) * dpr;
        const qreal rightInsetPhysical = (rowRight - sizeRight) * dpr;
        qInfo().nospace()
            << "DETAILS_INSET_DPR175 size-right-physical=" << sizeRight * dpr
            << " row-right-physical=" << rowRight * dpr
            << " overflow-physical=" << (sizeRight - rowRight) * dpr
            << " left-inset-physical=" << leftInsetPhysical
            << " right-inset-physical=" << rightInsetPhysical;
        QVERIFY2(sizeRight <= rowRight + 0.001,
                 qPrintable(QStringLiteral(
                     "size column right=%1 physical px, row right=%2 physical px")
                     .arg(sizeRight * dpr, 0, 'f', 3)
                     .arg(rowRight * dpr, 0, 'f', 3)));
        QVERIFY2(qAbs(leftInsetPhysical - rightInsetPhysical) < 0.001,
                 qPrintable(QStringLiteral(
                     "left inner inset=%1 physical px, right inner inset=%2 physical px")
                     .arg(leftInsetPhysical, 0, 'f', 3)
                     .arg(rightInsetPhysical, 0, 'f', 3)));

        const auto verifyLeaf = [&](const QString &objectName) {
            QQuickItem *leaf = findVisualItem(panelItem, objectName);
            QVERIFY2(leaf, qPrintable(objectName));
            QTRY_VERIFY_WITH_TIMEOUT(leaf->isVisible(), 5000);
            const QPointF origin = leaf->mapToItem(
                view.contentItem(), QPointF());
            for (qreal coordinate : {origin.x(), origin.y()}) {
                QVERIFY2(qAbs(coordinate * dpr - qRound(coordinate * dpr))
                             < 0.001,
                         qPrintable(QStringLiteral("%1 physical origin=%2")
                             .arg(objectName)
                             .arg(coordinate * dpr, 0, 'f', 6)));
            }
            for (qreal extent : {leaf->width(), leaf->height()}) {
                QVERIFY2(qAbs(extent * dpr - qRound(extent * dpr)) < 0.001,
                         qPrintable(objectName));
            }
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0))
                         - origin,
                     QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1))
                         - origin,
                     QPointF(0, 1));
            const qreal leafRight = leaf->mapToItem(
                view.contentItem(), QPointF(leaf->width(), 0)).x();
            QVERIFY2(leafRight <= rowRight + 0.001,
                     qPrintable(QStringLiteral("%1 exceeds row right edge")
                         .arg(objectName)));
        };
        for (const QString &leaf : {
                 QStringLiteral("galleryBaseName-0"),
                 QStringLiteral("galleryExtension-0"),
                 QStringLiteral("gallerySize-0"),
             }) {
            verifyLeaf(leaf);
        }
        // Also cover a metadata Text leaf after Size, as happens when the
        // embedder adds file-field columns to the same Details row.
        panel->setProperty("columnSchema", QVariantList{
            QVariantMap{{QStringLiteral("id"), QStringLiteral("name")},
                        {QStringLiteral("role"), QStringLiteral("name")},
                        {QStringLiteral("width"), 42}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("size")},
                        {QStringLiteral("role"), QStringLiteral("size")},
                        {QStringLiteral("width"), 14}},
            QVariantMap{{QStringLiteral("id"), QStringLiteral("exif.iso")},
                        {QStringLiteral("role"), QStringLiteral("exif.iso")},
                        {QStringLiteral("width"), 14},
                        {QStringLiteral("alignment"), QStringLiteral("right")}},
        });
        QQuickItem *fieldText = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (fieldText = findVisualItem(panelItem,
                QStringLiteral("galleryFileField-exif.iso-0"))) != nullptr,
            5000);
        verifyLeaf(QStringLiteral("galleryFileField-exif.iso-0"));
        // Live padding changes must give every cell the same inner margins.
        auto *presentation = panel->property("fileFieldPresentationHelper").value<QObject *>();
        QVERIFY(presentation);
        auto *extension = findVisualItem(panelItem, "galleryExtension-0");
        QVERIFY(extension);
        for (int padding : {0, 5, 13, 24}) {
            const qreal snapped = qRound(padding * dpr) / dpr;
            QVERIFY(setPanelObjectProperties(panel, "metrics", {{"columnPadding", snapped}}));
            QTest::qWait(30);
            QCOMPARE(iconSlot->x(), snapped);
            for (int index : {1, 2}) {
                QVariant x, width;
                QVERIFY(QMetaObject::invokeMethod(presentation, "detailsColumnX",
                    Q_RETURN_ARG(QVariant, x), Q_ARG(QVariant, index)));
                QVERIFY(QMetaObject::invokeMethod(presentation, "detailsColumnWidth",
                    Q_RETURN_ARG(QVariant, width), Q_ARG(QVariant, index)));
                auto *leaf = index == 1 ? sizeText : fieldText;
                QVERIFY(qAbs(leaf->x() - x.toReal() - snapped) < .001);
                QVERIFY(qAbs(x.toReal() + width.toReal()
                    - leaf->x() - leaf->width() - snapped) < .001);
            }
            QVERIFY(qAbs(sizeText->x() - extension->x() - extension->width()
                - 2 * snapped) < .001);
            for (const auto &name : {"galleryBaseName-0", "galleryExtension-0",
                                     "gallerySize-0", "galleryFileField-exif.iso-0"})
                verifyLeaf(QString::fromLatin1(name));
        }
        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(capture.save(visualCapturePath(
            QStringLiteral("gallery-details-size-inset-175.png"),
            directory.filePath(QStringLiteral("details-size-inset.png")))));
        const qreal groupInset = panel->property("groupHeaderRightInset").toReal();
        QCOMPARE(groupInset, gutter);
        QSignalSpy paddingChanges(layout, &MasonryLayout::paddingRightChanged);
        for (int height : {64, 360}) {
            view.resize(640, height);
            panel->setProperty("height", height);
            QTRY_COMPARE(layout->needScroll(), height == 64);
            QCOMPARE(layout->paddingRight(), gutter);
            QCOMPARE(panel->property("groupHeaderRightInset").toReal(), groupInset);
            const auto frame = view.grabWindow();
            QVERIFY(!frame.isNull());
            for (const auto &name : {"galleryBaseName-0", "galleryExtension-0",
                                     "gallerySize-0", "galleryFileField-exif.iso-0"}) {
                verifyLeaf(QString::fromLatin1(name));
                auto *leaf = findVisualItem(panelItem, name);
                QVERIFY(leaf);
                const QRect pixels((leaf->mapToScene(QPointF()) * dpr).toPoint(),
                                   (leaf->size() * dpr).toSize());
                QVERIFY(frame.rect().contains(pixels));
                QCOMPARE(frame.copy(pixels), capture.copy(pixels));
            }
        }
        QCOMPARE(paddingChanges.size(), 0);
        QVERIFY(panel->setProperty("reserveScrollBarSpace", false));
        QTRY_COMPARE(layout->paddingRight(), layout->paddingLeft());
        QCOMPARE(panel->property("groupHeaderRightInset").toReal(), 0.);
        QVERIFY(panel->setProperty("reserveScrollBarSpace", true));
        QTRY_COMPARE(layout->paddingRight(), gutter);
        runtime->shutdown();
    }

    void detailsRowsLeaveScrollbarGutterAt175Percent() {
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > 0.001) {
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        }
        view.resize(640, 360);
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-scrollbar-gutter-pixel-grid"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("detailsScrollbarGutterSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        QVERIFY(panel->setProperty("devicePixelRatio", view.devicePixelRatio()));
        QVERIFY(panel->setProperty("animateLayoutChanges", false));
        QVERIFY(panel->setProperty("contentHorizontalInset", 8));
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollBar = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryPanelScrollBar"));
        QVERIFY(panelItem && layout && scrollBar);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 200, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->needScroll(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(scrollBar->isVisible(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            findVisualItem(panelItem,
                QStringLiteral("gallerySelectionSurface-0")), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            findVisualItem(panelItem,
                QStringLiteral("galleryDetailsHeaderText-1")), 5000);
        QTest::qWait(100);

        QQuickItem *selection = findVisualItem(
            panelItem, QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(selection);
        const qreal dpr = view.devicePixelRatio();
        const qreal rowRight = selection->mapToItem(
            view.contentItem(), QPointF(selection->width(), 0)).x();
        const qreal scrollBarLeft = scrollBar->mapToItem(
            view.contentItem(), QPointF()).x();
        const qreal gutterPhysical = (scrollBarLeft - rowRight) * dpr;
        qInfo().nospace()
            << "DETAILS_SCROLLBAR_GUTTER_DPR175 row-right-physical="
            << rowRight * dpr
            << " scrollbar-left-physical=" << scrollBarLeft * dpr
            << " gutter-physical=" << gutterPhysical;
        const qreal panelRight = panelItem->mapToItem(
            view.contentItem(), QPointF(panelItem->width(), 0)).x();
        const qreal scrollBarRight = scrollBar->mapToItem(
            view.contentItem(), QPointF(scrollBar->width(), 0)).x();
        qInfo() << "DETAILS_SCROLLBAR_OUTER_GAP_DPR175"
                << (panelRight - scrollBarRight) * dpr;
        QVERIFY(qAbs(gutterPhysical) < 0.001);
        QVERIFY(qAbs((panelRight - scrollBarRight) * dpr) < 0.001);

        const auto verifyLeaf = [&](const QString &objectName) {
            QQuickItem *leaf = findVisualItem(panelItem, objectName);
            QVERIFY2(leaf, qPrintable(objectName));
            QTRY_VERIFY_WITH_TIMEOUT(leaf->isVisible(), 5000);
            const QPointF origin = leaf->mapToItem(
                view.contentItem(), QPointF());
            for (qreal coordinate : {origin.x(), origin.y()}) {
                QVERIFY2(qAbs(coordinate * dpr - qRound(coordinate * dpr))
                             < 0.001,
                         qPrintable(QStringLiteral("%1 physical origin=%2")
                             .arg(objectName)
                             .arg(coordinate * dpr, 0, 'f', 6)));
            }
            for (qreal extent : {leaf->width(), leaf->height()}) {
                QVERIFY2(qAbs(extent * dpr - qRound(extent * dpr)) < 0.001,
                         qPrintable(objectName));
            }
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0))
                         - origin,
                     QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1))
                         - origin,
                     QPointF(0, 1));
        };
        for (const QString &leaf : {
                 QStringLiteral("gallerySelectionSurface-0"),
                 QStringLiteral("galleryScrollBarTrack"),
                 QStringLiteral("galleryDetailsIconSlot-0"),
                 QStringLiteral("galleryBaseName-0"),
                 QStringLiteral("gallerySize-0"),
                 QStringLiteral("galleryDetailsHeaderText-0"),
                 QStringLiteral("galleryDetailsHeaderText-1"),
             }) {
            verifyLeaf(leaf);
        }

        auto *handle = scrollBar->findChild<QQuickItem *>(
            QStringLiteral("galleryScrollBarHandle"));
        QVERIFY(handle);
        const QPointF handleOrigin = handle->mapToItem(view.contentItem(), QPointF());
        for (qreal coordinate : {handleOrigin.x(), handleOrigin.y()})
            QVERIFY(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < 0.001);
        QCOMPARE(handle->mapToItem(view.contentItem(), QPointF(1, 0)) - handleOrigin,
                 QPointF(1, 0));
        QCOMPARE(handle->mapToItem(view.contentItem(), QPointF(0, 1)) - handleOrigin,
                 QPointF(0, 1));
        QCOMPARE((handleOrigin.x() - rowRight) * dpr, qreal(7));
        QCOMPARE((panelRight - handleOrigin.x() - handle->width()) * dpr, qreal(7));

        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        const QColor cursorColor = selection->property("color").value<QColor>();
        QVERIFY(cursorColor.alpha() > 0);
        const qreal rowCenterY = selection->mapToItem(
            view.contentItem(), QPointF(selection->width() / 2,
                                        selection->height() / 2)).y();
        const QPoint gutterSample(qRound(rowRight * dpr) + 2,
                                  qRound(rowCenterY * dpr));
        QVERIFY(capture.rect().contains(gutterSample));
        QVERIFY2(capture.pixelColor(gutterSample) != cursorColor,
                 "rendered selected-row fill reaches into the scrollbar gutter");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(capture.save(visualCapturePath(
            QStringLiteral("gallery-details-scrollbar-gutter-175.png"),
            directory.filePath(QStringLiteral("details-scrollbar-gutter.png")))));
        const QPoint grab = scrollBar->mapToScene(
            QPointF(scrollBar->width() / 2, 10)).toPoint();
        QTest::mouseMove(&view, grab);
        QTRY_VERIFY(scrollBar->property("hovered").toBool());
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, grab);
        QTRY_VERIFY(scrollBar->property("pressed").toBool());
        QTest::mouseMove(&view, grab + QPoint(0, 80));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, grab + QPoint(0, 80));
        QTRY_VERIFY(layout->contentY() > 0);
        runtime->shutdown();
    }

    void videoFieldColumnsStaySharpAt175Percent() {
        const QFont originalFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([originalFont] {
            QGuiApplication::setFont(originalFont);
        });
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
#endif
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > .001) QSKIP("Requires 175% scale");
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("video-field-columns");
        const QStringList ids{"media.duration", "media.bitrate", "media.format", "video.codec",
            "video.bitrate", "video.resolution", "video.frame_rate", "audio.codec", "audio.bitrate"};
        const QStringList titles{"Duration", "Overall bitrate", "Container", "Video codec", "Video bitrate",
            "Resolution", "Frame rate", "Audio codec", "Audio bitrate"};
        const QStringList expected{"12.5 s", "1.6 Mb/s", "MPEG-4", "H.264", "1.5 Mb/s",
            "1920×1080", "29.97 fps", "AAC", "128 kb/s"};
        const QVariantList values{12.5, 1600000.0, "MPEG-4", "H.264", 1500000.0,
            "1920×1080", 29.97, "AAC", 128000.0};
        QVariantMap fields;
        QVariantList descriptors;
        QVariantList columns{
            QVariantMap{{"id", "name"}, {"role", "name"}, {"title", "Name"}, {"width", 20}},
            QVariantMap{{"id", "size"}, {"role", "size"}, {"title", "Size"}, {"width", 16}}};
        for (int i = 0; i < ids.size(); ++i) {
            fields.insert(ids[i], values[i]);
            const bool numeric = i == 0 || i == 1 || i == 4 || i == 6 || i == 8;
            descriptors.append(QVariantMap{{"id", ids[i]}, {"kind", numeric ? "number" : "text"},
                {"format", i == 0 ? "duration" : i == 1 || i == 4 || i == 8 ? "bitrate" : i == 6 ? "quantity" : "text"},
                {"unit", i == 0 ? "s" : i == 6 ? "fps" : ""}, {"precision", 3}});
            columns.append(QVariantMap{{"id", ids[i]}, {"role", ids[i]}, {"title", titles[i]}, {"width", 16}});
        }
        auto catalog = plainCatalog(96);
        for (auto &row : catalog) {
            auto entry = row.toMap();
            entry["displayFields"] = fields;
            row = entry;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "videoFieldSession", "details"));
        QVERIFY(panel);
#if defined(Q_OS_WIN)
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
#endif
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("fileFieldDescriptors", descriptors);
        panel->setProperty("columnSchema", columns);
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(1900, 650);
        view.show();
        QTest::qWait(150);
        const auto verify = [&] {
            for (int i = 0; i < ids.size(); ++i) {
                auto *leaf = findVisualItem(panel, QString("galleryFileField-%1-0").arg(ids[i]));
                QVERIFY(leaf && leaf->isVisible());
                QCOMPARE(leaf->property("text").toString(), expected[i]);
            }
            int leaves = 0;
            const auto walk = [&](auto &&self, QQuickItem *item) -> void {
                if (item->isVisible() && item->property("renderType").isValid()) {
                    ++leaves;
                    QVERIFY(!item->objectName().isEmpty());
                    const auto origin = item->mapToItem(view.contentItem(), QPointF());
                    for (qreal value : {origin.x(), origin.y()})
                        QVERIFY2(qAbs(value*1.75-qRound(value*1.75)) < .001,
                            qPrintable(QString("%1 physical=%2").arg(item->objectName()).arg(value*1.75,0,'f',6)));
                    QCOMPARE(item->mapToItem(view.contentItem(), {1,0})-origin, QPointF(1,0));
                    QCOMPARE(item->mapToItem(view.contentItem(), {0,1})-origin, QPointF(0,1));
                }
                for (auto *child : item->childItems()) self(self, child);
            };
            walk(walk, panel);
            QVERIFY(leaves >= 20);
        };
        verify();
        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        for (const auto &id : ids) {
            auto *leaf = findVisualItem(panel, QString("galleryFileField-%1-0").arg(id));
            QVERIFY(leaf);
            const QRectF bounds = leaf->mapRectToItem(view.contentItem(), leaf->boundingRect());
            const QRect pixels(qFloor(bounds.x() * 1.75), qFloor(bounds.y() * 1.75),
                               qCeil(bounds.width() * 1.75), qCeil(bounds.height() * 1.75));
            const QImage text = capture.copy(pixels.intersected(capture.rect()));
            int ink = 0;
            for (int y = 0; y < text.height(); ++y)
                for (int x = 0; x < text.width(); ++x) {
                    const QColor color = text.pixelColor(x, y);
                    ink += color.red() > 150 && color.green() > 150 && color.blue() > 150;
                }
            QVERIFY2(ink > 4, qPrintable(id + " has no rendered text"));
        }
        QTemporaryDir directory;
        QVERIFY(capture.save(visualCapturePath("gallery-video-fields-175.png", directory.filePath("video-fields.png"))));
        view.resize(1800, 600);
        QTest::qWait(150);
        verify();
        runtime->shutdown();
    }

    void detailsFileFieldLeavesStayOnPhysicalPixelGridAt175Percent() {
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > 0.001) {
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString imagePath = directory.filePath(QStringLiteral("pixel-grid.png"));
        QImage image(64, 64, QImage::Format_RGB32);
        image.fill(QColor(30, 130, 200));
        QVERIFY(image.save(imagePath));
        view.engine()->addImageProvider(QStringLiteral("field-grid"), new CompactIconProvider(true));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-file-field-pixel-grid"));
        QVERIFY(session);
        const QVariantMap fields{
            {QStringLiteral("exif.exposure_time"), 1.0 / 125.0},
            {QStringLiteral("exif.iso"), 800},
            {QStringLiteral("exif.f_number"), 2.8},
            {QStringLiteral("exif.focal_length_35mm"), 75.0},
            {QStringLiteral("exif.lens_focal_range"),
             QVariantMap{{QStringLiteral("min"), 24.0},
                         {QStringLiteral("max"), 70.0}}},
            {QStringLiteral("exif.camera_model"), QStringLiteral("Canon R5")},
            {QStringLiteral("exif.lens_model"),
             QStringLiteral("RF 24-70mm")},
        };
        QVariantList catalog{QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("field-photo")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("photo.jpg")},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), false},
            {QStringLiteral("size"), qint64(1536)},
            {QStringLiteral("displayBaseName"), QStringLiteral("photo")},
            {QStringLiteral("displayExtension"), QStringLiteral("jpg")},
            {QStringLiteral("sizeText"), QStringLiteral("1.5 KiB")},
            {QStringLiteral("displayFields"), fields},
        }};
        for (int index = 1; index < 96; ++index) {
            QVariantMap row = catalog.first().toMap();
            row[QStringLiteral("entryId")] = QStringLiteral("field-photo-%1").arg(index);
            row[QStringLiteral("index")] = index;
            row[QStringLiteral("name")] = QStringLiteral("photo-%1.jpg").arg(index);
            row[QStringLiteral("displayBaseName")] = QStringLiteral("photo-%1").arg(index);
            if (index % 3 == 2) {
                const QString name = QStringLiteral("pixel-grid-%1.png").arg(index);
                const QString path = directory.filePath(name);
                QVERIFY(QFile::copy(imagePath, path));
                row[QStringLiteral("localPath")] = path;
                row[QStringLiteral("isImage")] = true;
                row[QStringLiteral("name")] = name;
                row[QStringLiteral("displayExtension")] = QStringLiteral("png");
                const QFileInfo source(path);
                row[QStringLiteral("size")] = source.size();
                row[QStringLiteral("mtimeNs")] = source.lastModified().toMSecsSinceEpoch() * 1000000;
            }
            catalog.append(row);
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVariantList appearance;
        for (int index = 1; index < 96; index += 3)
            appearance.append(QVariantMap{
                {QStringLiteral("entryId"), QStringLiteral("field-photo-%1").arg(index)},
                {QStringLiteral("highlightStyle"), QVariantMap{
                    {QStringLiteral("icon"), QStringLiteral("image://field-grid/colour")}}},
            });
        QVERIFY(session->applyExternalAppearance(appearance, 1));
        session->setCurrentIndex(0);
        QObject *panel = createPanel(
            view, session, QStringLiteral("fieldPixelSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("separateFileExtensions", true);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("fileFieldDescriptors", QVariantList{
            QVariantMap{{"id", "exif.exposure_time"}, {"kind", "number"},
                        {"format", "exposure"}, {"unit", "s"},
                        {"precision", 3}},
            QVariantMap{{"id", "exif.iso"}, {"kind", "integer"},
                        {"format", "integer"}},
            QVariantMap{{"id", "exif.f_number"}, {"kind", "number"},
                        {"format", "aperture"}, {"unit", "f"},
                        {"precision", 1}},
            QVariantMap{{"id", "exif.focal_length_35mm"},
                        {"kind", "number"}, {"format", "quantity"},
                        {"unit", "mm"}, {"precision", 0}},
            QVariantMap{{"id", "exif.lens_focal_range"},
                        {"kind", "range"}, {"format", "range"},
                        {"unit", "mm"}, {"precision", 0}},
            QVariantMap{{"id", "exif.camera_model"}, {"kind", "text"},
                        {"format", "text"}},
            QVariantMap{{"id", "exif.lens_model"}, {"kind", "text"},
                        {"format", "text"}},
        });
        panel->setProperty("columnSchema", QVariantList{
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("name")},
                {QStringLiteral("role"), QStringLiteral("name")},
                {QStringLiteral("title"), QStringLiteral("Name")},
                {QStringLiteral("width"), 42},
                {QStringLiteral("alignment"), QStringLiteral("left")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("size")},
                {QStringLiteral("role"), QStringLiteral("size")},
                {QStringLiteral("title"), QStringLiteral("Size")},
                {QStringLiteral("width"), 14},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.exposure_time")},
                {QStringLiteral("role"), QStringLiteral("exif.exposure_time")},
                {QStringLiteral("title"), QStringLiteral("Exposure")},
                {QStringLiteral("width"), 12},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.iso")},
                {QStringLiteral("role"), QStringLiteral("exif.iso")},
                {QStringLiteral("title"), QStringLiteral("ISO")},
                {QStringLiteral("width"), 10},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.f_number")},
                {QStringLiteral("role"), QStringLiteral("exif.f_number")},
                {QStringLiteral("title"), QStringLiteral("Aperture")},
                {QStringLiteral("width"), 10},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.focal_length_35mm")},
                {QStringLiteral("role"), QStringLiteral("exif.focal_length_35mm")},
                {QStringLiteral("title"), QStringLiteral("Focal length")},
                {QStringLiteral("width"), 12},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.lens_focal_range")},
                {QStringLiteral("role"), QStringLiteral("exif.lens_focal_range")},
                {QStringLiteral("title"), QStringLiteral("Lens range")},
                {QStringLiteral("width"), 12},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.camera_model")},
                {QStringLiteral("role"), QStringLiteral("exif.camera_model")},
                {QStringLiteral("title"), QStringLiteral("Camera")},
                {QStringLiteral("width"), 34},
                {QStringLiteral("alignment"), QStringLiteral("left")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("exif.lens_model")},
                {QStringLiteral("role"), QStringLiteral("exif.lens_model")},
                {QStringLiteral("title"), QStringLiteral("Lens")},
                {QStringLiteral("width"), 22},
                {QStringLiteral("alignment"), QStringLiteral("left")},
                {QStringLiteral("sortable"), true},
            },
        });
        panel->setProperty("groupRanges", QVariantList{QVariantMap{
            {QStringLiteral("key"), QStringLiteral("field:exposure:1/125")},
            {QStringLiteral("title"), QStringLiteral("Exposure: 1/125 с")},
            {QStringLiteral("startIndex"), 0},
            {QStringLiteral("count"), 96},
        }});
        panel->setProperty("width", 1050);
        panel->setProperty("height", 360);
        view.resize(1050, 360);
        view.show();

        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(panelItem);
        auto *header = panel->findChild<QObject *>(
            QStringLiteral("galleryDetailsHeader"));
        QVERIFY(header);
        const auto findLeaf = [panelItem](const QString &objectName) {
            return findVisualItem(panelItem, objectName);
        };
        const auto verifyLeaf = [&](const QString &objectName) {
            QQuickItem *leaf = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (leaf = findLeaf(objectName)) != nullptr,
                5000);
            QTRY_VERIFY_WITH_TIMEOUT(leaf->isVisible(), 5000);
            const qreal dpr = view.devicePixelRatio();
            const QPointF origin =
                leaf->mapToItem(view.contentItem(), QPointF());
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr))
                         < 0.001,
                     qPrintable(QStringLiteral("%1 physical x=%2")
                         .arg(objectName).arg(origin.x() * dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr))
                         < 0.001,
                     qPrintable(QStringLiteral("%1 physical y=%2")
                         .arg(objectName).arg(origin.y() * dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(leaf->width() * dpr
                          - qRound(leaf->width() * dpr)) < 0.001,
                     qPrintable(objectName));
            QVERIFY2(qAbs(leaf->height() * dpr
                          - qRound(leaf->height() * dpr)) < 0.001,
                     qPrintable(objectName));
            const QPointF sceneUnitX = leaf->mapToItem(
                view.contentItem(), QPointF(1, 0)) - origin;
            const QPointF sceneUnitY = leaf->mapToItem(
                view.contentItem(), QPointF(0, 1)) - origin;
            QCOMPARE(sceneUnitX, QPointF(1, 0));
            QCOMPARE(sceneUnitY, QPointF(0, 1));
        };

        for (int index = 0; index < 9; ++index) {
            verifyLeaf(QStringLiteral("galleryDetailsHeaderText-%1")
                           .arg(index));
        }
        verifyLeaf(QStringLiteral(
            "galleryGroupHeaderText-field:exposure:1/125"));
        verifyLeaf(QStringLiteral(
            "galleryGroupHeaderSeparator-field:exposure:1/125"));
        for (const QString &fieldId : {
                 QStringLiteral("exif.exposure_time"),
                 QStringLiteral("exif.iso"),
                 QStringLiteral("exif.f_number"),
                 QStringLiteral("exif.focal_length_35mm"),
                 QStringLiteral("exif.lens_focal_range"),
                 QStringLiteral("exif.camera_model"),
                 QStringLiteral("exif.lens_model"),
             }) {
            verifyLeaf(QStringLiteral("galleryFileField-%1-0").arg(fieldId));
        }
        for (const QString &leaf : {
                 QStringLiteral("galleryBaseName-0"),
                 QStringLiteral("gallerySize-0"),
             }) {
            verifyLeaf(leaf);
        }
        const QMap<QString, QString> expectedFields{
            {QStringLiteral("exif.exposure_time"), QStringLiteral("1/125 с")},
            {QStringLiteral("exif.iso"), QStringLiteral("800")},
            {QStringLiteral("exif.f_number"), QStringLiteral("f/2.8")},
            {QStringLiteral("exif.focal_length_35mm"), QStringLiteral("75 мм")},
            {QStringLiteral("exif.lens_focal_range"), QStringLiteral("24–70 мм")},
            {QStringLiteral("exif.camera_model"), QStringLiteral("Canon R5")},
            {QStringLiteral("exif.lens_model"), QStringLiteral("RF 24-70mm")},
        };
        for (auto it = expectedFields.cbegin(); it != expectedFields.cend(); ++it) {
            QQuickItem *field = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (field = findLeaf(QStringLiteral("galleryFileField-%1-0")
                                      .arg(it.key())))
                    != nullptr,
                5000);
            QCOMPARE(field->property("text").toString(), it.value());
        }

        for (int index = 0; index < 8; ++index) {
            auto *handle = findVisualItem(
                panelItem, QStringLiteral("galleryDetailsResizeHandle-%1")
                               .arg(index));
            QVERIFY2(handle, qPrintable(QStringLiteral(
                "missing Details resize handle %1").arg(index)));
            const QPointF origin =
                handle->mapToItem(view.contentItem(), QPointF());
            const qreal dpr = view.devicePixelRatio();
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr))
                         < 0.001,
                     qPrintable(QStringLiteral("resize handle %1 x=%2")
                         .arg(index).arg(origin.x() * dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr))
                         < 0.001,
                     qPrintable(QStringLiteral("resize handle %1 y=%2")
                         .arg(index).arg(origin.y() * dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(handle->width() * dpr
                          - qRound(handle->width() * dpr)) < 0.001,
                     qPrintable(QStringLiteral("resize handle %1 width")
                         .arg(index)));
        }

        auto *firstResizeHandle = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsResizeHandle-7"));
        QVERIFY(firstResizeHandle);
        auto *resizableCell0 = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderCell-7"));
        auto *resizableCell1 = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderCell-8"));
        QVERIFY(resizableCell0);
        QVERIFY(resizableCell1);
        const qreal originalFirstColumnWidth = resizableCell0->width();
        const qreal originalSecondColumnWidth = resizableCell1->width();
        const QPoint resizeStart = firstResizeHandle->mapToItem(
            view.contentItem(),
            QPointF(firstResizeHandle->width() / 2,
                    firstResizeHandle->height() / 2)).toPoint();
        QSignalSpy resizeRequests(
            header, SIGNAL(columnResizeRequested(QVariant)));
        QVERIFY(resizeRequests.isValid());
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, resizeStart);
        QTest::mouseMove(&view, resizeStart + QPoint(48, 0), 20);
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier,
                            resizeStart + QPoint(48, 0));
        QTRY_COMPARE_WITH_TIMEOUT(resizeRequests.size(), 1, 3000);
        const QVariantList requestedWidths =
            resizeRequests.takeFirst().at(0).toList();
        QVERIFY(requestedWidths.size() > 8);
        QVERIFY(requestedWidths.at(7).toMap()
                    .value(QStringLiteral("width")).toInt()
                > requestedWidths.at(8).toMap()
                    .value(QStringLiteral("width")).toInt());
        QQuickItem *resizedCell0 = nullptr;
        QQuickItem *resizedCell1 = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (resizedCell0 = findVisualItem(
                 panelItem, QStringLiteral("galleryDetailsHeaderCell-7")))
                    != nullptr
                && (resizedCell1 = findVisualItem(
                    panelItem, QStringLiteral("galleryDetailsHeaderCell-8")))
                    != nullptr
                && resizedCell0->width() > originalFirstColumnWidth + 30,
            3000);
        QVERIFY(resizedCell1->width() < originalSecondColumnWidth - 30);
        QVERIFY(qAbs(resizedCell0->width() + resizedCell1->width()
                     - originalFirstColumnWidth - originalSecondColumnWidth)
                < 1.0);
        for (int index = 0; index < 9; ++index) {
            verifyLeaf(QStringLiteral("galleryDetailsHeaderText-%1")
                           .arg(index));
        }
        for (const QString &fieldId : {
                 QStringLiteral("exif.exposure_time"),
                 QStringLiteral("exif.iso"),
                 QStringLiteral("exif.f_number"),
                 QStringLiteral("exif.focal_length_35mm"),
                 QStringLiteral("exif.lens_focal_range"),
                 QStringLiteral("exif.camera_model"),
                 QStringLiteral("exif.lens_model"),
             }) {
            verifyLeaf(QStringLiteral("galleryFileField-%1-0").arg(fieldId));
        }
        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        // Keep the capture alongside the leaf geometry checks so 1.75x
        // rendering can catch clipping or text-edge softness as well.
        QVERIFY(capture.save(visualCapturePath(
            QStringLiteral("gallery-details-fields-175.png"),
            directory.filePath(QStringLiteral("details-file-fields.png")))));
        QVERIFY(capture.save(visualCapturePath(
            QStringLiteral("gallery-details-fields-resize-175.png"),
            directory.filePath(QStringLiteral("details-file-fields-resize.png")))));
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        auto *host = new QQuickItem(view.contentItem());
        panelItem->setParentItem(host);
        host->setPosition(QPointF(0.37, 0.23));
        layout->setDensity(24.2);
        // Let the 120ms initial width-settle decode/viewport transaction
        // finish before retaining the visible row list across image waits.
        QTest::qWait(200);
        QSet<QString> checkedRasterRoles;
        auto *firstThumbnail = findLeaf(QStringLiteral("galleryThumbnailImage-2"));
        QTRY_VERIFY_WITH_TIMEOUT(
            (firstThumbnail = findLeaf(QStringLiteral("galleryThumbnailImage-2"))), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(firstThumbnail->property("status").toInt(), 1, 5000);
        for (qreal offset : {0.0, 37.13, 213.71}) {
            layout->setContentY(offset);
            QTest::qWait(30);
            for (int column = 0; column < 9; ++column)
                verifyLeaf(QStringLiteral("galleryDetailsHeaderText-%1").arg(column));
            for (const QVariant &value : layout->visibleIndexes()) {
                const int row = value.toInt();
                const QVariantList schema = panel->property("columnSchema").toList();
                for (int column = 2; column < schema.size(); ++column) {
                    auto *cell = findLeaf(QStringLiteral("galleryDetailsHeaderCell-%1").arg(column));
                    const QString role = schema[column].toMap().value(QStringLiteral("role")).toString();
                    auto *text = findLeaf(QStringLiteral("galleryFileField-%1-%2").arg(role).arg(row));
                    QVERIFY(cell && text);
                    const qreal expectedX = cell->mapToItem(view.contentItem(), QPointF()).x()
                        + panel->property("detailsHeaderCellInset").toReal();
                    QVERIFY(qAbs(text->mapToItem(view.contentItem(), QPointF()).x() - expectedX) < 0.001);
                }
                for (auto field = fields.cbegin(); field != fields.cend(); ++field)
                    verifyLeaf(QStringLiteral("galleryFileField-%1-%2").arg(field.key()).arg(row));
                for (const QString &role : {QStringLiteral("galleryBaseName"),
                                           QStringLiteral("galleryExtension"),
                                           QStringLiteral("gallerySize")})
                    verifyLeaf(QStringLiteral("%1-%2").arg(role).arg(row));
                // Inspect the actual rendered leaves in this frame. The
                // normal thumbnail pipeline may replace an icon after a
                // recycled row is rebound; waiting for a predicted icon kind
                // would also allow the visible row list to change underneath us.
                for (const QString &role : {QStringLiteral("galleryThumbnailImage"),
                                           QStringLiteral("gallerySourceColorIcon"),
                                           QStringLiteral("galleryFallbackIcon")}) {
                    const QString name = QStringLiteral("%1-%2").arg(role).arg(row);
                    auto *raster = findLeaf(name);
                    if (raster && raster->isVisible()) {
                        verifyLeaf(name);
                        checkedRasterRoles.insert(role);
                    }
                }
            }
        }
        QCOMPARE(checkedRasterRoles.size(), 3);
        QVERIFY(view.grabWindow().save(visualCapturePath(
            QStringLiteral("gallery-details-fields-scroll-175.png"),
            directory.filePath(QStringLiteral("details-fields-scroll.png")))));
        runtime->shutdown();
    }

    void groupHeadingLeavesStayOnPhysicalPixelGridAt175Percent() {
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > 0.001) {
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        }
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("group-heading-pixel-grid"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(8), 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("groupHeadingSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("showDetailsHeader", false);
        panel->setProperty("groupRanges", QVariantList{QVariantMap{
            {QStringLiteral("key"), QStringLiteral("file-field:exposure")},
            {QStringLiteral("title"), QStringLiteral("Exposure: 1/125 s")},
            {QStringLiteral("startIndex"), 2},
            {QStringLiteral("count"), 3},
        }});
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("panelBackground"), QStringLiteral("#101010")},
            {QStringLiteral("headerText"), QStringLiteral("#e8edf2")},
            {QStringLiteral("separator"), QStringLiteral("#30363d")},
        }));
        view.resize(960, 640);
        view.show();

        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(panelItem);
        const qreal dpr = view.devicePixelRatio();
        const auto verifyLeaf = [&](QQuickItem *leaf,
                                    const QString &objectName) {
            QVERIFY2(leaf, qPrintable(objectName));
            QTRY_VERIFY_WITH_TIMEOUT(leaf->isVisible(), 5000);
            const QPointF origin =
                leaf->mapToItem(view.contentItem(), QPointF());
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr))
                         < 0.001,
                     qPrintable(QStringLiteral("%1 x=%2")
                         .arg(objectName)
                         .arg(origin.x() * dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr))
                         < 0.001,
                     qPrintable(QStringLiteral("%1 y=%2")
                         .arg(objectName)
                         .arg(origin.y() * dpr, 0, 'f', 6)));
            QVERIFY2(qAbs(leaf->width() * dpr
                          - qRound(leaf->width() * dpr)) < 0.001,
                     qPrintable(objectName));
            QVERIFY2(qAbs(leaf->height() * dpr
                          - qRound(leaf->height() * dpr)) < 0.001,
                     qPrintable(objectName));
            const QPointF unitX = leaf->mapToItem(
                view.contentItem(), QPointF(1, 0)) - origin;
            const QPointF unitY = leaf->mapToItem(
                view.contentItem(), QPointF(0, 1)) - origin;
            QCOMPARE(unitX, QPointF(1, 0));
            QCOMPARE(unitY, QPointF(0, 1));
        };

        const QList<QString> modes = {
            QStringLiteral("details"), QStringLiteral("columns"),
            QStringLiteral("grid"), QStringLiteral("icons"),
            QStringLiteral("masonry"),
        };
        for (const QString &mode : modes) {
            panel->setProperty("presentationMode", mode);
            auto *layout = panel->findChild<MasonryLayout *>(
                "galleryViewportItem");
            QTRY_VERIFY_WITH_TIMEOUT(layout, 5000);
            // Each mode gets an independent top-of-catalog capture. A prior
            // horizontal Columns offset is not a vertical scroll position.
            layout->setContentY(0);
            QTRY_VERIFY_WITH_TIMEOUT(qAbs(layout->contentY()) < 0.001,
                                     5000);
            const QVariantList groupHeaders =
                layout->groupHeaderGeometries();
            QCOMPARE(groupHeaders.size(), 1);
            const QVariantMap header = groupHeaders.first().toMap();
            const QRectF headerGeometry(
                header.value(QStringLiteral("x")).toReal(),
                header.value(QStringLiteral("y")).toReal(),
                header.value(QStringLiteral("width")).toReal(),
                header.value(QStringLiteral("height")).toReal());
            QVERIFY(headerGeometry.isValid());
            QVERIFY(headerGeometry.width() > 0);
            QVERIFY(headerGeometry.height() > 0);
            QCOMPARE(layout->indexAt(headerGeometry.center().x(),
                                     headerGeometry.center().y()), -1);
            const QRectF firstGroupedFile = layout->indexGeometry(2);
            QVERIFY(firstGroupedFile.isValid());
            QVERIFY(firstGroupedFile.top() >= headerGeometry.bottom());
            QCOMPARE(layout->indexAt(firstGroupedFile.center().x(),
                                     firstGroupedFile.center().y()), 2);
            const QString titleName = QStringLiteral(
                "galleryGroupHeaderText-file-field:exposure");
            const QString separatorName = QStringLiteral(
                "galleryGroupHeaderSeparator-file-field:exposure");
            QQuickItem *title = nullptr;
            QQuickItem *separator = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (title = findVisualItem(panelItem, titleName))
                    && title->isVisible(),
                5000);
            QTRY_VERIFY_WITH_TIMEOUT(
                (separator = findVisualItem(panelItem, separatorName))
                    && separator->isVisible(),
                5000);
            verifyLeaf(title, titleName + QLatin1Char('/') + mode);
            verifyLeaf(separator, separatorName + QLatin1Char('/') + mode);
            QCOMPARE(title->property("text").toString(),
                     QStringLiteral("Exposure: 1/125 s"));
            const QString entryLeafName = mode == QStringLiteral("grid")
                ? QStringLiteral("galleryGridLabel-0")
                : mode == QStringLiteral("icons")
                    ? QStringLiteral("galleryIconsLabel-0")
                    : mode == QStringLiteral("masonry")
                        ? QStringLiteral("galleryMasonryLabel-0")
                        : QStringLiteral("galleryBaseName-0");
            QQuickItem *entryLeaf = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (entryLeaf = findVisualItem(panelItem, entryLeafName))
                    && entryLeaf->isVisible(),
                5000);
            // Dirty fitting runs after layout and before scene sync, once per frame.
            // Wait for the newly selected presentation's first settled frame.
            QTest::qWait(40);
            verifyLeaf(entryLeaf, entryLeafName + QLatin1Char('/') + mode);

            QTest::qWait(40);
            const QImage capture = view.grabWindow();
            QVERIFY2(!capture.isNull(), qPrintable(mode));
            const QRectF titleRect = title->mapRectToItem(
                view.contentItem(), title->boundingRect());
            const int inkLeft = qBound(0, qFloor(titleRect.left() * dpr),
                                       capture.width());
            const int inkTop = qBound(0, qFloor(titleRect.top() * dpr),
                                      capture.height());
            const int inkRight = qBound(inkLeft,
                qCeil(titleRect.right() * dpr), capture.width());
            const int inkBottom = qBound(inkTop,
                qCeil(titleRect.bottom() * dpr), capture.height());
            int renderedTitlePixels = 0;
            for (int y = inkTop; y < inkBottom; ++y) {
                for (int x = inkLeft; x < inkRight; ++x) {
                    if (qGray(capture.pixel(x, y)) > 48) {
                        ++renderedTitlePixels;
                    }
                }
            }
            QVERIFY2(renderedTitlePixels >= 8,
                     qPrintable(QStringLiteral(
                         "%1 group title has only %2 rendered pixels in (%3,%4 %5x%6)")
                         .arg(mode).arg(renderedTitlePixels)
                         .arg(titleRect.x() * dpr, 0, 'f', 2)
                         .arg(titleRect.y() * dpr, 0, 'f', 2)
                         .arg(titleRect.width() * dpr, 0, 'f', 2)
                         .arg(titleRect.height() * dpr, 0, 'f', 2)));
            QVERIFY(capture.save(visualCapturePath(
                QStringLiteral("gallery-group-heading-%1-175.png").arg(mode),
                directory.filePath(QStringLiteral("group-heading-%1.png")
                                       .arg(mode)))));
            QTest::qWait(20);
        }
        runtime->shutdown();
    }

    void detailsBoundedPreviewsDoNotSplitTextBatches() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage pixels(90, 54, QImage::Format_ARGB32_Premultiplied);
        pixels.fill(QColor("#e07030"));
        const QString path = directory.filePath("wide-preview.png");
        QVERIFY(pixels.save(path));
        auto catalog = plainCatalog(6);
        catalog[0] = catalogEntry(0, path);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("bounded-details-previews");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVariantList appearance;
        for (int row = 1; row < 6; ++row) {
            appearance.append(QVariantMap{
                {"entryId", QString("layout-entry-%1").arg(row)},
                {"highlightStyle", QVariantMap{{"icon", QUrl::fromLocalFile(path).toString()}}},
            });
        }
        QVERIFY(session->applyExternalAppearance(appearance, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, "boundedDetailsSession", "details"));
        QVERIFY(panel);
        QVERIFY(setPanelObjectProperties(panel, "metrics", {{"panelFontFamily", "Segoe UI"}}));
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("density", 42.0);
        panel->setProperty("separateFileExtensions", true);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QList<QQuickItem *> previews;
        for (int row = 0; row < 6; ++row) {
            const QString leafName = QString(row == 0
                ? "galleryThumbnailImage-%1" : "gallerySourceColorIcon-%1").arg(row);
            QQuickItem *leaf = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT((leaf = findVisualItem(panel, leafName)), 5000);
            QTRY_COMPARE_WITH_TIMEOUT(leaf->property("status").toInt(), 1, 5000);
            auto *preview = leaf->parentItem();
            while (preview && preview->metaObject()->indexOfProperty("bitmapThumbnailSource") < 0)
                preview = preview->parentItem();
            QVERIFY(preview);
            previews.append(preview);
            QVERIFY2(!preview->clip(), "Bounded Details previews must share the viewport batch root");
        }
        QTest::qWait(100);
        const qreal dpr = view.devicePixelRatio();
        int textLeaves = 0, imageLeaves = 0;
        QList<QQuickItem *> items{panel};
        for (int i = 0; i < items.size(); ++i) items.append(items[i]->childItems());
        for (auto *leaf : items) {
            const bool text = leaf->inherits("QQuickText");
            const bool image = leaf->inherits("QQuickImage");
            if ((!text && !image) || !visibleInScene(leaf) || leaf->objectName().isEmpty()) continue;
            if (text && leaf->property("text").toString().isEmpty()) continue;
            if (image && leaf->property("source").toUrl().isEmpty()) continue;
            const QPointF origin = leaf->mapToScene({});
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001,
                     qPrintable(leaf->objectName() + " x=" + QString::number(origin.x() * dpr)));
            QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001,
                     qPrintable(leaf->objectName() + " y=" + QString::number(origin.y() * dpr)));
            QCOMPARE(leaf->mapToScene({1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene({0, 1}) - origin, QPointF(0, 1));
            textLeaves += text;
            imageLeaves += image;
        }
        QVERIFY(textLeaves >= 12);
        QCOMPARE(imageLeaves, 6);
        const QImage unclipped = view.grabWindow();
        QVERIFY(!unclipped.isNull());
        for (auto *preview : previews) preview->setClip(true);
        QTest::qWait(40);
        QCOMPARE(view.grabWindow(), unclipped);
        const auto capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!capture.isEmpty()) QVERIFY(unclipped.save(capture + "/details-bounded-previews.png"));
        runtime->shutdown();
    }

    void detailsDelegateMatchesClassicFileListVisualContract() {
        QVariantList catalog;
        catalog.reserve(30);
        for (int index = 0; index < 30; ++index) {
            const bool folder = index == 1 || index == 2;
            QVariantMap entry{
                {QStringLiteral("entryId"),
                 QStringLiteral("classic-details-%1").arg(index)},
                {QStringLiteral("index"), index},
                {QStringLiteral("name"), folder
                     ? QStringLiteral("Pictures")
                     : QStringLiteral("archive.tar.gz")},
                {QStringLiteral("isDir"), folder},
                {QStringLiteral("isHidden"), index == 2},
                {QStringLiteral("isImage"), false},
                {QStringLiteral("selected"), index == 1},
                {QStringLiteral("size"), qint64(4096 + index)},
                {QStringLiteral("displayBaseName"), folder
                     ? QStringLiteral("Pictures")
                     : QStringLiteral("archive.tar")},
                {QStringLiteral("displayExtension"), folder
                     ? QString() : QStringLiteral("gz")},
                {QStringLiteral("sizeText"), folder
                     ? QStringLiteral("<DIR>") : QStringLiteral("4 KiB")},
                // f4 supplies a normal foreground for every catalog row.
                // Icon tint keeps this normal state as the cursor moves.
                {QStringLiteral("highlightStyle"), QVariantMap{
                     {QStringLiteral("normal"), QVariantMap{
                          {QStringLiteral("foreground"),
                           QStringLiteral("#e8edf2")},
                      }},
                 }},
            };
            catalog.append(entry);
        }

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("classic-details-visual-contract"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        session->setCurrentIndex(0);

        QObject *panel = createPanel(
            view, session, QStringLiteral("classicDetailsSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("density", 30.0);
        panel->setProperty("separateFileExtensions", true);
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {QStringLiteral("panelBackground"),
             QStringLiteral("transparent")},
            {QStringLiteral("text"), QStringLiteral("#e8edf2")},
            {QStringLiteral("mutedText"), QStringLiteral("#9aa7b5")},
            {QStringLiteral("fileText"), QStringLiteral("#c4cbd3")},
            {QStringLiteral("folderText"), QStringLiteral("#ffffff")},
            {QStringLiteral("neutralFileTextColors"), true},
            {QStringLiteral("cursorBackground"),
             QStringLiteral("#18456e")},
            {QStringLiteral("cursorBorder"),
             QStringLiteral("#1d5888")},
            {QStringLiteral("markedBackground"),
             QStringLiteral("#4f5037")},
            {QStringLiteral("markedText"), QStringLiteral("#ffd43b")},
            {QStringLiteral("directoryText"),
             QStringLiteral("#98d8ff")},
            {QStringLiteral("folderIcon"),
             QStringLiteral("#5ab2f1")},
            {QStringLiteral("separator"), QStringLiteral("#30363d")},
            {QStringLiteral("headerText"), QStringLiteral("#d7e0ea")},
            {QStringLiteral("controlHover"), QStringLiteral("#2a3745")},
        }));
        QVERIFY(setPanelObjectProperties(panel, "metrics", QVariantMap{
            {QStringLiteral("detailsRowInset"), 8.0},
            {QStringLiteral("detailsRowSpacing"), 8.0},
            {QStringLiteral("detailsIconSlotSize"), 18.0},
            {QStringLiteral("detailsIconSize"), 16.0},
            {QStringLiteral("detailsNameFontPixelSize"), 13.0},
            {QStringLiteral("detailsSecondaryFontPixelSize"), 12.0},
            {QStringLiteral("detailsExtensionMinimumWidth"), 40.0},
            {QStringLiteral("detailsExtensionMaximumWidth"), 80.0},
            {QStringLiteral("detailsSizeColumnWidth"), 96.0},
            {QStringLiteral("detailsHeaderHeight"), 38.0},
            {QStringLiteral("detailsHeaderCellInset"), 8.0},
            {QStringLiteral("detailsHeaderFontPixelSize"), 12.0},
            {QStringLiteral("detailsSeparatorVerticalMargin"), 6.0},
            {QStringLiteral("detailsSeparatorWidth"), 1.0},
            {QStringLiteral("detailsScrollBarWidth"), 16.0},
        }));
        panel->setProperty("columnSchema", QVariantList{
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("name")},
                {QStringLiteral("role"), QStringLiteral("name")},
                {QStringLiteral("title"), QStringLiteral("Name")},
                {QStringLiteral("width"), 50},
                {QStringLiteral("alignment"), QStringLiteral("left")},
                {QStringLiteral("sortMode"), QStringLiteral("name")},
                {QStringLiteral("sortable"), true},
            },
            QVariantMap{
                {QStringLiteral("id"), QStringLiteral("size")},
                {QStringLiteral("role"), QStringLiteral("size")},
                {QStringLiteral("title"), QStringLiteral("Size")},
                {QStringLiteral("width"), 14},
                {QStringLiteral("alignment"), QStringLiteral("right")},
                {QStringLiteral("sortMode"), QStringLiteral("size")},
                {QStringLiteral("sortable"), true},
            },
        });

        const auto findItem = [panel](const QString &name) {
            return panel->findChild<QQuickItem *>(name);
        };
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Details, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 30, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            findItem(QStringLiteral("gallerySelectionSurface-1")), 3000);

        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *header = findItem(QStringLiteral("galleryDetailsHeader"));
        auto *headerCell0 = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderCell-0"));
        auto *headerCell1 = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderCell-1"));
        auto *headerText0 = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderText-0"));
        auto *headerText1 = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderText-1"));
        auto *headerSeparator = findVisualItem(
            panelItem, QStringLiteral("galleryDetailsHeaderSeparator-0"));
        auto *bottomSeparator = findItem(
            QStringLiteral("galleryDetailsHeaderBottomSeparator"));
        QVERIFY(panelItem);
        QVERIFY2(header, "missing Gallery Details header");
        QVERIFY2(headerCell0, "missing Gallery Details name header cell");
        QVERIFY2(headerCell1, "missing Gallery Details size header cell");
        QVERIFY2(headerText0, "missing Gallery Details name header text");
        QVERIFY2(headerText1, "missing Gallery Details size header text");
        QVERIFY2(headerSeparator, "missing Gallery Details column separator");
        QVERIFY2(bottomSeparator, "missing Gallery Details bottom separator");
        QCOMPARE(header->height(), 38.0);
        QCOMPARE(header->width(), 640.0);
        const qreal headerLeftInset =
            header->property("columnInset").toReal();
        const qreal headerRightInset =
            header->property("columnRightInset").toReal();
        const qreal headerContentWidth =
            header->property("columnContentWidth").toReal();
        const qreal headerBoundary = headerLeftInset
            + qRound(headerContentWidth * 50.0 / 64.0);
        QCOMPARE(headerCell0->x(), headerLeftInset);
        QCOMPARE(headerCell0->width(), headerBoundary - headerLeftInset);
        QCOMPARE(headerCell1->x(), headerBoundary);
        QCOMPARE(headerCell1->width(),
                 header->width() - headerRightInset - headerBoundary);
        QCOMPARE(headerText0->x(), 8.0);
        QCOMPARE(headerText1->property("horizontalAlignment").toInt(),
                 int(Qt::AlignRight));
        QCOMPARE(headerSeparator->width(), 1.0);
        QCOMPARE(headerSeparator->height(), 26.0);
        QCOMPARE(bottomSeparator->height(), 1.0);
        QCOMPARE(headerText0->property("font").value<QFont>().pixelSize(),
                 12);

        QCOMPARE(layout->x(), 0.0);
        QCOMPARE(layout->y(), 38.0);
        QCOMPARE(layout->width(), 640.0);

        auto *cursorSurface = findItem(
            QStringLiteral("gallerySelectionSurface-0"));
        auto *markedSurface = findItem(
            QStringLiteral("gallerySelectionSurface-1"));
        auto *base0 = findItem(QStringLiteral("galleryBaseName-0"));
        auto *extension0 = findItem(QStringLiteral("galleryExtension-0"));
        auto *size0 = findItem(QStringLiteral("gallerySize-0"));
        auto *fileIcon = findItem(QStringLiteral("galleryFallbackIcon-0"));
        auto *iconSlot0 = findItem(QStringLiteral("galleryDetailsIconSlot-0"));
        auto *folderBase = findItem(QStringLiteral("galleryBaseName-1"));
        auto *folderIcon = findItem(QStringLiteral("galleryFallbackIcon-1"));
        auto *folderIconSlot = findItem(QStringLiteral("galleryDetailsIconSlot-1"));
        auto *plainFolderBase = findItem(
            QStringLiteral("galleryBaseName-2"));
        auto *plainFolderIcon = findItem(
            QStringLiteral("galleryFallbackIcon-2"));
        auto *hiddenSurface = findItem(
            QStringLiteral("gallerySelectionSurface-2"));
        auto *hiddenDetailsRow = findItem(
            QStringLiteral("galleryDetailsRow-2"));
        auto *folderExtension = findItem(
            QStringLiteral("galleryExtension-1"));
        auto *folderSize = findItem(QStringLiteral("gallerySize-1"));
        auto *scrollBar = findItem(QStringLiteral("galleryPanelScrollBar"));
        QVERIFY(cursorSurface && markedSurface && base0 && extension0
                && size0 && fileIcon && iconSlot0 && folderBase && folderIcon
                && folderIconSlot
                && plainFolderBase && plainFolderIcon
                && hiddenSurface && hiddenDetailsRow
                && folderExtension && folderSize && scrollBar);
        QCOMPARE(cursorSurface->width(), layout->width()
                 - layout->paddingLeft() - layout->paddingRight());
        QCOMPARE(cursorSurface->height(), 30.0);
        QCOMPARE(cursorSurface->property("color").value<QColor>(),
                 QColor(QStringLiteral("#18456e")));
        QCOMPARE(cursorSurface->property("visualBorderWidth").toReal(), 1.0);
        QCOMPARE(cursorSurface->property("visualBorderColor").value<QColor>(),
                 QColor(QStringLiteral("#1d5888")));

        const QQuickItem *row0 = cursorSurface->parentItem();
        QVERIFY(row0);
        const QQuickItem *hiddenRow = hiddenSurface->parentItem();
        QVERIFY(hiddenRow);
        QCOMPARE(hiddenRow->opacity(), 1.0);
        QCOMPARE(hiddenSurface->opacity(), 1.0);
        QCOMPARE(hiddenDetailsRow->opacity(), 0.5);
        QCOMPARE(row0->opacity(), 1.0);
        const auto expectedBaseNameX = [&]() {
            return iconSlot0->mapToItem(
                row0, QPointF(iconSlot0->width() + 8.0, 0)).x();
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(base0->mapToItem(row0, QPointF()).x()
                 - expectedBaseNameX()) < 0.01, 3000);
        const QPointF basePosition = base0->mapToItem(row0, QPointF());
        const QPointF iconPosition = fileIcon->mapToItem(row0, QPointF());
        QCOMPARE(basePosition.x(), expectedBaseNameX());
        const qreal expectedIconX = iconSlot0->mapToItem(
            row0, QPointF()).x()
            + (iconSlot0->width() - fileIcon->width()) / 2;
        QCOMPARE(iconPosition.x(), expectedIconX);
        QCOMPARE(fileIcon->width(),
                 qMin(qMin(iconSlot0->width(), row0->height() - 6.0),
                      panel->property("detailsIconSize").toReal()));
        // GalleryMotionText is a QML subclass with a generated class name.
        QVERIFY(base0->inherits("QQuickText"));
        QCOMPARE(base0->height(), base0->implicitHeight());
        QCOMPARE(base0->property("font").value<QFont>().pixelSize(), 13);
        QCOMPARE(extension0->property("font").value<QFont>().pixelSize(),
                 12);
        QCOMPARE(size0->property("font").value<QFont>().pixelSize(), 12);
        QCOMPARE(extension0->property("text").toString(),
                 QStringLiteral("gz"));
        QCOMPARE(extension0->property("horizontalAlignment").toInt(),
                 int(Qt::AlignLeft));
        QCOMPARE(extension0->width(), 40.0);
        // Configurable Details columns now share the header schema, including
        // its size column, instead of reserving a separate fixed 96px lane.
        const qreal cellInset = panel->property("detailsHeaderCellInset").toReal();
        QCOMPARE(size0->width(), headerCell1->width() - 2 * cellInset);
        QCOMPARE(size0->mapToItem(row0, QPointF()).x() + size0->width(),
                 headerCell1->x() + headerCell1->width() - cellInset);
        QCOMPARE(base0->property("color").value<QColor>(),
                 QColor(QStringLiteral("#c4cbd3")));
        QCOMPARE(folderBase->property("color").value<QColor>(),
                 QColor(QStringLiteral("#ffd43b")));
        QVERIFY(!folderExtension->isVisible());
        const QQuickItem *row1 = markedSurface->parentItem();
        QVERIFY(row1);
        const QPointF folderBasePosition = folderBase->mapToItem(
            row1, QPointF());
        const QPointF folderSizePosition = folderSize->mapToItem(
            row1, QPointF());
        QCOMPARE(folderBasePosition.x(), folderIconSlot->mapToItem(
                     row1, QPointF(folderIconSlot->width() + 8.0, 0)).x());
        QCOMPARE(folderBase->width(), folderSizePosition.x() - 8.0
                                      - panel->property("detailsHeaderCellInset").toReal()
                                      - folderBasePosition.x());
        QCOMPARE(fileIcon->property("effectiveIconColor").value<QColor>(),
                 QColor(QStringLiteral("#e8edf2")));
        QCOMPARE(folderIcon->property("effectiveIconColor").value<QColor>(),
                 QColor(QStringLiteral("#ffd43b")));
        QCOMPARE(plainFolderIcon->property("effectiveIconColor").value<QColor>(),
                 QColor(QStringLiteral("#e8edf2")));
        QCOMPARE(plainFolderBase->property("color").value<QColor>(),
                 QColor(QStringLiteral("#ffffff")));
        QCOMPARE(markedSurface->property("color").value<QColor>(),
                 panel->property("markedBackgroundColor").value<QColor>());
        QCOMPARE(markedSurface->property("visualBorderWidth").toReal(), 0.0);

        // Persistent selection outranks the transient cursor. Moving the
        // cursor onto an already-selected folder must keep both its name and
        // Lucide folder icon yellow instead of applying the white cursor
        // foreground.
        session->setCurrentIndex(1);
        QTRY_COMPARE_WITH_TIMEOUT(
            folderBase->property("color").value<QColor>(),
            QColor(QStringLiteral("#ffd43b")), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(
            folderIcon->property("effectiveIconColor").value<QColor>(),
            QColor(QStringLiteral("#ffd43b")), 3000);

        // Cursor movement changes the label state, never the ordinary icon tint.
        // Persistent marking remains a separate state.
        session->setCurrentIndex(2);
        QTRY_COMPARE_WITH_TIMEOUT(
            plainFolderIcon->property("effectiveIconColor").value<QColor>(),
            QColor(QStringLiteral("#e8edf2")), 3000);
        QCOMPARE(plainFolderBase->property("color").value<QColor>(),
                 QColor(QStringLiteral("#ffffff")));
        QTRY_VERIFY_WITH_TIMEOUT(scrollBar->isVisible(), 3000);
        QCOMPARE(scrollBar->width(), 16.0);
        QCOMPARE(scrollBar->x(), 624.0);
        const qreal rowRight = layout->width() - layout->paddingRight();
        QCOMPARE(scrollBar->x() - rowRight, 0.0);
        QCOMPARE(layout->width(), panelItem->width());
    }

    void masonryMarkedBricksReuseTheHighlightAt175Percent() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("masonry-marked-bricks");
        auto catalog = plainCatalog(3);
        auto folder = catalog[2].toMap();
        folder["isDir"] = true;
        folder["name"] = "Music";
        catalog[2] = folder;
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState("layout-entry-0", 0,
            QStringList{"layout-entry-0", "layout-entry-1"}, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "masonryMarkedSession"));
        QVERIFY(panel);
        const qreal dpr = view.devicePixelRatio();
        if (dpr != 1.75)
            QSKIP("Requires 175% display scale");
        panel->setProperty("devicePixelRatio", dpr);
        QVERIFY(setPanelObjectProperties(panel, "theme", {
            {"cursor", QColor("#1d5888")},
            {"selection", QColor("#ffd43b")},
        }));

        auto *surface0 = findVisualItem(panel, "gallerySelectionSurface-0");
        auto *surface1 = findVisualItem(panel, "gallerySelectionSurface-1");
        auto *surface2 = findVisualItem(panel, "gallerySelectionSurface-2");
        auto *caption0 = findVisualItem(panel, "galleryMasonryLabelBackground-0");
        auto *caption1 = findVisualItem(panel, "galleryMasonryLabelBackground-1");
        auto *caption2 = findVisualItem(panel, "galleryMasonryLabelBackground-2");
        QVERIFY(surface0 && surface1 && surface2 && caption0 && caption1 && caption2);
        const QColor accent("#ffd43b");
        const QColor fill = accent.darker(260);
        QTRY_COMPARE(surface0->property("color").value<QColor>(), fill);
        QCOMPARE(surface1->property("color").value<QColor>(), fill);
        QCOMPARE(surface0->property("visualBorderColor").value<QColor>(), accent);
        QCOMPARE(surface0->property("visualBorderWidth").toReal(), 1.0);
        QCOMPARE(surface1->property("visualBorderWidth").toReal(), 0.0);
        for (auto *caption : {caption0, caption1, caption2})
            QVERIFY(!caption->isVisible());

        session->setCurrentIndex(2);
        QTRY_COMPARE(surface2->property("color").value<QColor>(), QColor("#1d5888"));
        QCOMPARE(surface0->property("visualBorderWidth").toReal(), 0.0);
        QCOMPARE(surface0->property("color").value<QColor>(), fill);
        QVERIFY(!caption2->isVisible());

        const QImage frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        for (int index = 0; index < 3; ++index) {
            auto *label = findVisualItem(panel, QString("galleryMasonryLabel-%1").arg(index));
            QVERIFY(label);
            const QPointF origin = label->mapToScene(QPointF());
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
            QCOMPARE(label->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(label->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        // The marked tile's tint continues through the unpainted caption.
        for (const auto *item : {surface1, caption1}) {
            const QPoint point = (item->mapToScene(QPointF(10, item->height() / 2))
                                  * dpr).toPoint();
            QVERIFY(frame.rect().contains(point));
            const QColor rendered = frame.pixelColor(point);
            QVERIFY2(rendered.red() > rendered.green()
                         && rendered.green() > rendered.blue() + 10,
                     qPrintable(rendered.name()));
        }
        const QString captureDir = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!captureDir.isEmpty())
            QVERIFY(frame.save(captureDir + "/masonry-marked-bricks-175.png"));
        runtime->shutdown();
    }

    void panelModesTintMarkedItemsAndOutlineOnlyTheCurrentItem() {
        for (const QString &mode : {QStringLiteral("columns"),
                                    QStringLiteral("details"),
                                    QStringLiteral("grid"),
                                    QStringLiteral("icons")}) {
            QQuickView view;
            ZoinGallery::RuntimeOptions options;
            options.persistentCache = false;
            auto *runtime = ZoinGallery::GalleryRuntime::install(
                view.engine(), options);
            QVERIFY(runtime);
            auto *session = runtime->createExternalSession(
                QStringLiteral("compact-text-selection-%1").arg(mode));
            QVERIFY(session);
            QVERIFY(session->applyExternalCatalog(plainCatalog(8), 1));
            QVERIFY(session->applyExternalState(
                QStringLiteral("layout-entry-0"), 0,
                QStringList{QStringLiteral("layout-entry-1")}, 1));

            QObject *panel = createPanel(
                view, session,
                QStringLiteral("compactTextSelectionSession"), mode);
            QVERIFY(panel);
            const QColor fill("#51451b");
            const QColor accent("#ffd43b");
            auto *panelItem = qobject_cast<QQuickItem *>(panel);
            QVERIFY(panelItem);
            const qreal dpr = view.devicePixelRatio();
            panel->setProperty("devicePixelRatio", dpr);
            panel->setProperty("separateFileExtensions", true);
            QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
                {QStringLiteral("markedBackground"), fill},
                {QStringLiteral("itemHover"), QColor("#400020ff")},
                {QStringLiteral("markedText"),
                 QStringLiteral("#ffd43b")},
                {QStringLiteral("selection"),
                 QStringLiteral("#ffd43b")},
            }));
            auto *layout = panel->findChild<MasonryLayout *>(
                QStringLiteral("galleryViewportItem"));
            QVERIFY(layout);
            QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 8, 3000);

            auto *surface = panel->findChild<QQuickItem *>(
                QStringLiteral("gallerySelectionSurface-1"));
            const bool compact = mode == QStringLiteral("details")
                              || mode == QStringLiteral("columns");
            const QString labelName = compact ? QStringLiteral("galleryBaseName-1")
                : mode == QStringLiteral("grid") ? QStringLiteral("galleryGridLabel-1")
                : QStringLiteral("galleryIconsLabel-1");
            auto *label = panel->findChild<QQuickItem *>(labelName);
            QTRY_VERIFY_WITH_TIMEOUT(surface && label, 3000);
            QTRY_COMPARE(surface->property("color").value<QColor>(), fill);
            QCOMPARE(surface->property("visualBorderWidth").toReal(), 0.0);
            QCOMPARE(label->property("color").value<QColor>(), accent);
            QVERIFY(panel->setProperty("hoveredIndex", 1));
            const QColor hoveredFill = surface->property("color").value<QColor>();
            QVERIFY(hoveredFill.red() > fill.red());
            QVERIFY(hoveredFill.green() > fill.green());
            QVERIFY(hoveredFill.green() > hoveredFill.blue());
            QCOMPARE(surface->property("visualBorderWidth").toReal(), 0.0);

            session->setCurrentIndex(1);
            QTRY_COMPARE(surface->property("visualBorderWidth").toReal(), 1.0);
            QCOMPARE(surface->property("visualBorderColor").value<QColor>(), accent);
            QCOMPARE(surface->property("color").value<QColor>(), hoveredFill);

            if (dpr == 1.75) {
                // Deferred row layout and alignment flush before scene sync.
                QTest::qWait(50);
                QTRY_VERIFY(!panel->property("cursorPixelAlignmentSuspended").toBool());
                QSignalSpy swapped(&view, &QQuickWindow::frameSwapped);
                view.update();
                QVERIFY(swapped.wait(1000));
                const QPoint rowCenter = surface->mapToScene(
                    QPointF(surface->width() / 2, surface->height() / 2)).toPoint();
                QTest::mouseMove(&view, rowCenter);
                QTRY_COMPARE(surface->property("color").value<QColor>(), hoveredFill);
                const QImage frame = view.grabWindow();
                QVERIFY(!frame.isNull());
                const QPoint pixel = (surface->mapToScene(
                    QPointF(surface->width() - 8, 5)) * dpr).toPoint();
                QVERIFY(frame.rect().contains(pixel));
                QCOMPARE(frame.pixelColor(pixel).rgba(), hoveredFill.rgba());
                QStringList leaves{labelName, QStringLiteral("galleryFallbackIcon-1")};
                if (compact)
                    leaves.append({QStringLiteral("galleryExtension-1"), QStringLiteral("gallerySize-1")});
                for (const auto &name : leaves) {
                    auto *leaf = findVisualItem(panelItem, name);
                    QVERIFY2(leaf, qPrintable(name));
                    if (!leaf->isVisible())
                        continue;
                    const QPointF origin = leaf->mapToScene(QPointF());
                    const QPointF physical = origin * dpr;
                    QVERIFY2(qAbs(physical.x() - qRound(physical.x())) < .01
                                 && qAbs(physical.y() - qRound(physical.y())) < .01,
                             qPrintable(QString("%1 %2 at %3,%4 physical pixels")
                                 .arg(mode, leaf->objectName()).arg(physical.x()).arg(physical.y())));
                    QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
                    QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
                }
                const QString captureDir = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
                if (!captureDir.isEmpty())
                    QVERIFY(frame.save(captureDir + "/panel-marked-hover-" + mode + "-175.png"));
            }

            QVERIFY(panel->setProperty("hoveredIndex", -1));
            QVERIFY(setPanelObjectProperties(panel, "theme", {{"showSelectionBorders", false}}));
            QCOMPARE(surface->property("color").value<QColor>(), fill);
            const QColor expectedCursorBorder = mode == QStringLiteral("details")
                ? panel->property("cursorBorderColor").value<QColor>()
                : panel->property("cursorColor").value<QColor>().lighter(135);
            QCOMPARE(surface->property("visualBorderColor").value<QColor>(),
                     expectedCursorBorder);
            QVERIFY(surface->property("visualBorderColor").value<QColor>()
                    != QColor(QStringLiteral("#ffd43b")));
        }
    }

    void nonVideoEntriesDoNotCreatePlayBadges_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "columns", "details", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void nonVideoEntriesDoNotCreatePlayBadges() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("non-video-badges");
        QVERIFY(session->applyExternalCatalog(plainCatalog(8), 1));
        auto *panel = createPanel(view, session, "nonVideoBadgeSession", mode);
        QVERIFY(panel);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QQuickItem *thumbnail = nullptr;
        QTRY_VERIFY((thumbnail = panel->findChild<QQuickItem *>("galleryThumbnail-0")));
        QTest::qWait(80);
        QVERIFY2(!panel->findChild<QQuickItem *>("galleryVideoPlayBadge-0"),
                 "A non-video preview must not instantiate the video badge subtree");
        auto *preview = thumbnail->parentItem();
        auto *entry = preview->property("entry").value<QObject *>();
        QVERIFY(entry);
        QVariantMap row = entry->property("visualRow").toMap();
        row.insert("thumbnailKind", "video");
        QVERIFY(entry->setProperty("visualRow", row));
        auto *visual = entry->property("visualModel").value<QObject *>();
        QVERIFY(visual);
        QTRY_VERIFY(visual->property("isVideo").toBool());
        QVERIFY(!preview->property("videoThumbnailReady").toBool());
        QVERIFY2(!panel->findChild<QQuickItem *>("galleryVideoPlayBadge-0"),
                 "Video metadata without a decoded thumbnail must not create a badge");
    }

    void hiddenEntryArtworkIsDimmed_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("folder");
        for (const auto &mode : {"masonry", "grid", "icons", "details", "columns"})
            for (bool folder : {false, true})
                QTest::newRow(qPrintable(QString(mode)+(folder ? "-folder" : "-file"))) << QString(mode) << folder;
    }

    void hiddenEntryArtworkIsDimmed() {
        QFETCH(QString, mode);
        QFETCH(bool, folder);
        QTemporaryDir directory;
        QFile svg(directory.filePath("icon.svg"));
        QVERIFY(svg.open(QIODevice::WriteOnly));
        svg.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"80\"><path fill=\"#00ff00\" d=\"M0 0h40v80H0z\"/></svg>");
        svg.close();
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("hidden-artwork");
        QVERIFY(session->applyExternalCatalog(plainCatalog(1), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "hiddenSession", mode));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QColor normal;
        int revision = 2;
        for (bool hidden : {false, true, false}) {
            auto entry = prefixedCatalog(QString::number(revision), 1)[0].toMap();
            entry["isImage"] = false;
            entry["isDir"] = folder;
            entry["isHidden"] = hidden;
            entry["highlightStyle"] = QVariantMap{{"icon", QUrl::fromLocalFile(svg.fileName()).toString()}, {"tintIcon", true}, {"normal", QVariantMap{{"foreground", "#00ff00"}}}};
            QVERIFY(session->applyExternalCatalog({entry}, revision++));
            QQuickItem *leaf = nullptr;
            QTRY_VERIFY((leaf = findVisualItem(panel, "galleryFallbackIcon-0")));
            QTRY_COMPARE(leaf->property("status").toInt(), 1);
            QTest::qWait(80);
            qreal effectiveOpacity = 1;
            for (auto *item = leaf; item; item = item->parentItem()) effectiveOpacity *= item->opacity();
            QCOMPARE(effectiveOpacity, hidden ? .5 : 1.0);
            const qreal dpr = view.devicePixelRatio();
            const QPointF origin = leaf->mapToScene(QPointF());
            QVERIFY(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01);
            QVERIFY(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01);
            QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin, QPointF(1,0));
            QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin, QPointF(0,1));
            const auto image = view.grabWindow();
            QVERIFY(!image.isNull());
            const auto center = (leaf->mapToScene(QPointF(leaf->width()/2,leaf->height()/2))*dpr).toPoint();
            const auto pixel = image.pixelColor(center);
            if (!hidden) { QVERIFY(pixel.green() > 240); normal = pixel; }
            else { QVERIFY(pixel.green() > pixel.red()+40); QVERIFY(pixel.green() < normal.green()-40); }
            const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
            if (hidden && !capture.isEmpty()) QVERIFY(image.save(QDir(capture).filePath("hidden-"+mode+(folder ? "-folder.png" : "-file.png"))));
        }
    }

    void fallbackArtworkKeepsAspectAcrossCatalogChanges_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("tinted");
        QTest::addColumn<QString>("entryKind");
        for (const auto &mode : {"masonry", "grid", "icons", "details", "columns"}) {
            for (const QString &kind : {QString("file"), QString("marked-file"), QString("marked-directory")}) {
                QTest::newRow(qPrintable(QString(mode)+"-color-"+kind)) << QString(mode) << false << kind;
                QTest::newRow(qPrintable(QString(mode)+"-tint-"+kind)) << QString(mode) << true << kind;
            }
        }
    }

    void fallbackArtworkKeepsAspectAcrossCatalogChanges() {
        QFETCH(QString, mode);
        QFETCH(bool, tinted);
        QFETCH(QString, entryKind);
        QTemporaryDir directory;
        QFile svg(directory.filePath("portrait.svg"));
        QVERIFY(svg.open(QIODevice::WriteOnly));
        svg.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"40\" height=\"80\" viewBox=\"0 0 40 80\"><path fill=\"#00ff00\" d=\"M0 0h40v80H0z\"/></svg>");
        svg.close();
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("fallback-aspect");
        QVariantMap style{{"icon", QUrl::fromLocalFile(svg.fileName()).toString()},
                          {"tintIcon", tinted}, {"color", "#00ff00"}};
        if (entryKind != "file") style["marker"] = "*";
        QVERIFY(session->applyExternalCatalog(plainCatalog(2), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "aspectSession", mode));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        QVERIFY(setPanelObjectProperties(panel, "theme", {{"mutedText", "#00ff00"}}));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        for (int revision = 2; revision <= 3; ++revision) {
            auto entries = prefixedCatalog(QString::number(revision), 2);
            for (auto &value : entries) {
                auto entry = value.toMap();
                entry["isImage"] = false;
                entry["isDir"] = entryKind == "marked-directory";
                entry["highlightStyle"] = style;
                value = entry;
            }
            QVERIFY(session->applyExternalCatalog(entries, revision));
            QQuickItem *leaf = nullptr;
            const QString leafName = tinted ? "galleryFallbackIcon-0" : "gallerySourceColorIcon-0";
            QTRY_VERIFY((leaf = findVisualItem(panel, leafName)));
            QTRY_COMPARE(leaf->property("status").toInt(), 1);
            QTest::qWait(80);
            const auto image = view.grabWindow();
            QVERIFY(!image.isNull());
            const qreal dpr = view.devicePixelRatio();
            QVERIFY2(leaf->smooth(), "Aspect-fitted artwork must filter fractional texture sampling at rest");
            const auto *imageData = static_cast<QQuickImageBasePrivate *>(QQuickItemPrivate::get(leaf));
            const QSize rasterPixels = imageData->currentPix->image().size();
            const qreal fittedHeight = qMin(leaf->height(), leaf->width() * 2);
            QVERIFY2(rasterPixels.height() >= qRound(fittedHeight * dpr),
                     qPrintable(QString("%1 raster %2x%3, displayed height %4 physical pixels")
                         .arg(leafName).arg(rasterPixels.width()).arg(rasterPixels.height())
                         .arg(fittedHeight * dpr)));
            const QRect area = QRectF(leaf->mapToScene(QPointF())*dpr,
                                     QSizeF(leaf->width()*dpr, leaf->height()*dpr)).toAlignedRect().intersected(image.rect());
            QRect ink;
            for (int y = area.top(); y <= area.bottom(); ++y)
                for (int x = area.left(); x <= area.right(); ++x) {
                    const QColor color = image.pixelColor(x,y);
                    if (color.green() > 180 && color.red() < 80 && color.blue() < 80)
                        ink |= QRect(x,y,1,1);
                }
            QVERIFY2(!ink.isEmpty(), qPrintable(leafName));
            QVERIFY2(qAbs(qreal(ink.width())/ink.height() - .5) < .07,
                     qPrintable(QString("%1 %2 rendered %3x%4").arg(mode, leafName).arg(ink.width()).arg(ink.height())));
            const QPointF origin = leaf->mapToScene(QPointF());
            QVERIFY(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01);
            QVERIFY(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01);
            QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin, QPointF(1,0));
            QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin, QPointF(0,1));
            if (revision == 3) {
                const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
                if (!capture.isEmpty()) {
                    const QString name = "aspect-" + mode + (tinted ? "-tint-" : "-color-") + entryKind + ".png";
                    QVERIFY(image.save(QDir(capture).filePath(name)));
                }
            }
        }
    }

    void fallbackFactoriesAreSharedAcrossEntries_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<bool>("providerIcon");
        for (const auto &mode : {"masonry", "columns", "details", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode) << false;
        QTest::newRow("grid-provider") << QString("grid") << true;
        QTest::newRow("icons-provider") << QString("icons") << true;
    }

    void fallbackFactoriesAreSharedAcrossEntries() {
        QFETCH(QString, mode);
        QFETCH(bool, providerIcon);
        QQuickView view;
        if (providerIcon)
            view.engine()->addImageProvider("shared-fallback-icons", new CompactIconProvider(true));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("shared-fallback-factories");
        QVERIFY(session->applyExternalCatalog(plainCatalog(8), 1));
        if (providerIcon) {
            const QVariantMap style{{"icon", "image://shared-fallback-icons/lucide/ZmlsZQ?size=128&dpr=2&revision=1"}};
            QVERIFY(session->applyExternalAppearance({
                QVariantMap{{"entryId", "layout-entry-0"}, {"highlightStyle", style}},
                QVariantMap{{"entryId", "layout-entry-1"}, {"highlightStyle", style}},
            }, 1));
        }
        auto *panel = createPanel(view, session, "sharedFallbackSession", mode);
        QVERIFY(panel);
        QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
            {"markedText", "#f0be2a"}, {"mutedText", "#23a7c4"}}));
        QVERIFY(session->applyExternalState("layout-entry-0", 0,
                                            QStringList{"layout-entry-0"}, 2));
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QList<QQmlComponent *> sources;
        QList<QQuickItem *> loaders;
        const auto checkLeaf = [&view](QQuickItem *leaf) {
            QVERIFY(leaf && !leaf->objectName().isEmpty());
            const QPointF origin = leaf->mapToScene(QPointF());
            const QPointF physical = origin * view.devicePixelRatio();
            QVERIFY2(qAbs(physical.x()-qRound64(physical.x())) < .001
                     && qAbs(physical.y()-qRound64(physical.y())) < .001,
                     qPrintable(leaf->objectName()+" physical "+QString::number(physical.x())
                                +","+QString::number(physical.y())));
            QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin, QPointF(1,0));
            QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin, QPointF(0,1));
        };
        for (int row : {0, 1}) {
            QQuickItem *icon = nullptr;
            QTRY_VERIFY((icon = panel->findChild<QQuickItem *>(
                QString("galleryFallbackIcon-%1").arg(row))));
            auto *loader = icon->parentItem();
            QVERIFY(loader);
            QTRY_COMPARE(loader->property("sourceComponent").value<QQmlComponent *>(),
                         loader->property("requestedComponent").value<QQmlComponent *>());
            icon = qobject_cast<QQuickItem *>(loader->property("item").value<QObject *>());
            QVERIFY(icon);
            QCOMPARE(loader->property("useAspectRaster").toBool(), providerIcon);
            if (providerIcon) {
                QCOMPARE(icon->metaObject()->indexOfProperty("color"), -1);
                QTRY_COMPARE(icon->property("status").toInt(), 1);
            } else {
                const QColor expected(row == 0 ? "#f0be2a" : "#23a7c4");
                QTRY_COMPARE(icon->property("color").value<QColor>(), expected);
            }
            loaders.append(loader);
            sources.append(loader->property("sourceComponent").value<QQmlComponent *>());
            QVERIFY(sources.last());
            auto *thumbnail = panel->findChild<QQuickItem *>(
                QString("galleryThumbnail-%1").arg(row));
            QVERIFY(thumbnail);
            auto *preview = thumbnail->parentItem();
            QVERIFY2(preview->findChildren<QQmlComponent *>(QString(), Qt::FindDirectChildrenOnly).isEmpty(),
                     "Fallback factories must belong to the panel, not every preview instance");
        }
        QCOMPARE(sources[0], sources[1]);
        // A row keeps its own identity/color state even though it uses the
        // same immutable factory. Exercise the bindings after a cursor move.
        session->setCurrentIndex(1);
        QTRY_VERIFY(panel->findChild<QQuickItem *>("galleryFallbackIcon-1"));
        QTest::qWait(80);
        for (int row : {0, 1})
            checkLeaf(panel->findChild<QQuickItem *>(QString("galleryFallbackIcon-%1").arg(row)));
        const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (providerIcon && !capture.isEmpty())
            QVERIFY(view.grabWindow().save(QDir(capture).filePath("shared-fallback-"+mode+"-raster.png")));
        QVERIFY(session->applyExternalAppearance({
            QVariantMap{{"entryId", "layout-entry-0"}, {"highlightStyle", QVariantMap{{"marker", "A"}}}},
            QVariantMap{{"entryId", "layout-entry-1"}, {"highlightStyle", QVariantMap{{"marker", "B"}}}},
        }, 2));
        QList<QQmlComponent *> markerSources;
        const auto visibleMarker = [panel](int row) -> QQuickItem * {
            const auto matches = panel->findChildren<QQuickItem *>(QString("galleryFallbackMarker-%1").arg(row));
            for (auto *item : matches)
                if (item->isVisible()) return item;
            return nullptr;
        };
        for (int row : {0, 1}) {
            QVERIFY(loaders[row]->setProperty("modelIconSource", QUrl()));
            QQuickItem *marker = nullptr;
            QTRY_VERIFY((marker = visibleMarker(row)));
            QCOMPARE(marker->property("text").toString(), row == 0 ? QString("A") : QString("B"));
            QCOMPARE(marker->property("color").value<QColor>(),
                     QColor(row == 0 ? "#f0be2a" : "#23a7c4"));
            markerSources.append(marker->parentItem()->property("sourceComponent").value<QQmlComponent *>());
            QVERIFY(markerSources.last());
            QTest::qWait(80);
            checkLeaf(marker);
        }
        QCOMPARE(markerSources[0], markerSources[1]);
        if (!capture.isEmpty())
            QVERIFY(view.grabWindow().save(QDir(capture).filePath("shared-fallback-"+mode
                +(providerIcon ? "-provider" : "")+".png")));
    }

    void previewSourceClassificationTracksReplacement_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"masonry", "columns", "details", "grid", "icons"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void previewSourceClassificationTracksReplacement() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("preview-source-classification");
        QVERIFY(session->applyExternalCatalog(plainCatalog(1), 1));
        auto *panel = createPanel(view, session, "sourceClassificationSession", mode);
        QVERIFY(panel);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QQuickItem *icon = nullptr;
        QTRY_VERIFY((icon = panel->findChild<QQuickItem *>("galleryFallbackIcon-0")));
        auto *loader = icon->parentItem();
        while (loader && !loader->property("modelIconSource").isValid())
            loader = loader->parentItem();
        QVERIFY(loader);
        struct SourceCase { const char *url; bool monochrome; bool system; };
        for (const auto &test : {
                 SourceCase{"qrc:/ZoinGallery/resources/FileIcon.svg", true, false},
                 SourceCase{"image://source-test/file/native?size=32&dpr=1.75", false, true},
                 SourceCase{"file:///C:/custom%20icon.png", false, false},
                 SourceCase{"", false, false}}) {
            const QUrl source(QString::fromLatin1(test.url));
            QVERIFY(loader->setProperty("modelIconSource", source));
            QTRY_COMPARE(loader->property("modelIconSourceText").toString(), source.toString());
            QCOMPARE(loader->property("hasModelIconSource").toBool(), !source.isEmpty());
            QCOMPARE(loader->property("lucideSource").toBool(), test.monochrome);
            QCOMPARE(loader->property("systemFileSource").toBool(), test.system);
        }
        auto *thumbnail = panel->findChild<QQuickItem *>("galleryThumbnail-0");
        QVERIFY(thumbnail);
        auto *preview = thumbnail->parentItem();
        QVERIFY(preview && preview->property("thumbnailHasSource").isValid());
        for (const auto &source : {QUrl("image://source-test/first"), QUrl(),
                                  QUrl("file:///C:/second%20thumbnail.png"), QUrl()}) {
            QVERIFY(thumbnail->setProperty("source", source));
            QTRY_COMPARE(preview->property("thumbnailHasSource").toBool(), !source.isEmpty());
        }
        runtime->shutdown();
    }

    void pendingThumbnailDoesNotFlashFallbackIcon() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("pending-thumbnail-icon"));
        QVERIFY(session->applyExternalCatalog(plainCatalog(1), 1));
        auto *panel = createPanel(view, session, QStringLiteral("pendingThumbnailSession"));
        QVERIFY(panel);
        QQuickItem *icon = nullptr;
        QTRY_VERIFY((icon = panel->findChild<QQuickItem *>(QStringLiteral("galleryFallbackIcon-0"))));
        auto *preview = icon->parentItem();
        while (preview && !preview->property("thumbnailHasSource").isValid()) {
            preview = preview->parentItem();
        }
        QVERIFY(preview);
        auto *entry = preview->property("entry").value<QObject *>();
        QVERIFY(entry);
        QTest::qWait(150);
        QVERIFY(icon->isVisible());
        auto snapshot = entry->property("visualRow").toMap();
        snapshot.insert("isImage", true);
        snapshot.insert("imageDimensionsKnown", true);
        snapshot.insert("imageIdUrl", "");
        QVERIFY(entry->setProperty("visualRow", snapshot));
        QVERIFY(!visibleInScene(icon));
        snapshot.insert("imageIdUrl", "file:///missing-thumbnail-regression.png");
        QVERIFY(entry->setProperty("masonryGeometryReady", false));
        QVERIFY(entry->setProperty("visualRow", snapshot));
        // The cached URL is known before geometry allows the pixel request.
        QVERIFY(!preview->property("thumbnailHasSource").toBool());
        QVERIFY(!visibleInScene(icon));
        QVERIFY(entry->setProperty("masonryGeometryReady", true));
        // A failed request must still restore the fallback.
        QTRY_VERIFY(icon->isVisible());
        snapshot.insert("imageIdUrl", "");
        snapshot.insert("isImage", false);
        snapshot.insert("imageDimensionsKnown", false);
        QVERIFY(entry->setProperty("visualRow", snapshot));
        QVERIFY(icon->isVisible());
    }

    void columnsAndDetailsUseIdenticalCompactLucideIcons() {
        for (const QString &mode : {QStringLiteral("columns"),
                                    QStringLiteral("details")}) {
            QQuickView view;
            view.engine()->addImageProvider(
                QStringLiteral("compact-icons"),
                new CompactIconProvider);
            ZoinGallery::RuntimeOptions options;
            options.persistentCache = false;
            auto *runtime = ZoinGallery::GalleryRuntime::install(
                view.engine(), options);
            QVERIFY(runtime);
            auto *session = runtime->createExternalSession(
                QStringLiteral("compact-lucide-%1").arg(mode));
            QVERIFY(session);
            QVERIFY(session->applyExternalCatalog(plainCatalog(4), 1));
            QVERIFY(session->applyExternalAppearance({QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("layout-entry-0")},
                {QStringLiteral("highlightStyle"), QVariantMap{
                     {QStringLiteral("icon"),
                      QStringLiteral(
                          "qrc:/F4QtHost/icons/lucide/folder.svg")},
                 }},
            }}, 1));

            QObject *panel = createPanel(
                view, session, QStringLiteral("compactLucideSession"), mode);
            QVERIFY(panel);
            const qreal windowDpr = view.devicePixelRatio();
            if (qAbs(windowDpr - 1.75) < 0.001)
                panel->setProperty("devicePixelRatio", windowDpr);
            session->setCurrentIndex(3);
            QVERIFY(setPanelObjectProperties(panel, "theme", QVariantMap{
                {QStringLiteral("panelBackground"),
                 QStringLiteral("#141922")},
                {QStringLiteral("mutedText"),
                 QStringLiteral("#5ab2f1")},
            }));
            auto *layout = panel->findChild<MasonryLayout *>(
                QStringLiteral("galleryViewportItem"));
            QVERIFY(layout);
            QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 4, 3000);
            auto *icon = panel->findChild<QQuickItem *>(
                QStringLiteral("galleryFallbackIcon-0"));
            QTRY_VERIFY_WITH_TIMEOUT(icon, 3000);
            QVERIFY2(icon->isVisible(), qPrintable(QStringLiteral(
                "mode=%1 visible=%2 explicitVisible=%3 source=%4 "
                "lucide=%5 system=%6 thumbnail=%7 parentVisible=%8 "
                "parent=%9")
                .arg(mode)
                .arg(icon->isVisible())
                .arg(icon->property("visible").toBool())
                .arg(icon->property("source").toUrl().toString())
                .arg(icon->property("lucideSource").toBool())
                .arg(icon->property("systemFileSource").toBool())
                .arg(icon->parentItem()
                         ? icon->parentItem()->property("source")
                               .toUrl().toString() : QString())
                .arg(icon->parentItem()
                         ? icon->parentItem()->isVisible() : false)
                .arg(icon->parentItem()
                         ? icon->parentItem()->objectName() : QString())));
            QCOMPARE(icon->width(), 16.0);
            QCOMPARE(icon->height(), 16.0);
            QCOMPARE(icon->opacity(), 1.0);
            if (mode == QStringLiteral("columns")) {
                QCOMPARE(icon->property("source").toUrl(),
                         QUrl(QStringLiteral(
                             "qrc:/F4QtHost/icons/lucide/folder.svg")));
            }

            if (qAbs(windowDpr - 1.75) < 0.001
                && QFile::exists(QStringLiteral(
                    ":/F4QtHost/icons/lucide/folder.svg"))) {
                QTRY_COMPARE_WITH_TIMEOUT(icon->property("status").toInt(),
                                          1, 3000); // Image.Ready
                view.update();
                QTest::qWait(50);
                const QImage frame = view.grabWindow().convertToFormat(
                    QImage::Format_ARGB32_Premultiplied);
                QVERIFY(!frame.isNull());

                const QPointF sceneOrigin = icon->mapToScene(QPointF{});
                const QRect physicalRect(
                    QPoint(qRound(sceneOrigin.x() * windowDpr),
                           qRound(sceneOrigin.y() * windowDpr)),
                    QSize(qRound(icon->width() * windowDpr),
                          qRound(icon->height() * windowDpr)));
                QVERIFY(frame.rect().contains(physicalRect));

                const QColor expected = icon->property(
                    "effectiveIconColor").value<QColor>();
                int closestDistance = std::numeric_limits<int>::max();
                QPoint closestPoint;
                QColor closestColor;
                for (int y = physicalRect.top();
                     y <= physicalRect.bottom(); ++y) {
                    for (int x = physicalRect.left();
                         x <= physicalRect.right(); ++x) {
                        const QColor actual = frame.pixelColor(x, y);
                        const int distance = qAbs(actual.red() - expected.red())
                            + qAbs(actual.green() - expected.green())
                            + qAbs(actual.blue() - expected.blue());
                        if (distance < closestDistance) {
                            closestDistance = distance;
                            closestPoint = QPoint(x, y);
                            closestColor = actual;
                        }
                    }
                }
                const QByteArray tintDetails = QStringLiteral(
                    "%1 icon has no theme-tinted stroke: expected %2, "
                    "closest %3 at physical (%4,%5), icon physical rect "
                    "(%6,%7 %8x%9), logical scene origin (%10,%11), DPR %12")
                    .arg(mode, expected.name(QColor::HexArgb),
                         closestColor.name(QColor::HexArgb))
                    .arg(closestPoint.x()).arg(closestPoint.y())
                    .arg(physicalRect.x()).arg(physicalRect.y())
                    .arg(physicalRect.width()).arg(physicalRect.height())
                    .arg(sceneOrigin.x(), 0, 'f', 6)
                    .arg(sceneOrigin.y(), 0, 'f', 6)
                    .arg(windowDpr, 0, 'f', 2).toUtf8();
                QVERIFY2(closestDistance <= 6, tintDetails.constData());

                const auto verifyPhysicalEdge = [windowDpr, &mode](
                        qreal edge, const QString &name) {
                    const qreal physical = edge * windowDpr;
                    const QByteArray details = QStringLiteral(
                        "%1 icon %2 edge is %3 physical pixels at DPR %4")
                        .arg(mode, name).arg(physical, 0, 'f', 6)
                        .arg(windowDpr, 0, 'f', 2).toUtf8();
                    QVERIFY2(qAbs(physical - qRound(physical)) < 0.001,
                             details.constData());
                };
                verifyPhysicalEdge(sceneOrigin.x(), QStringLiteral("left"));
                verifyPhysicalEdge(sceneOrigin.y(), QStringLiteral("top"));
                verifyPhysicalEdge(sceneOrigin.x() + icon->width(),
                                   QStringLiteral("right"));
                verifyPhysicalEdge(sceneOrigin.y() + icon->height(),
                                   QStringLiteral("bottom"));
            }

            // Large Lucide model routes are provider-rasterized for the
            // image-centric Gallery modes. Compact modes must request a new
            // frame for their actual 16-DIP slot; scaling the 128-DIP texture
            // down would discard one-physical-pixel strokes at fractional
            // DPRs when nearest-neighbour sampling is active.
            panel->setProperty("devicePixelRatio", 1.75);
            QVERIFY(session->applyExternalAppearance({QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("layout-entry-0")},
                {QStringLiteral("highlightStyle"), QVariantMap{
                     {QStringLiteral("icon"), QStringLiteral(
                         "image://compact-icons/lucide/ZmlsZQ"
                         "?size=128&dpr=2&revision=1")},
                 }},
            }}, 2));
            QTRY_COMPARE_WITH_TIMEOUT(
                icon->property("source").toUrl().scheme(),
                QStringLiteral("image"), 3000);
            const QUrlQuery compactQuery(icon->property("source").toUrl());
            QCOMPARE(compactQuery.queryItemValue(QStringLiteral("size")),
                     QStringLiteral("16"));
            QCOMPARE(compactQuery.queryItemValue(QStringLiteral("dpr")),
                     QStringLiteral("1.75"));
            QCOMPARE(QColor(compactQuery.queryItemValue(
                         QStringLiteral("color"))),
                     icon->property("effectiveIconColor").value<QColor>());
        }
    }

    void thumbnailsDisabledIgnoreLateImageDimensions_data() {
        QTest::addColumn<QString>("mode");
        for (const auto &mode : {"grid", "icons", "details", "columns"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void thumbnailsDisabledIgnoreLateImageDimensions() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("late-size.png"));
        QImage fixtureImage(160, 80, QImage::Format_ARGB32_Premultiplied);
        fixtureImage.fill(QColor(QStringLiteral("#2478b9")));
        QVERIFY(fixtureImage.save(path));

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("thumbnail-off-%1").arg(mode));
        QVERIFY(session);
        session->setThumbnailsEnabled(false);
        QVERIFY(!session->thumbnailsEnabled());
        QVERIFY(session->applyExternalCatalog({catalogEntry(0, path)}, 1, {
            {QStringLiteral("metadataDeferred"), true}}));

        QObject *panel = createPanel(
            view, session, QStringLiteral("thumbnailOffSession"), mode);
        QVERIFY(panel);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QTRY_COMPARE(layout->devicePixelRatio(), view.devicePixelRatio());
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 1, 3000);
        auto *file = session->model()->index(0, 0)
            .data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(file);
        auto *thumbnail = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryThumbnail-0"));
        auto *fallback = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryFallbackIcon-0"));
        QTRY_VERIFY(thumbnail && fallback);
        QTRY_VERIFY(fallback->isVisible());
        QVERIFY(thumbnail->property("source").toUrl().isEmpty());
        const auto expectedMode = mode == QStringLiteral("grid") ? MasonryLayout::Grid
            : mode == QStringLiteral("icons") ? MasonryLayout::Icons
            : mode == QStringLiteral("details") ? MasonryLayout::Details
            : MasonryLayout::Columns;
        QTRY_COMPARE(layout->presentationMode(), expectedMode);
        const QRectF fixedGeometry = layout->indexGeometry(0);
        panel->setProperty("presentationMode", QStringLiteral("masonry"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Masonry, 3000);
        const QRectF expectedDisabledGeometry = layout->indexGeometry(0);
        panel->setProperty("presentationMode", mode);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->presentationMode() != MasonryLayout::Masonry, 3000);
        QCOMPARE(layout->indexGeometry(0), fixedGeometry);

        ImageInfo info;
        info.path = QFileInfo(path).absoluteFilePath();
        info.requestNamespace = session->sessionId();
        info.imageSize = QSize(160, 80);
        info.fileSize = QFileInfo(path).size();
        info.lastModified = QFileInfo(path).lastModified();
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        decoder->imagesInfoReady({info});
        QTRY_VERIFY_WITH_TIMEOUT(file->fullSize().isValid(), 3000);
        QCOMPARE(thumbnail->property("source").toUrl(), QUrl());
        QCOMPARE(layout->indexGeometry(0), fixedGeometry);

        panel->setProperty("presentationMode", QStringLiteral("masonry"));
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Masonry, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(0).isValid(), 3000);
        const QRectF disabledGeometry = layout->indexGeometry(0);
        QCOMPARE(disabledGeometry, expectedDisabledGeometry);
        QVERIFY(thumbnail->property("source").toUrl().isEmpty());

        const qreal dpr = view.devicePixelRatio();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        const QPointF fallbackOrigin = fallback->mapToScene(QPointF());
        for (const qreal coordinate : {fallbackOrigin.x() * dpr,
                                       fallbackOrigin.y() * dpr}) {
            QVERIFY2(qAbs(coordinate - qRound(coordinate)) < 0.01,
                     qPrintable(QStringLiteral("%1 at %2 physical px")
                         .arg(fallback->objectName()).arg(coordinate)));
        }
        QCOMPARE(fallback->mapToScene(QPointF(1, 0)) - fallbackOrigin,
                 QPointF(1, 0));
        QCOMPARE(fallback->mapToScene(QPointF(0, 1)) - fallbackOrigin,
                 QPointF(0, 1));
        const QImage frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        const QRect iconRect(
            qRound(fallbackOrigin.x() * dpr),
            qRound(fallbackOrigin.y() * dpr),
            qRound(fallback->width() * dpr),
            qRound(fallback->height() * dpr));
        QVERIFY(frame.rect().contains(iconRect));
        const QImage iconCapture = frame.copy(iconRect);
        if (!qEnvironmentVariable("F4_THUMBNAIL_POLICY_CAPTURE").isEmpty())
            QVERIFY(iconCapture.save(qEnvironmentVariable(
                "F4_THUMBNAIL_POLICY_CAPTURE")));
        QSet<QRgb> renderedColors;
        for (int y = 0; y < iconCapture.height(); ++y) {
            for (int x = 0; x < iconCapture.width(); ++x)
                renderedColors.insert(iconCapture.pixel(x, y));
        }
        QVERIFY(renderedColors.size() > 1);

        session->setThumbnailsEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(
            layout->indexGeometry(0).size()
                != expectedDisabledGeometry.size(),
            3000);
        runtime->shutdown();
    }

    void columnsTextUsesPhysicalPixelGrid() {
        const QFont originalFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([originalFont] {
            QGuiApplication::setFont(originalFont);
        });
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
#endif
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("columns-pixel-grid"));
        QVERIFY(session->applyExternalCatalog(plainCatalog(180), 1));
        auto *panel = createPanel(view, session, QStringLiteral("columnsPixelSession"), QStringLiteral("columns"));
        QVERIFY(panel);
        auto *item = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(item && layout);
        const qreal dpr = view.devicePixelRatio();
        panel->setProperty("devicePixelRatio", dpr);
        item->setX(.25);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        for (int columns : {2, 3}) {
            layout->setColumnCount(columns);
            QVERIFY(setPanelObjectProperties(panel, "metrics",
                {{"columnPadding", qRound((columns == 2 ? 5 : 13) * dpr) / dpr}}));
            panel->setProperty("separateFileExtensions", columns == 3);
            item->setX(columns == 3 ? .375 : .25);
            item->setWidth(columns == 3 ? 631.5 : 640);
            // Let the queued rewrap/polish start its animations before testing
            // their settled flags; otherwise they can still read false here.
            QTest::qWait(50);
            // Animated leaves need not be aligned until their final frame.
            const auto settled = [&] {
                if (panel->property("cursorPixelAlignmentSuspended").toBool()) return false;
                for (const auto &index : layout->visibleIndexes()) {
                    auto *tile = layout->itemForIndex(index.toInt());
                    if (tile && tile->property("geometryAnimationRunning").toBool()) return false;
                }
                return true;
            };
            QTRY_VERIFY_WITH_TIMEOUT(settled(), 3000);
            // Flags can settle before queued leaf/layout corrections finish.
            // Observe actual stable origins across rendered frames; do not
            // use pixel alignment itself as the settlement predicate.
            QList<QPointF> previousOrigins;
            int stableFrames = 0;
            QElapsedTimer settling;
            settling.start();
            while (stableFrames < 3 && settling.elapsed() < 3000) {
                QSignalSpy swapped(&view, &QQuickWindow::frameSwapped);
                view.update();
                QVERIFY(swapped.wait(1000));
                QList<QPointF> origins;
                const auto collect = [&](auto &&self, QQuickItem *leaf) -> void {
                    if (leaf->isVisible() && (leaf->objectName().startsWith("galleryBaseName-")
                        || leaf->objectName().startsWith("galleryExtension-")
                        || leaf->objectName().startsWith("galleryFallbackIcon-")))
                        origins.append(leaf->mapToScene(QPointF()));
                    for (auto *child : leaf->childItems()) self(self, child);
                };
                collect(collect, item);
                stableFrames = settled() && !origins.isEmpty()
                    && origins == previousOrigins ? stableFrames + 1 : 0;
                previousOrigins = std::move(origins);
            }
            QCOMPARE(stableFrames, 3);
            int checked = 0;
            const auto visit = [&](auto &&self, QQuickItem *leaf) -> void {
                if (leaf->isVisible() && (leaf->objectName().startsWith("galleryBaseName-")
                    || leaf->objectName().startsWith("galleryExtension-")
                    || leaf->objectName().startsWith("galleryFallbackIcon-"))) {
                    const auto origin = leaf->mapToScene(QPointF());
                    const auto physical = origin * dpr;
                    QVERIFY2(qAbs(physical.x()-qRound64(physical.x())) < .001
                        && qAbs(physical.y()-qRound64(physical.y())) < .001,
                        qPrintable(QString("%1 columns=%2 physical=%3,%4")
                            .arg(leaf->objectName()).arg(columns).arg(physical.x()).arg(physical.y())));
                    QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin, QPointF(1,0));
                    QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin, QPointF(0,1));
                    ++checked;
                }
                for (auto *child : leaf->childItems()) self(self,child);
            };
            visit(visit,item);
            QVERIFY(checked > columns);
            const int rows = layout->rowsPerColumn();
            const int capacity = rows * columns;
            QCOMPARE(layout->contentY(), 0.0);
            const qreal right = layout->paddingLeft() + columns * layout->columnStride();
            QVERIFY(right < layout->width());
            const qreal y = layout->indexGeometry(0).center().y();
            QCOMPARE(layout->indexAtViewport(right - 1 / dpr, y), capacity - rows);
            const auto visible = layout->visibleIndexes();
            QVERIFY2(visible.size() == capacity,
                qPrintable(QString("expected %1 cells, got %2, right edge at %3 physical px")
                    .arg(capacity).arg(visible.size()).arg(right * dpr)));
            QVERIFY(!layout->indexIntersectsViewport(capacity));
            QCOMPARE(layout->indexAtViewport(right + 1 / dpr, y), -1);
            QVERIFY(layout->indexesInViewportRect(right + 1 / dpr, 0,
                layout->width() - right, layout->height()).isEmpty());
            const auto capture = view.grabWindow();
            QVERIFY(!capture.isNull());
            if (qEnvironmentVariableIsSet("F4_COLUMNS_CAPTURE"))
                QVERIFY(capture.save(qEnvironmentVariable("F4_COLUMNS_CAPTURE")+QString::number(columns)+".png"));
            // A genuine partial scroll still exposes the next stripe.
            layout->setContentY(layout->columnStride() / 2);
            QTRY_VERIFY(layout->visibleIndexes().contains(capacity));
            layout->setContentY(layout->columnStride());
            QTRY_COMPARE(layout->visibleIndexes().size(), capacity);
            QCOMPARE(layout->visibleIndexes().first().toInt(), rows);
            layout->setContentY(0);
        }
    }

    void masonryFirstRowLucideProviderUsesPhysicalRasterAndGrid() {
        QQuickView view;
        auto *checkerProvider = new CompactIconProvider(true);
        view.engine()->addImageProvider(
            QStringLiteral("masonry-icons"), checkerProvider);
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("masonry-first-row-pixel-grid"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(4), 1));
        QVERIFY(session->applyExternalAppearance({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("layout-entry-0")},
            {QStringLiteral("highlightStyle"), QVariantMap{
                 {QStringLiteral("icon"), QStringLiteral(
                      "image://masonry-icons/lucide/ZmlsZQ"
                      "?size=128&dpr=2&revision=1")},
             }},
        }}, 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("masonryFirstRowSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem && layout);
        panelItem->setX(0.25);
        panelItem->setY(0.25);
        const qreal dpr = view.devicePixelRatio();
        panel->setProperty("devicePixelRatio", dpr);

        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 4, 3000);
        auto *icon = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryFallbackIcon-0"));
        QVERIFY(icon);
        QTRY_VERIFY_WITH_TIMEOUT(icon->isVisible(), 3000);
        QTRY_COMPARE_WITH_TIMEOUT(icon->property("status").toInt(), 1,
                                  3000);

        const QSize expectedPhysicalSize(
            qRound(icon->width() * dpr), qRound(icon->height() * dpr));
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_COMPARE(checkerProvider->lastRequestedSize, expectedPhysicalSize);
        const QPointF origin = icon->mapToScene(QPointF{});
        qInfo().nospace() << "masonry icon geometry=" << icon->x() << ','
                          << icon->y() << ' ' << icon->width() << 'x'
                          << icon->height() << " scene=" << origin
                          << " sourceSize="
                          << icon->property("sourceSize").toSize()
                          << " offset="
                          << icon->property("pixelGridOffset").toPointF();
        const auto onPhysicalGrid = [dpr](qreal value) {
            return qAbs(value * dpr - qRound(value * dpr)) < 0.001;
        };
        QVERIFY(onPhysicalGrid(origin.x()));
        QVERIFY(onPhysicalGrid(origin.y()));
        QVERIFY(onPhysicalGrid(origin.x() + icon->width()));
        QVERIFY(onPhysicalGrid(origin.y() + icon->height()));
        const QPointF unitX = icon->mapToScene(QPointF(1, 0)) - origin;
        const QPointF unitY = icon->mapToScene(QPointF(0, 1)) - origin;
        QCOMPARE(unitX, QPointF(1, 0));
        QCOMPARE(unitY, QPointF(0, 1));

        // Moving an ancestor after layout must invalidate the leaf's
        // scene-space correction even though the panel itself has not moved.
        auto *ancestor = new QQuickItem(view.contentItem());
        ancestor->setSize(QSizeF(view.width(), view.height()));
        panelItem->setParentItem(ancestor);
        ancestor->setX(0.25);
        ancestor->setY(0.25);
        QTest::qWait(100);
        const QPointF moved = icon->mapToScene(QPointF{});
        qInfo() << "first-row physical origin after ancestor movement" << moved * dpr;
        QVERIFY(onPhysicalGrid(moved.x()));
        QVERIFY(onPhysicalGrid(moved.y()));
        for (int index = 0; index < 4; ++index) {
            auto *leaf = panel->findChild<QQuickItem *>(
                QStringLiteral("galleryFallbackIcon-%1").arg(index));
            QVERIFY(leaf && leaf->isVisible());
            const QPointF position = leaf->mapToScene(QPointF{});
            QVERIFY2(onPhysicalGrid(position.x()) && onPhysicalGrid(position.y()),
                     qPrintable(QStringLiteral("%1 physical origin %2,%3")
                         .arg(leaf->objectName()).arg(position.x() * dpr)
                         .arg(position.y() * dpr)));
            QVERIFY(onPhysicalGrid(position.x() + leaf->width()));
            QVERIFY(onPhysicalGrid(position.y() + leaf->height()));
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - position, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - position, QPointF(0, 1));
        }

        const QImage raster = view.grabWindow();
        QVERIFY(!raster.isNull());
        const QRect region(QPoint(qRound(moved.x() * dpr), qRound(moved.y() * dpr)),
                           expectedPhysicalSize);
        QVERIFY(raster.rect().contains(region));
        const QImage crop = raster.copy(region);
        const QString captureDirectory = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!captureDirectory.isEmpty()) {
            QVERIFY(QDir().mkpath(captureDirectory));
            QVERIFY(raster.save(captureDirectory + QStringLiteral("/masonry-window.png")));
            QVERIFY(crop.save(captureDirectory + QStringLiteral("/masonry-icon.png")));
        }
        const QColor ink = crop.pixelColor(0, 0);
        const QColor background = crop.pixelColor(1, 0);
        QVERIFY(ink != background);
        for (int y = 0; y < crop.height(); ++y)
            for (int x = 0; x < crop.width(); ++x)
                QCOMPARE(crop.pixelColor(x, y), (x + y) % 2 ? background : ink);
    }

    void reusedFileDoesNotQueueTintedFolderArtwork_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("grid") << QStringLiteral("grid");
        QTest::newRow("icons") << QStringLiteral("icons");
        QTest::newRow("columns") << QStringLiteral("columns");
        QTest::newRow("details") << QStringLiteral("details");
    }

    void reusedFileDoesNotQueueTintedFolderArtwork() {
        QFETCH(QString, mode);
        QQuickView view;
        // Windows can otherwise initially place the test on another monitor
        // with a different scale from the pre-exposure window.
        view.setPosition(view.screen()->availableGeometry().center() - QPoint(320, 180));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("file-to-folder-" + mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("app.png");
        QImage art(32, 32, QImage::Format_RGB32);
        art.fill(Qt::green);
        QVERIFY(art.save(path));
        auto file = catalogEntry(0);
        file["highlightStyle"] = QVariantMap{{"icon", QUrl::fromLocalFile(path).toString()}};
        QVERIFY(session->applyExternalCatalog({file}, 1));
        auto *panel = createPanel(view, session, "fileToFolderSession", mode, view.devicePixelRatio());
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        QQuickItem *original = nullptr;
        QTRY_VERIFY((original = findVisualItem(view.contentItem(), "gallerySourceColorIcon-0")));
        QTRY_COMPARE(original->property("status").toInt(), 1);
        QVERIFY(original->property("asynchronous").toBool());
        QSignalSpy requests(original, SIGNAL(sourceChanged(QUrl)));
        QVERIFY(requests.isValid());

        const QString url = QStringLiteral("qrc:/ZoinGallery/resources/FolderIcon.svg");
        auto folder = catalogEntry(0);
        folder["entryId"] = "folder";
        folder["name"] = "folder";
        folder["isDir"] = true;
        folder["highlightStyle"] = QVariantMap{{"icon", url}, {"tintIcon", true}};
        QVERIFY(session->applyExternalCatalog({folder}, 2));
        const QImage first = view.grabWindow();
        QVERIFY(!first.isNull());
        auto *icon = findVisualItem(view.contentItem(), "galleryFallbackIcon-0");
        QVERIFY(icon && visibleInScene(icon));
        QCOMPARE(icon->property("source").toUrl(), QUrl(url));
        // The outgoing file renderer can remain alive until the next event
        // turn. Its asynchronous request would also stall the shared SVG.
        for (const auto &args : requests)
            QVERIFY(args.first().toUrl() != QUrl(url));
        QCOMPARE(icon->property("status").toInt(), 1);
        const auto dpr = view.devicePixelRatio();
        const auto origin = icon->mapToScene(QPointF());
        const auto physical = origin * dpr;
        if (qEnvironmentVariableIsSet("ZOIN_FOLDER_FIRST_FRAME"))
            QVERIFY(first.save(qEnvironmentVariable("ZOIN_FOLDER_FIRST_FRAME") + mode + ".png"));
        const auto center = icon->mapToScene(icon->boundingRect().center()) * dpr;
        QCOMPARE(first.pixelColor(center.toPoint()), icon->property("effectiveIconColor").value<QColor>());
        QVERIFY2(qAbs(physical.x() - qRound(physical.x())) < .001
                 && qAbs(physical.y() - qRound(physical.y())) < .001,
                 qPrintable(QString("folder origin %1,%2 physical px").arg(physical.x()).arg(physical.y())));
        QCOMPARE(icon->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(icon->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        if (mode == "columns" || mode == "details") {
            // The compact file's raster is already in the image cache.
            // Returning to it must not draw the generic placeholder first.
            QCoreApplication::processEvents();
            QVERIFY(session->applyExternalCatalog({file}, 3));
            const QImage returned = view.grabWindow();
            auto *restored = findVisualItem(view.contentItem(), "gallerySourceColorIcon-0");
            QVERIFY(restored && visibleInScene(restored));
            QCOMPARE(restored->property("status").toInt(), 1);
            const auto top = restored->mapToScene(QPointF());
            QVERIFY(qAbs(top.x() * dpr - qRound(top.x() * dpr)) < .001);
            QVERIFY(qAbs(top.y() * dpr - qRound(top.y() * dpr)) < .001);
            QCOMPARE(restored->mapToScene(QPointF(1, 0)) - top, QPointF(1, 0));
            QCOMPARE(restored->mapToScene(QPointF(0, 1)) - top, QPointF(0, 1));
            const auto point = restored->mapToScene(restored->boundingRect().center()) * dpr;
            QCOMPARE(returned.pixelColor(point.toPoint()), QColor(Qt::green));
        }
        runtime->shutdown();
    }

    void nonLucideIconsPreserveTheirSourceColors() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString iconPath = directory.filePath(
            QStringLiteral("native-colour-icon.png"));
        QImage icon(20, 12, QImage::Format_ARGB32_Premultiplied);
        icon.fill(QColor(QStringLiteral("#f12a53")));
        for (int y = 0; y < icon.height(); ++y) {
            for (int x = icon.width() / 2; x < icon.width(); ++x)
                icon.setPixelColor(x, y, QColor(QStringLiteral("#19c97a")));
        }
        QVERIFY(icon.save(iconPath));

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("source-colour-icon-contract"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(2), 1));
        const QVariantMap sourceColourStyle{
            {QStringLiteral("icon"), QUrl::fromLocalFile(iconPath).toString()},
        };
        const QVariantMap lucideStyle{
            {QStringLiteral("icon"),
             QStringLiteral("qrc:/F4QtHost/icons/lucide/file.svg")},
        };
        QVERIFY(session->applyExternalAppearance({
            QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("layout-entry-0")},
                {QStringLiteral("highlightStyle"), sourceColourStyle},
            },
            QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("layout-entry-1")},
                {QStringLiteral("highlightStyle"), lucideStyle},
            },
        }, 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("sourceColourIconSession"),
            QStringLiteral("grid"));
        QVERIFY(panel);
        auto findItem = [panel](const QString &name) {
            return panel->findChild<QQuickItem *>(name);
        };

        QTRY_VERIFY_WITH_TIMEOUT(
            findItem(QStringLiteral("gallerySourceColorIcon-0")), 3000);
        auto *sourceColourIcon = findItem(
            QStringLiteral("gallerySourceColorIcon-0"));
        auto *sourceMask = findItem(QStringLiteral("galleryFallbackIcon-0"));
        auto *lucideMask = findItem(QStringLiteral("galleryFallbackIcon-1"));
        auto *lucideSourceColour = findItem(
            QStringLiteral("gallerySourceColorIcon-1"));
        QVERIFY(sourceColourIcon && sourceMask && lucideMask);
        QVERIFY(!lucideSourceColour);
        QTRY_VERIFY_WITH_TIMEOUT(sourceColourIcon->isVisible(), 3000);
        QVERIFY(!sourceMask->isVisible());
        QVERIFY2(lucideMask->isVisible(), qPrintable(QStringLiteral(
            "lucide visible=%1 explicitVisible=%2 source=%3 "
            "parentVisible=%4 parent=%5")
            .arg(lucideMask->isVisible())
            .arg(lucideMask->property("visible").toBool())
            .arg(lucideMask->property("source").toUrl().toString())
            .arg(lucideMask->parentItem()
                     ? lucideMask->parentItem()->isVisible() : false)
            .arg(lucideMask->parentItem()
                     ? lucideMask->parentItem()->objectName() : QString())));
        QCOMPARE(sourceColourIcon->opacity(), 1.0);
        QCOMPARE(sourceColourIcon->property("fillMode").toInt(),
                 1); // Image.PreserveAspectFit
        QCOMPARE(sourceColourIcon->property("asynchronous").toBool(), true);
        QCOMPARE(sourceColourIcon->metaObject()->indexOfProperty("color"),
                 -1);
        auto *emptyThumbnail = findItem(
            QStringLiteral("galleryThumbnail-0"));
        auto *previewBackdrop = findItem(
            QStringLiteral("galleryThumbnailBackdrop-0"));
        QVERIFY(emptyThumbnail && previewBackdrop);
        QVERIFY(!emptyThumbnail->isVisible());
        QVERIFY(!previewBackdrop->isVisible()); // Grid keeps the source colours on a transparent tile.
        auto *sourceColourSlot = sourceColourIcon->parentItem();
        QVERIFY(sourceColourSlot);
        while (sourceColourSlot
               && sourceColourSlot->parentItem()
                      != previewBackdrop->parentItem()) {
            sourceColourSlot = sourceColourSlot->parentItem();
        }
        QVERIFY(sourceColourSlot);
        const auto previewChildren = previewBackdrop->parentItem()->childItems();
        QVERIFY(previewChildren.indexOf(previewBackdrop)
                < previewChildren.indexOf(sourceColourSlot));

        // The empty thumbnail layer used to remain visible because its `url`
        // property was compared directly with a string. Its black loading
        // backdrop sat above full-colour icons and multiplied every RGB
        // channel by 0.8 (0.7 with the dark system colour scheme). The card
        // remains visible now, but its earlier sibling position keeps the
        // opaque source-colour pixels untouched.
        QTest::qWait(100);
        const QImage sourceColourFrame = view.grabWindow();
        QVERIFY(!sourceColourFrame.isNull());
        for (auto *leaf : {sourceColourIcon, lucideMask}) {
            const QPointF origin = leaf->mapToScene(QPointF());
            const QPointF physical = origin * view.devicePixelRatio();
            QVERIFY2(qAbs(physical.x()-qRound64(physical.x())) < .001
                     && qAbs(physical.y()-qRound64(physical.y())) < .001,
                     qPrintable(leaf->objectName()+" physical "+QString::number(physical.x())
                                +","+QString::number(physical.y())));
            QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin, QPointF(1,0));
            QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin, QPointF(0,1));
        }
        const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!capture.isEmpty())
            QVERIFY(sourceColourFrame.save(QDir(capture).filePath("shared-fallback-source-colour.png")));
        const QPointF sceneSample = sourceColourIcon->mapToScene(QPointF(
            sourceColourIcon->width() * 0.25,
            sourceColourIcon->height() * 0.5));
        const qreal frameDpr = qreal(sourceColourFrame.width()) / view.width();
        const QPoint frameSample(qRound(sceneSample.x() * frameDpr),
                                 qRound(sceneSample.y() * frameDpr));
        QVERIFY(sourceColourFrame.rect().contains(frameSample));
        const QColor renderedSourceColour = sourceColourFrame.pixelColor(
            frameSample);
        QVERIFY2(qAbs(renderedSourceColour.red() - 241) <= 1
                 && qAbs(renderedSourceColour.green() - 42) <= 1
                 && qAbs(renderedSourceColour.blue() - 83) <= 1,
                 qPrintable(renderedSourceColour.name(QColor::HexArgb)));

        auto *sourceColourLayout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *sourceColourBrick = sourceColourLayout
            ? sourceColourLayout->currentItem() : nullptr;
        QVERIFY(sourceColourBrick);
        QVariant sizedRoute;
        QVERIFY(QMetaObject::invokeMethod(
            sourceColourBrick, "sourceColorIconAtSize",
            Q_RETURN_ARG(QVariant, sizedRoute),
            Q_ARG(QVariant, QVariant(QStringLiteral(
                "image://f4-icons/file/LQ?size=128&dpr=2&revision=1"))),
            Q_ARG(QVariant, QVariant(16.0)),
            Q_ARG(QVariant, QVariant())));
        const QUrlQuery sizedQuery(QUrl(sizedRoute.toString()));
        QCOMPARE(sizedQuery.queryItemValue(QStringLiteral("size")),
                 QStringLiteral("16"));
        QCOMPARE(sizedQuery.queryItemValue(QStringLiteral("dpr")),
                 QStringLiteral("1"));
        QVERIFY(!sizedQuery.hasQueryItem(QStringLiteral("color")));

        panel->setProperty("presentationMode", QStringLiteral("details"));
        QTRY_VERIFY_WITH_TIMEOUT(
            findItem(QStringLiteral("gallerySourceColorIcon-0"))->isVisible(),
            3000);
        sourceColourIcon = findItem(
            QStringLiteral("gallerySourceColorIcon-0"));
        sourceMask = findItem(QStringLiteral("galleryFallbackIcon-0"));
        QVERIFY(sourceColourIcon && sourceMask);
        QVERIFY(sourceColourIcon->isVisible());
        QVERIFY(!sourceMask->isVisible());
        QCOMPARE(sourceColourIcon->opacity(), 1.0);
        QCOMPARE(sourceColourIcon->property("asynchronous").toBool(), true);

        runtime->shutdown();
    }

    void fractionalDetailsDensityPreservesRowPhaseAndContentExtent() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("fractional-details-density"));
        QVERIFY(session);

        constexpr int entryCount = 37;
        constexpr qreal requestedExtent = 24.2;
        QVERIFY(session->applyExternalCatalog(plainCatalog(entryCount), 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("fractionalDetailsSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("showDetailsHeader", false);
        panel->setProperty("density", requestedExtent);

        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Details, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), entryCount, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(layout->density() - requestedExtent) < 0.0001, 3000);
        const qreal rowExtent = qRound(requestedExtent * layout->devicePixelRatio())
            / layout->devicePixelRatio();
        const qreal usableViewportHeight = layout->height()
            - layout->paddingTop() - layout->paddingBottom();
        const int completeVisibleRows = qMax(
            1, int(std::floor(usableViewportHeight / rowExtent
                              + 0.000000001)));
        const qreal trailingViewportRemainder = qMax<qreal>(
            0, usableViewportHeight - completeVisibleRows * rowExtent);
        const qreal expectedContentHeight = layout->paddingTop()
            + entryCount * rowExtent + trailingViewportRemainder
            + layout->paddingBottom();
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(layout->contentHeight() - expectedContentHeight) < 0.0001,
            3000);

        // Check both the strategy geometry and the instantiated QQuickItem.
        // The configured density is retained; the cached physical row pitch
        // drives both analytical geometry and instantiated delegates.
        const QList<int> visibleRows{0, 1, 4, 5, 10};
        for (const int index : visibleRows) {
            const QRectF geometry = layout->indexGeometry(index);
            QVERIFY2(qAbs(geometry.y() - index * rowExtent) < 0.0001,
                     qPrintable(QStringLiteral(
                         "row %1 strategy y=%2 expected=%3")
                         .arg(index).arg(geometry.y())
                         .arg(index * rowExtent)));
            QVERIFY(qAbs(geometry.height() - rowExtent) < 0.0001);

            QQuickItem *surface = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (surface = panel->findChild<QQuickItem *>(
                    QStringLiteral("gallerySelectionSurface-%1")
                        .arg(index))),
                3000);
            QQuickItem *brick = surface->parentItem();
            QVERIFY(brick);
            QTRY_VERIFY2_WITH_TIMEOUT(
                qAbs(brick->y() - qRound(index * rowExtent * layout->devicePixelRatio())
                     / layout->devicePixelRatio()) < 0.0001,
                qPrintable(QStringLiteral(
                    "row %1 delegate y=%2 expected=%3")
                    .arg(index).arg(brick->y())
                    .arg(index * rowExtent)),
                3000);
            QTRY_VERIFY2_WITH_TIMEOUT(
                qAbs(brick->height() - (qRound((index + 1) * rowExtent * layout->devicePixelRatio())
                    - qRound(index * rowExtent * layout->devicePixelRatio()))
                        / layout->devicePixelRatio()) < 0.0001,
                qPrintable(QStringLiteral(
                    "row %1 delegate height=%2 expected=%3")
                    .arg(index).arg(brick->height()).arg(rowExtent)),
                3000);
        }
    }

    void masonryParentReentryKeepsRequestedCursor() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("parent-reentry"));
        QVERIFY(session);
        const auto child = prefixedCatalog(QStringLiteral("child"), 100);
        const auto parent = prefixedCatalog(QStringLiteral("parent"), 80);
        QVariantList preview;
        for (int row = 0; row < child.size(); row += 3) {
            preview.append(child.at(row));
        }
        qulonglong revision = 0;
        const auto apply = [&](const QVariantList &rows,
                               const QString &path, int cursor) {
            return session->applyExternalCatalog(rows, ++revision, {
                {QStringLiteral("currentPath"), path},
                {QStringLiteral("cursorIndex"), cursor},
                {QStringLiteral("cursorEntryId"), rows.at(cursor).toMap()
                     .value(QStringLiteral("entryId"))},
            });
        };
        QVERIFY(apply(child, QStringLiteral("/child"), 0));
        QObject *panel = createPanel(
            view, session, QStringLiteral("reentrySession"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        for (int cycle = 0; cycle < 3; ++cycle) {
            QTRY_COMPARE(session->currentIndex(), 0);
            QTRY_COMPARE(layout->contentY(), qreal(0));
            QVERIFY(apply(parent, QStringLiteral("/"), 50));
            QTest::qWait(250);
            QCOMPARE(session->currentIndex(), 50);
            QVERIFY(layout->contentY() > 0);
            QVERIFY(apply(preview, QStringLiteral("/child"), 0));
            QTest::qWait(50);
            // f4 brackets the short-to-full catalog handoff in a renderer
            // transaction. Without it, the viewport timer can conceal the
            // accumulating padding error by restoring the old offset later.
            QVERIFY(QMetaObject::invokeMethod(
                panel, "beginPresentationStateUpdate", Q_ARG(QVariant, false)));
            QVERIFY(apply(child, QStringLiteral("/child"), 0));
            QVERIFY(QMetaObject::invokeMethod(
                panel, "endPresentationStateUpdate", Q_ARG(QVariant, false)));
            QTest::qWait(250);
            QCOMPARE(session->currentIndex(), 0);
            QCOMPARE(layout->currentIndex(), 0);
            QCOMPARE(panel->property("visualCursorIndex").toInt(), 0);
            QCOMPARE(layout->contentY(), qreal(0));
            // Once delegates are visible, metadata/geometry refreshes use
            // the cursor anchor rather than the leading-row anchor.
            QVERIFY(QMetaObject::invokeMethod(
                panel, "beginPresentationStateUpdate", Q_ARG(QVariant, false)));
            layout->setSpacing(layout->spacing() + 1);
            QVERIFY(QMetaObject::invokeMethod(
                panel, "endPresentationStateUpdate", Q_ARG(QVariant, false)));
            QCOMPARE(layout->contentY(), qreal(0));
        }
    }

    void masonryPageNavigationSurvivesCachedMetadataAfterReentry() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("first-page-after-entry");
        const auto parent = prefixedCatalog("page-parent", 80);
        auto *decoder = runtime->findChild<DecodeManager *>();
        decoder->setImageCacheMode(CacheUsageMode::On);
        QVariantList child{QVariantMap{{"entryId", "page-up"}, {"index", 0},
            {"name", ".."}, {"isDir", true}, {"isImage", false}}};
        for (int row = 1; row < 356; ++row) {
            const QString key = QStringLiteral("page-child-%1").arg(row);
            ImageInfo info;
            info.source = {.resourceId = key, .sourceKey = key, .contentVersion = "v1",
                .versionStrength = "strong", .displayName = "image.jpg", .size = 4096 + row};
            info.sourceVersionToken = "v1";
            info.imageSize = row % 3 ? QSize(3000, 2000) : QSize(2000, 3000);
            PersistentDerivedImageCache::storeMetadata(info);
            child.append(QVariantMap{{"entryId", key}, {"index", row}, {"name", "image.jpg"},
                {"isImage", true}, {"resourceId", key}, {"sourceKey", key}, {"contentVersion", "v1"},
                {"versionStrength", "strong"}, {"size", 4096 + row}, {"sizeKnown", true}});
        }
        qulonglong revision = 0;
        const auto apply = [&](const QVariantList &rows, const QString &path, int cursor) {
            return session->applyExternalCatalog(rows, ++revision, {
                {"currentPath", path}, {"cursorIndex", cursor},
                {"cursorEntryId", rows.at(cursor).toMap().value("entryId")}
            });
        };
        QVERIFY(apply(child, "/child", 0));
        auto *panel = createPanel(view, session, "firstPageSession");
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *animation = panel->findChild<QObject *>("galleryPanelScrollAnimation");
        QVERIFY(panelItem && layout && animation);
        panelItem->setSize(QSizeF(1000, 900));
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        layout->setDensity(160);
        QTest::qWait(400);
        panelItem->forceActiveFocus();
        view.requestActivate();
        const auto pageKey = [&](Qt::Key key) {
            QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &press);
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(&view, &release);
        };
        for (int cycle = 0; cycle < 4; ++cycle) {
            QVERIFY(apply(parent, "/", 70));
            QTest::qWait(250);
            QVERIFY(layout->contentY() > 0);
            QVERIFY(QMetaObject::invokeMethod(panel, "beginPresentationStateUpdate", Q_ARG(QVariant, false)));
            QVariantMap state{{"currentPath", "/child"}, {"cursorIndex", 0},
                {"cursorEntryId", "page-up"}, {"metadataDeferred", true},
                {"catalogRowsDeferred", true}, {"totalCount", child.size()}};
            QVERIFY(session->applyExternalCatalog(child.mid(0, 48), ++revision, state));
            QVERIFY(QMetaObject::invokeMethod(panel, "endPresentationStateUpdate", Q_ARG(QVariant, false)));
            QTest::qWait(40);
            QVERIFY(QMetaObject::invokeMethod(panel, "beginPresentationStateUpdate", Q_ARG(QVariant, false)));
            state["catalogRowsDeferred"] = false;
            state["catalogDelta"] = QVariantMap{{"baseCatalogRevision", revision},
                {"oldTotalCount", child.size()}, {"ranges", QVariantList{QVariantMap{
                    {"oldIndex", 0}, {"index", 0}, {"count", child.size()}}}}};
            QVERIFY(session->applyExternalCatalog(child, ++revision, state));
            QVERIFY(QMetaObject::invokeMethod(panel, "endPresentationStateUpdate", Q_ARG(QVariant, false)));
            QTest::qWait(cycle % 2 ? 250 : 40);
            QCOMPARE(session->currentIndex(), 0);
            QCOMPARE(layout->contentY(), qreal(0));
            QTimer::singleShot(30, session, [session]() {
                // A newly visible row can publish the same cached dimensions
                // while PageDown is animating. Its geometry stays unchanged.
                auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
                emit model->dataChanged(model->index(0), model->index(355),
                    {FileListModel::IsImageRole, FileListModel::FolderRole,
                     FileListModel::ImageFullSizeRole});
            });
            pageKey(Qt::Key_PageDown);
            const qreal destination = animation->property("to").toReal();
            QVERIFY2(destination >= layout->height() * .65,
                     qPrintable(QStringLiteral("PageDown moved only %1 of %2 pixels")
                         .arg(destination).arg(layout->height())));
            QTest::qWait(300);
            QVERIFY2(qAbs(layout->contentY() - destination) < 1,
                qPrintable(QStringLiteral("PageDown stopped at %1 instead of %2 after cached metadata")
                    .arg(layout->contentY()).arg(destination)));
            QVERIFY(layout->indexGeometry(session->currentIndex()).top() >= destination - 1);
            pageKey(Qt::Key_PageUp);
            QTest::qWait(300);
            QCOMPARE(layout->contentY(), qreal(0));
            pageKey(Qt::Key_Home);
            QTest::qWait(250);
        }
        runtime->shutdown();
    }

    void deferredFacadesFollowEntriesThroughIncrementalInserts_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("grid") << QStringLiteral("grid");
        QTest::newRow("masonry") << QStringLiteral("masonry");
    }

    void deferredFacadesFollowEntriesThroughIncrementalInserts() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("deferred-inserts");
        QVERIFY(session->applyExternalCatalog(plainCatalog(8), 1));
        QObject *panel = createPanel(view, session, "deferredInsertsSession", mode);
        QVERIFY(panel);
        panel->setProperty("width", 1280);
        panel->setProperty("height", 900);
        view.resize(1280, 900);
        // Isolate facade scheduling from filesystem and decoder throughput.
        session->setThumbnailsEnabled(false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        layout->setDensity(60);
        const auto readyVisibleRows = [&]() {
            const QVariantList visible = layout->visibleIndexes();
            if (visible.isEmpty()) return false;
            for (const QVariant &value : visible) {
                const int row = value.toInt();
                const auto rect = layout->indexGeometry(row);
                auto *slot = qobject_cast<BrickItem *>(layout->itemAt(
                    rect.center().x(), rect.center().y()));
                if (!slot || slot->viewIndex() != row
                    || !slot->visualFacadeReady()) return false;
                const auto *image = slot->property("model").value<ImageFile *>();
                if (!image || image->fileName() != session->model()->index(row, 0)
                    .data(ZoinGallery::ExternalCatalogModel::EntryNameRole)
                    .toString()) return false;
            }
            return true;
        };
        QTRY_VERIFY_WITH_TIMEOUT(readyVisibleRows(), 3000);

        const QVariantList finalCatalog = prefixedCatalog("incoming", 144);
        const QVariantMap state{{"currentPath", "/incoming"}, {"metadataDeferred", true}};
        // The cached snapshot and its refresh land before the first swap.
        // Inserting the missing prefix shifts the same entries many times;
        // that must not create a timer-sized delay per obsolete row identity.
        QVERIFY(session->applyExternalCatalog(finalCatalog.mid(64, 64), 2, state));
        QVERIFY(session->applyExternalCatalog(finalCatalog, 3, state));
        session->setCurrentIndex(0);
        layout->setContentY(0);
        QVERIFY2(layout->visibleIndexes().size() >= 30,
                 qPrintable(QString::number(layout->visibleIndexes().size())));
        QElapsedTimer elapsed;
        elapsed.start();
        view.update();
        QTRY_VERIFY_WITH_TIMEOUT(readyVisibleRows(), 750);
        qInfo() << "Deferred facade convergence after prefix inserts ms" << elapsed.elapsed();
        runtime->shutdown();
    }

    void masonryReusesPaintedTilesAfterReturningFromSmallCatalog() {
        QQuickView view;
        // Windows can otherwise place a new view on a different-DPI display.
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("masonry-return"));
        QVERIFY(session);
        const auto apply = [&](const QString &path, int count, qulonglong revision) {
            return session->applyExternalCatalog(prefixedCatalog(path, count), revision,
                {{"currentPath", QStringLiteral("D:/synthetic/") + path},
                 {"metadataDeferred", true}});
        };
        QVERIFY(apply("child", 64, 1));
        auto *panel = createPanel(view, session, QStringLiteral("masonryReturnSession"),
                                  QStringLiteral("masonry"), view.devicePixelRatio());
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("showCursor", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(panel->property("devicePixelRatio").toReal(), view.devicePixelRatio());
        QTRY_VERIFY(layout->visibleIndexes().size() > 6);
        QList<QPointer<QQuickItem>> originalTiles;
        for (const QVariant &visibleIndex : layout->visibleIndexes()) {
            const int index = visibleIndex.toInt();
            auto *tile = layout->itemForIndex(index);
            QVERIFY(tile);
            originalTiles.append(tile);
        }

        QVERIFY(apply("parent", 3, 2));
        QTRY_COMPARE(layout->visibleIndexes().size(), 3);
        QVERIFY(!view.grabWindow().isNull());
        QVERIFY(apply("child", 64, 3));
        QTRY_COMPARE(layout->visibleIndexes().size(), originalTiles.size());
        for (const QVariant &visibleIndex : layout->visibleIndexes()) {
            const int index = visibleIndex.toInt();
            auto *tile = layout->itemForIndex(index);
            QVERIFY(tile);
            QVERIFY2(originalTiles.contains(tile), "A previously painted tile was destroyed or left unused");
            QCOMPARE(tile->property("entryId").toString(), QStringLiteral("child-entry-%1").arg(index));
        }
        const QImage capture = view.grabWindow();
        QVERIFY(!capture.isNull());
        const qreal dpr = view.devicePixelRatio();
        for (const QVariant &visibleIndex : layout->visibleIndexes()) {
            const int index = visibleIndex.toInt();
            auto *tile = layout->itemForIndex(index);
            QVERIFY(tile);
            auto *caption = findVisualItem(tile, QStringLiteral("galleryMasonryLabel-%1").arg(index));
            QVERIFY(caption);
            auto *icon = findVisualItem(tile, QStringLiteral("galleryFallbackIcon-%1").arg(index));
            QVERIFY(icon);
            for (auto *leaf : {caption, icon}) {
                const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
                for (qreal physical : {origin.x() * dpr, origin.y() * dpr}) {
                    QVERIFY2(qAbs(physical - qRound(physical)) < 0.01,
                             qPrintable(QStringLiteral("%1 physical=%2 DPR=%3").arg(leaf->objectName()).arg(physical).arg(dpr)));
                }
                QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin, QPointF(1, 0));
                QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin, QPointF(0, 1));
            }
        }
        const QString capturePath = qEnvironmentVariable("ZOIN_TEST_MASONRY_RETURN_CAPTURE");
        if (!capturePath.isEmpty()) {
            QCOMPARE(dpr, 1.75);
            QVERIFY(capture.save(capturePath));
        }
        runtime->shutdown();
    }

    void fileFolderRoundTripKeepsRowContent_data() {
        smallDirectoryRoundTripReusesViewport_data();
    }

    void fileFolderRoundTripKeepsRowContent() {
        QFETCH(QString, mode);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("file-folder");
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto path = files.filePath("photo.png");
        QImage pixels(160, 120, QImage::Format_RGB32);
        pixels.fill(QColor("#c71e73"));
        QVERIFY(pixels.save(path));
        const QVariantList photo{catalogEntry(0, path)};
        auto folder = catalogEntry(0);
        folder["entryId"] = "folder";
        folder["name"] = "folder";
        folder["isDir"] = true;
        folder["highlightStyle"] = QVariantMap{
            {"icon", "qrc:/ZoinGallery/resources/FolderIcon.svg"}, {"tintIcon", true}};
        QVERIFY(session->applyExternalCatalog(photo, 1));
        auto *panel = createPanel(view, session, "fileFolderSession", mode);
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QQuickItem *host = nullptr;
        QTRY_VERIFY((host = findVisualItem(view.contentItem(), "galleryEntryModeHost-0")));
        QPointer<QQuickItem> content = host->property("item").value<QQuickItem *>();
        QVERIFY(content);
        QPointer<QQuickItem> image;
        QTRY_VERIFY((image = findVisualItem(view.contentItem(), "galleryThumbnailImage-0")));
        QTRY_COMPARE(image->property("status").toInt(), 1);
        for (int revision = 2; revision <= 5; ++revision) {
            const bool directory = revision % 2 == 0;
            QVERIFY(session->applyExternalCatalog(directory ? QVariantList{folder} : photo, revision));
            QCoreApplication::processEvents();
            auto *current = findVisualItem(view.contentItem(), "galleryEntryModeHost-0");
            QVERIFY(current);
            auto *entry = current->property("entry").value<QObject *>();
            QVERIFY(entry);
            QCOMPARE(entry->property("isFolder").toBool(), directory);
            QVERIFY(content);
            QCOMPARE(current->property("item").value<QQuickItem *>(), content.data());
            QVERIFY(image);
            if (directory) {
                QVERIFY(image->property("source").toUrl().isEmpty());
                QVERIFY(image->objectName().isEmpty());
                QVERIFY(!entry->property("thumbnailReady").toBool());
            } else {
                QTRY_COMPARE(findVisualItem(view.contentItem(), "galleryThumbnailImage-0"), image.data());
                QTRY_COMPARE(image->property("status").toInt(), 1);
                QVERIFY(entry->property("thumbnailReady").toBool());
            }
        }
        runtime->shutdown();
    }

    void smallDirectoryRoundTripReusesViewport_data() {
        QTest::addColumn<QString>("mode");
        for (const char *mode : {"details", "columns", "grid", "icons", "masonry"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void smallDirectoryRoundTripReusesViewport() {
        QFETCH(QString, mode);
        QQuickView view;
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("round-trip");
        auto parent = prefixedCatalog("root", 48);
        auto directory = parent[3].toMap();
        directory["isDir"] = true;
        directory["highlightStyle"] = QVariantMap{
            {"icon", "qrc:/ZoinGallery/resources/FolderIcon.svg"}, {"tintIcon", true}};
        parent[3] = directory;
        const auto child = prefixedCatalog("child", 2);
        const auto apply = [&](bool up, int revision) {
            return session->applyExternalCatalog(up ? parent : child, revision,
                {{"currentPath", up ? "C:/" : "C:/Recovery"}, {"metadataDeferred", true}});
        };
        QVERIFY(apply(true, 1));
        auto *panel = createPanel(view, session, "roundTripSession", mode, view.devicePixelRatio());
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(panel->property("devicePixelRatio").toReal(), view.devicePixelRatio());
        QTRY_VERIFY(layout->_delegatePool.liveCount() > 4);
        QPointer<QQuickItem> icon;
        QTRY_VERIFY((icon = findVisualItem(view.contentItem(), "galleryFallbackIcon-3")));
        QTRY_COMPARE(icon->property("status").toInt(), 1);
        const auto iconPixels = [&] {
            const auto pixels = view.grabWindow();
            const auto dpr = view.devicePixelRatio();
            return pixels.copy(QRect((icon->mapToScene({}) * dpr).toPoint(),
                                     (icon->size() * dpr).toSize()));
        };
        const QImage originalPixels = iconPixels();
        QVERIFY(!originalPixels.isNull());
        QSignalSpy iconChanges(icon, SIGNAL(sourceChanged(QUrl)));
        QVERIFY(iconChanges.isValid());
        QList<QPointer<GalleryDelegateItem>> original;
        for (auto *item : layout->_delegatePool.usedItems())
            original.append(item);

        for (int revision = 2; revision <= 6; revision += 2) {
            QVERIFY(apply(false, revision));
            QCOMPARE(layout->count(), 2);
            for (const auto &item : original) {
                QVERIFY2(item, "a small child discarded a reusable parent row");
                if (item->viewIndex() < 0) {
                    QVERIFY(!item->isVisible());
                    QVERIFY(!item->property("model").value<ImageFile *>());
                } else {
                    QVERIFY(item->entryId().startsWith("child-entry-"));
                }
            }
            QVERIFY(apply(true, revision + 1));
            QCOMPARE(layout->count(), parent.size());
            for (const auto &item : original) {
                QVERIFY(item);
                if (item->viewIndex() >= 0)
                    QCOMPARE(item->entryId(), QString("root-entry-%1").arg(item->viewIndex()));
            }
            QCoreApplication::processEvents();
            QVERIFY(icon);
            QCOMPARE(iconChanges.count(), 0);
            QCOMPARE(icon->objectName(), QStringLiteral("galleryFallbackIcon-3"));
            const QPointF origin = icon->mapToScene({});
            const QPointF physical = origin * view.devicePixelRatio();
            QVERIFY(qAbs(physical.x() - qRound(physical.x())) < .01);
            QVERIFY(qAbs(physical.y() - qRound(physical.y())) < .01);
            QCOMPARE(icon->mapToScene({1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(icon->mapToScene({0, 1}) - origin, QPointF(0, 1));
            QCOMPARE(iconPixels(), originalPixels);
        }
        runtime->shutdown();
    }

    void returningToCachedNativeIconsDoesNotShowMarkers() {
        QQuickView view;
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        view.engine()->addImageProvider("native-cache", new CompactIconProvider);
        auto *session = runtime->createExternalSession("cached-native-icons");
        auto parent = prefixedCatalog("parent", 108);
        auto child = prefixedCatalog("child", 265);
        for (auto &value : parent) {
            auto row = value.toMap();
            row["isImage"] = false;
            row["highlightStyle"] = QVariantMap{{"icon", "image://native-cache/file/app?revision=1&version=123"}};
            value = row;
        }
        for (auto &value : child) {
            auto row = value.toMap();
            row["isImage"] = false;
            row["isDir"] = true;
            row["highlightStyle"] = QVariantMap{
                {"icon", "qrc:/ZoinGallery/resources/FolderIcon.svg"}, {"tintIcon", true}};
            value = row;
        }
        int revision = 0;
        const auto apply = [&](bool up) {
            return session->applyExternalCatalog(up ? parent : child, ++revision,
                {{"currentPath", up ? "C:/root" : "C:/root/child"}, {"metadataDeferred", true}});
        };
        QVERIFY(apply(true));
        auto *panel = createPanel(view, session, "nativeIconsSession", "columns", view.devicePixelRatio());
        QVERIFY(panel);
        panel->setProperty("columnCount", 3);
        panel->setProperty("animateLayoutChanges", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_VERIFY(layout->itemForIndex(1));
        auto *first = findVisualItem(layout->itemForIndex(1), "gallerySourceColorIcon-1");
        QVERIFY(first);
        QTRY_COMPARE(first->property("status").toInt(), 1);
        bool checkedSpare = false;
        for (int n = 0; n < 4; ++n) {
            QPointer<QQuickItem> slot = layout->itemForIndex(1);
            QPointer<QQuickItem> raster = findVisualItem(slot, "gallerySourceColorIcon-1");
            QVERIFY(raster);
            const auto url = raster->property("source").toUrl();
            session->setPanelViewportCursorEntryId("parent-entry-0");
            QVERIFY(apply(false));
            // Let deferred component changes run while parent slots are spare.
            QTest::qWait(25);
            if (slot && slot->property("viewIndex").toInt() == -1) {
                checkedSpare = true;
                if (slot->isVisible() && !slot->property("sceneVisible").toBool())
                    QVERIFY(slot->property("iconPixelAlignmentActive").toBool());
                QVERIFY2(!findVisualItem(slot, "galleryFallbackMarker--1"),
                         "a hidden slot must not replace its icon with an empty marker");
                QVERIFY(raster);
                QCOMPARE(raster->property("source").toUrl(), url);
                QCOMPARE(raster->property("status").toInt(), 1);
            }
            session->setPanelViewportCursorEntryId("child-entry-0");
            QVERIFY(apply(true));
            auto *cached = findVisualItem(layout->itemForIndex(1), "gallerySourceColorIcon-1");
            QVERIFY2(cached, "cached icon was deferred after returning to the parent");
            const auto frame = view.grabWindow();
            QVERIFY(!frame.isNull());
            const auto dpr = view.devicePixelRatio();
            const auto visible = layout->visibleIndexes();
            QVERIFY(!visible.isEmpty());
            for (const auto &index : visible) {
                const int i = index.toInt();
                const auto name = QString("gallerySourceColorIcon-%1").arg(i);
                auto *icon = findVisualItem(layout->itemForIndex(i), name);
                QVERIFY2(icon && visibleInScene(icon), qPrintable(name));
                QCOMPARE(icon->property("status").toInt(), 1);
                const auto origin = icon->mapToScene(QPointF());
                const auto p = origin * dpr;
                QVERIFY2(qAbs(p.x() - qRound(p.x())) < .001 && qAbs(p.y() - qRound(p.y())) < .001,
                         qPrintable(QString("%1 at %2,%3 physical px").arg(name).arg(p.x()).arg(p.y())));
                QCOMPARE(icon->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
                QCOMPARE(icon->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
                const auto center = (icon->mapToScene(icon->boundingRect().center()) * dpr).toPoint();
                if (frame.rect().contains(center))
                    QCOMPARE(frame.pixelColor(center), QColor(Qt::white));
            }
        }
        QVERIFY(checkedSpare);
        runtime->shutdown();
    }

    void repeatedFullViewportsReuseMatchingRows_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("details") << QStringLiteral("details");
        QTest::newRow("masonry") << QStringLiteral("masonry");
    }

    void repeatedFullViewportsReuseMatchingRows() {
        QFETCH(QString, mode);
        QQuickView view;
        view.setPosition(view.screen()->availableGeometry().topLeft() + QPoint(40, 40));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("full-viewport");
        auto parent = prefixedCatalog("parent", 108);
        const auto child = prefixedCatalog("child", 265);
        int revision = 0;
        const auto apply = [&](bool up) {
            return session->applyExternalCatalog(up ? parent : child, ++revision,
                {{"currentPath", up ? "C:/root" : "C:/root/child"}, {"metadataDeferred", true}});
        };
        QVERIFY(apply(true));
        auto *panel = createPanel(view, session, "fullViewportSession", mode, view.devicePixelRatio());
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(panel->property("devicePixelRatio").toReal(), view.devicePixelRatio());
        QTRY_VERIFY(layout->itemForIndex(1));
        for (int i = 0; i < 5; ++i) {
            session->setPanelViewportCursorEntryId("parent-entry-0");
            QVERIFY(apply(false));
            session->setPanelViewportCursorEntryId("child-entry-0");
            QVERIFY(apply(true));
        }
        QPointer<BrickItem> saved = qobject_cast<BrickItem *>(layout->itemForIndex(1));
        QVERIFY(saved);
        QCOMPARE(saved->entryId(), QStringLiteral("parent-entry-1"));
        QVERIFY(apply(false));
        QVERIFY(saved && !visibleInScene(saved));
        QCOMPARE(saved->viewIndex(), -1);
        QVERIFY(!saved->property("model").value<ImageFile *>());
        QVERIFY(layout->_delegatePool.transientFreeCount() <= MasonryLayout::ResetSpareLimit);

        // A new first row cannot steal the spare for a later matching entry.
        // Even a reused ID must display the latest values on the first frame.
        auto first = parent[0].toMap();
        first["entryId"] = "replacement";
        parent[0] = first;
        auto changed = parent[1].toMap();
        changed["name"] = "renamed.txt";
        parent[1] = changed;
        QVERIFY(apply(true));
        QVERIFY(saved && visibleInScene(saved));
        QCOMPARE(layout->itemForIndex(1), saved.data());
        QCOMPARE(saved->property("effectiveDisplayName").toString(), QStringLiteral("renamed.txt"));
        QCOMPARE(layout->itemForIndex(0)->property("entryId").toString(), QStringLiteral("replacement"));
        QVERIFY(layout->_delegatePool.transientFreeCount() <= MasonryLayout::ResetSpareLimit);
        runtime->shutdown();
    }

    void masonryRoundTripKeepsPhotoSlotsBounded() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("photo-slots");
        QVariantList parent, photos;
        QTemporaryDir files;
        QVERIFY(files.isValid());
        QImage pixels(90, 120, QImage::Format_RGB32);
        pixels.fill(Qt::magenta);
        for (int i = 0; i < 12; ++i) {
            auto folder = catalogEntry(i);
            folder["entryId"] = QString("folder-%1").arg(i);
            folder["isDir"] = true;
            parent << folder;
            if (i < 7) {
                const auto path = files.filePath(QString("photo-%1.png").arg(i));
                QVERIFY(pixels.save(path));
                photos << catalogEntry(i, path);
            }
        }
        const auto apply = [&](bool child, int revision) {
            return session->applyExternalCatalog(child ? photos : parent, revision,
                {{"currentPath", child ? "C:/tmp" : "C:/"}, {"metadataDeferred", true}});
        };
        QVERIFY(apply(false, 1));
        auto *panel = createPanel(view, session, "photoSlotsSession", "masonry");
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_COMPARE(layout->_delegatePool.liveCount(), parent.size());
        QPointer<BrickItem> folder = qobject_cast<BrickItem *>(layout->itemForIndex(0));
        QVERIFY(folder);
        QPointer<QQuickItem> photo;
        const auto slotsInUse = [&] {
            return layout->_delegatePool.liveCount() + layout->_delegatePool.transientFreeCount();
        };
        for (int revision = 2; revision <= 12; revision += 2) {
            // The software backend can replace the initial native branch on
            // first display. Parking must preserve the current parent.
            QVERIFY(folder);
            const QPointer<QQuickItem> branch = folder->parentItem();
            QVERIFY(branch);
            QVERIFY(apply(true, revision));
            QTRY_COMPARE(layout->_delegatePool.liveCount(), photos.size());
            if (revision == 2) {
                photo = layout->itemForIndex(0);
                QVERIFY(slotsInUse() < parent.size() + photos.size());
            }
            QVERIFY(photo && folder && photo != folder.data());
            QCOMPARE(layout->itemForIndex(0), photo.data());
            QCOMPARE(folder->viewIndex(), -1);
            QVERIFY(!folder->isVisible());
            QVERIFY(!folder->property("model").value<ImageFile *>());
            QCOMPARE(folder->parentItem(), branch.data());
            QVERIFY(apply(false, revision + 1));
            QTRY_COMPARE(layout->itemForIndex(0), folder.data());
            QCOMPARE(folder->entryId(), QStringLiteral("folder-0"));
            QVERIFY(photo && !photo->isVisible());
            QVERIFY(slotsInUse() <= parent.size() + photos.size());
        }
        runtime->shutdown();
    }

    void masonryCatalogResetRetainsSlotsAndBoundsMaterialization() {
        QQuickView view;
        ZoinGallery::RuntimeOptions runtimeOptions;
        runtimeOptions.persistentCache = false;
        runtimeOptions.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), runtimeOptions);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("masonry-reset-budget"));
        QVERIFY(session);

        const QVariantList warmCatalog = prefixedCatalog(
            QStringLiteral("warm"), 32);
        const QVariantList smallCatalog = prefixedCatalog(
            QStringLiteral("small"), 14);
        const QVariantList largeCatalog = prefixedCatalog(
            QStringLiteral("large"), 447);
        const auto applyCatalog = [&](const QVariantList &catalog,
                                      qulonglong revision,
                                      const QString &path) {
            return session->applyExternalCatalog(
                catalog, revision,
                {{QStringLiteral("currentPath"), path},
                 {QStringLiteral("metadataDeferred"), true}});
        };
        QVERIFY(applyCatalog(warmCatalog, 1,
                             QStringLiteral("D:/synthetic/warm")));

        QObject *panel = createPanel(
            view, session, QStringLiteral("masonryResetBudgetSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(layout && model);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 32, 3000);

        QQuickItem *firstSurface = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT(
            (firstSurface = panel->findChild<QQuickItem *>(
                QStringLiteral("gallerySelectionSurface-0"))), 3000);
        QPointer<BrickItem> firstSlot = qobject_cast<BrickItem *>(
            firstSurface->parentItem());
        QVERIFY(firstSlot);
        QPointer<ImageFile> warmImage = firstSlot->property("model")
                                            .value<ImageFile *>();
        QVERIFY(warmImage);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        // Compile the first scene before timing a replacement of that scene.
        // Otherwise native runs include the initial shader/pipeline setup.
        QVERIFY(!view.grabWindow().isNull());

        bool resetObserved = false;
        bool oldImageAliveDuringReset = false;
        connect(model, &QAbstractItemModel::modelReset, this, [&]() {
            resetObserved = true;
            oldImageAliveDuringReset = !warmImage.isNull();
        });

        QSignalSpy replacementFrameSpy(&view, &QQuickWindow::frameSwapped);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(applyCatalog(largeCatalog, 2,
                             QStringLiteral("D:/synthetic/large")));
        const qint64 firstResetNs = timer.nsecsElapsed();
        QVERIFY2(firstResetNs < 20'000'000,
                 qPrintable(QStringLiteral(
                     "synchronous first Masonry reset took %1 ms")
                     .arg(firstResetNs / 1'000'000.0, 0, 'f', 3)));
        QVERIFY(resetObserved);
        QVERIFY(oldImageAliveDuringReset);
        QVERIFY(warmImage);
        QCOMPARE(layout->count(), 447);

        // Snapshot rows are installed synchronously inside modelReset so the
        // threaded renderer can consume them at the nearest sync cutoff. The
        // slot is already current and actionable when the catalog call
        // returns, while its heavyweight QObject facade is still absent.
        QVERIFY(firstSlot->isVisible());
        QCOMPARE(firstSlot->visualRow()
                     .value(QStringLiteral("entryId")).toString(),
                 QStringLiteral("large-entry-0"));
        QCOMPARE(firstSlot->property("entryId").toString(),
                 QStringLiteral("large-entry-0"));
        QVERIFY(!firstSlot->property("model").value<ImageFile *>());
        const QRectF firstGeometry = layout->indexGeometry(0);
        QVERIFY(firstGeometry.isValid());
        QCOMPARE(layout->itemAt(firstGeometry.center().x(),
                                firstGeometry.center().y()),
                 static_cast<QQuickItem *>(firstSlot.data()));

        // The synchronous facade is actionable before any render callback,
        // while the stale/heavy QObject pointer is guaranteed absent.
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        QVERIFY(panelItem);
        panelItem->forceActiveFocus();
        view.requestActivate();
        QSignalSpy selectionSpy(
            panel, SIGNAL(selectionRequested(QString,QVariant)));
        QSignalSpy openSpy(
            panel, SIGNAL(openRequested(QString,int,bool,bool)));
        QVERIFY(selectionSpy.isValid());
        QVERIFY(openSpy.isValid());
        QVERIFY(QMetaObject::invokeMethod(
            panel, "handlePointerPress", Qt::DirectConnection,
            Q_ARG(QVariant, QVariant(0)),
            Q_ARG(QVariant, QVariant::fromValue(int(Qt::RightButton))),
            Q_ARG(QVariant, QVariant::fromValue(int(Qt::NoModifier)))));
        QCOMPARE(selectionSpy.size(), 1);
        QCOMPARE(selectionSpy.constFirst().at(0).toString(),
                 QStringLiteral("toggle"));
        QCOMPARE(selectionSpy.constFirst().at(1).toList(),
                 QVariantList{QStringLiteral("large-entry-0")});
        QVERIFY(!firstSlot->property("model").value<ImageFile *>());
        QKeyEvent enterPress(QEvent::KeyPress, Qt::Key_Return,
                             Qt::NoModifier);
        QCoreApplication::sendEvent(&view, &enterPress);
        QVERIFY(enterPress.isAccepted());
        QCOMPARE(openSpy.size(), 1);
        QCOMPARE(openSpy.constFirst().at(0).toString(),
                 QStringLiteral("large-entry-0"));
        QCOMPARE(openSpy.constFirst().at(1).toInt(), 0);
        QCOMPARE(openSpy.constFirst().at(2).toBool(), true);

        QElapsedTimer firstFrameTimer;
        firstFrameTimer.start();
        view.update();
        // Return from the swap signal before the queued facade-materializer
        // can run. This is the exact catalog frame presented to the user.
        QVERIFY(replacementFrameSpy.wait(3000));
        const qint64 stagedVisualNs = firstFrameTimer.nsecsElapsed();
        QVERIFY2(stagedVisualNs < 33'000'000,
                 qPrintable(QStringLiteral(
                     "snapshot-to-painted catalog frame took %1 ms")
                     .arg(stagedVisualNs / 1'000'000.0, 0, 'f', 3)));
        // Do not include the pointer/action assertions above in a frame
        // budget: they are test-harness work deliberately performed between
        // applyExternalCatalog() and view.update(). The synchronous reset and
        // snapshot-to-swap clocks isolate the two production boundaries;
        // the live navigation benchmark covers their end-to-end composition.

        QQuickItem *newFirstSurface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(newFirstSurface);
        QCOMPARE(newFirstSurface->parentItem(),
                 static_cast<QQuickItem *>(firstSlot.data()));
        QVERIFY(firstSlot->isVisible());

        // Every row which can contribute to the first frame is complete and
        // current without constructing or binding an ImageFile QObject.
        const QVariantList firstFrameRows = layout->visibleIndexes();
        QVERIFY(!firstFrameRows.isEmpty());
        for (const QVariant &rowValue : firstFrameRows) {
            const int row = rowValue.toInt();
            QQuickItem *surface = panel->findChild<QQuickItem *>(
                QStringLiteral("gallerySelectionSurface-%1").arg(row));
            QVERIFY2(surface,
                     qPrintable(QStringLiteral(
                         "first frame has no delegate for visible row %1")
                         .arg(row)));
            auto *slot = qobject_cast<BrickItem *>(surface->parentItem());
            QVERIFY(slot);
            const QVariantMap visual = slot->visualRow();
            const bool image = row % 4 == 0;
            const QString extension = image
                ? QStringLiteral("png") : QStringLiteral("txt");
            const QString expectedName = QStringLiteral("large-%1.%2")
                                             .arg(row).arg(extension);
            QVERIFY(visual.value(QStringLiteral("valid")).toBool());
            QCOMPARE(visual.value(QStringLiteral("entryId")).toString(),
                     QStringLiteral("large-entry-%1").arg(row));
            QCOMPARE(slot->property("entryId").toString(),
                     QStringLiteral("large-entry-%1").arg(row));
            QCOMPARE(visual.value(QStringLiteral("sourceIndex")).toInt(),
                     row);
            QCOMPARE(visual.value(QStringLiteral("text")).toString(),
                     expectedName);
            QCOMPARE(visual.value(QStringLiteral("isFolder")).toBool(),
                     false);
            QCOMPARE(visual.value(QStringLiteral("isImage")).toBool(),
                     image);
            QCOMPARE(visual.value(QStringLiteral("isSelected")).toBool(),
                     false);
            QVERIFY(!visual.value(QStringLiteral("iconPath"))
                         .toString().isEmpty());
            const QVariantMap fields = visual.value(
                QStringLiteral("displayFields")).toMap();
            QCOMPARE(fields.value(QStringLiteral("displayBaseName"))
                         .toString(),
                     QStringLiteral("large-%1").arg(row));
            QCOMPARE(fields.value(QStringLiteral("displayExtension"))
                         .toString(), extension);
            QObject *label = panel->findChild<QObject *>(
                QStringLiteral("galleryMasonryLabel-%1").arg(row));
            QVERIFY(label);
            QCOMPARE(label->property("text").toString(), expectedName);
        }

        // Start another synchronous snapshot generation, then exercise both
        // a metadata notification and a viewport replacement before its
        // frame callback. Ordinary updateProperties() must keep every newly
        // active row snapshot-only and append it to the bounded deferred
        // queue rather than eagerly materializing the complete new window.
        QSignalSpy pendingUpdateFrameSpy(
            &view, &QQuickWindow::frameSwapped);
        QVERIFY(applyCatalog(largeCatalog, 3,
                             QStringLiteral("D:/synthetic/large-pending")));
        QQuickItem *pendingFirstSurface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(pendingFirstSurface);
        firstSlot = qobject_cast<BrickItem *>(
            pendingFirstSurface->parentItem());
        QVERIFY(firstSlot);
        QVERIFY(!firstSlot->property("model").value<ImageFile *>());
        const auto facadeChildCount = [&]() {
            return model->findChildren<ImageFile *>(
                QString(), Qt::FindDirectChildrenOnly).size();
        };
        const int facadesBeforePendingUpdates = facadeChildCount();
        const QVariantMap pendingMetadata{
            {QStringLiteral("entryId"), QStringLiteral("large-entry-0")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("size"), qint64(4096)},
            {QStringLiteral("sizeText"), QStringLiteral("4 KB")},
        };
        QVERIFY(session->applyExternalMetadata(
            {pendingMetadata}, 3, 0, false));
        QCOMPARE(facadeChildCount(), facadesBeforePendingUpdates);
        QCOMPARE(firstSlot->visualRow()
                     .value(QStringLiteral("displayFields")).toMap()
                     .value(QStringLiteral("sizeText")).toString(),
                 QStringLiteral("4 KB"));

        const qreal pendingScrollTarget = qMin<qreal>(
            qMax<qreal>(0, layout->contentHeight() - layout->height()),
            layout->height() * 2);
        QVERIFY(pendingScrollTarget > 0);
        layout->setContentY(pendingScrollTarget);
        QCOMPARE(facadeChildCount(), facadesBeforePendingUpdates);
        int scrolledRow = -1;
        for (const QVariant &rowValue : layout->visibleIndexes()) {
            if (!firstFrameRows.contains(rowValue)) {
                scrolledRow = rowValue.toInt();
                break;
            }
        }
        QVERIFY(scrolledRow >= 0);
        QQuickItem *scrolledSurface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-%1").arg(scrolledRow));
        QVERIFY(scrolledSurface);
        QPointer<BrickItem> scrolledSlot = qobject_cast<BrickItem *>(
            scrolledSurface->parentItem());
        QVERIFY(scrolledSlot);
        QVERIFY(!scrolledSlot->property("model").value<ImageFile *>());
        QCOMPARE(scrolledSlot->visualRow()
                     .value(QStringLiteral("entryId")).toString(),
                 QStringLiteral("large-entry-%1").arg(scrolledRow));
        session->setCurrentIndex(scrolledRow);

        // Materialization is queued behind the swap. Once allowed to run it
        // may bind only the same entry identity represented by the snapshot,
        // including a row which became active during the pending scroll.
        view.update();
        QVERIFY(pendingUpdateFrameSpy.wait(3000));
        QTRY_VERIFY_WITH_TIMEOUT(
            (scrolledSurface = panel->findChild<QQuickItem *>(
                 QStringLiteral("gallerySelectionSurface-%1")
                     .arg(scrolledRow)))
            && (scrolledSlot = qobject_cast<BrickItem *>(
                    scrolledSurface->parentItem()))
            && scrolledSlot->property("viewIndex").toInt() == scrolledRow
            && scrolledSlot->visualFacadeReady(), 1500);
        QCOMPARE(scrolledSlot->property("model").value<ImageFile *>()->fileName(),
                 QStringLiteral("large-%1.%2").arg(scrolledRow).arg(
                     scrolledRow % 4 == 0 ? QStringLiteral("png")
                                          : QStringLiteral("txt")));
        session->setCurrentIndex(0);
        layout->setContentY(0);
        QQuickItem *returnedFirstSurface = nullptr;
        // Pool reuse can make QObject::findChild observe the old objectName
        // binding for one event turn. Re-resolve the current row while the
        // view settles instead of retaining that unrelated scrolled slot.
        QTRY_VERIFY_WITH_TIMEOUT(
            (returnedFirstSurface = panel->findChild<QQuickItem *>(
                 QStringLiteral("gallerySelectionSurface-0")))
            && (firstSlot = qobject_cast<BrickItem *>(
                    returnedFirstSurface->parentItem()))
            && firstSlot->property("viewIndex").toInt() == 0
            && firstSlot->visualRow().value(
                   QStringLiteral("entryId")).toString()
                   == QStringLiteral("large-entry-0")
            && firstSlot->visualFacadeReady()
            && firstSlot->property("model").value<ImageFile *>()
            && firstSlot->property("model").value<ImageFile *>()->fileName()
                   == QStringLiteral("large-0.png"), 1000);
        ImageFile *largeImage = firstSlot->property("model")
                                    .value<ImageFile *>();
        QVERIFY(largeImage);
        QVERIFY(largeImage != warmImage.data());
        QCOMPARE(largeImage->fileName(), QStringLiteral("large-0.png"));
        qInfo() << "Masonry staged catalog sync ms"
                << firstResetNs / 1'000'000.0
                << "snapshot-to-painted-frame ms"
                << stagedVisualNs / 1'000'000.0;

        // Removed row objects remain valid only long enough for the direct
        // old->new delegate hand-off, then are reclaimed by DeferredDelete.
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QTRY_VERIFY_WITH_TIMEOUT(warmImage.isNull(), 3000);

        // Replace the catalog twice without yielding to the first reset's
        // polish/materialization callbacks. Generation and entry-ID guards
        // must prevent the intermediate small catalog from ever reaching the
        // latest painted slot or its delayed QObject facade.
        QSignalSpy rapidReplacementFrameSpy(
            &view, &QQuickWindow::frameSwapped);
        QVERIFY(applyCatalog(smallCatalog, 4,
                             QStringLiteral("D:/synthetic/small")));
        QVERIFY(applyCatalog(largeCatalog, 5,
                             QStringLiteral("D:/synthetic/large")));
        view.update();
        QVERIFY(rapidReplacementFrameSpy.wait(3000));
        QQuickItem *latestFirstSurface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(latestFirstSurface);
        firstSlot = qobject_cast<BrickItem *>(
            latestFirstSurface->parentItem());
        QVERIFY(firstSlot);
        QCOMPARE(firstSlot->visualRow()
                     .value(QStringLiteral("entryId")).toString(),
                 QStringLiteral("large-entry-0"));
        QCOMPARE(firstSlot->visualRow()
                     .value(QStringLiteral("text")).toString(),
                 QStringLiteral("large-0.png"));
        // The post-swap batch may already have run before QSignalSpy::wait()
        // returns. If so, it must belong to the latest generation, never the
        // intermediate small catalog.
        if (ImageFile *facade = firstSlot->property("model")
                                    .value<ImageFile *>()) {
            QCOMPARE(facade->fileName(), QStringLiteral("large-0.png"));
        }
        QTRY_VERIFY_WITH_TIMEOUT(firstSlot->visualFacadeReady(), 1000);
        QCOMPARE(firstSlot->property("model").value<ImageFile *>()->fileName(),
                 QStringLiteral("large-0.png"));

        const auto materializedCount = [&]() {
            return model->findChildren<ImageFile *>(
                QString(), Qt::FindDirectChildrenOnly).size();
        };
        QVERIFY2(materializedCount() <= 64,
                 qPrintable(QStringLiteral("materialized after 447 reset=%1")
                                .arg(materializedCount())));

        QList<qint64> resetDurationsNs{firstResetNs};
        qulonglong revision = 6;
        for (int iteration = 0; iteration < 8; ++iteration) {
            const bool useSmall = iteration % 2 == 0;
            timer.restart();
            QVERIFY(applyCatalog(
                useSmall ? smallCatalog : largeCatalog, revision++,
                useSmall ? QStringLiteral("D:/synthetic/small")
                         : QStringLiteral("D:/synthetic/large")));
            const qint64 elapsedNs = timer.nsecsElapsed();
            resetDurationsNs.append(elapsedNs);
            QCOMPARE(layout->count(), useSmall ? 14 : 447);
            QVERIFY2(elapsedNs < 33'000'000,
                     qPrintable(QStringLiteral(
                         "Masonry reset %1 rows took %2 ms")
                         .arg(useSmall ? 14 : 447)
                         .arg(elapsedNs / 1'000'000.0, 0, 'f', 3)));

            QCoreApplication::sendPostedEvents(
                nullptr, QEvent::DeferredDelete);
            QCoreApplication::processEvents();
            QVERIFY2(materializedCount() <= 64,
                     qPrintable(QStringLiteral(
                         "Masonry reset retained %1 ImageFile objects")
                         .arg(materializedCount())));
        }

        // A same-identity refresh keeps the visible ImageFile QObject. Its
        // notifying properties still have to update because assigning the
        // same pointer back to the QML delegate does not invalidate bindings.
        QQuickItem *stableFirstSurface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(stableFirstSurface);
        firstSlot = qobject_cast<BrickItem *>(
            stableFirstSurface->parentItem());
        QVERIFY(firstSlot);
        QTRY_VERIFY_WITH_TIMEOUT(firstSlot->visualFacadeReady(), 1000);
        QVariantList renamedLargeCatalog = largeCatalog;
        QVariantMap renamedFirst = renamedLargeCatalog.first().toMap();
        renamedFirst[QStringLiteral("name")] =
            QStringLiteral("large-renamed.png");
        renamedFirst[QStringLiteral("localPath")] =
            QStringLiteral("D:/synthetic/large/large-renamed.png");
        renamedLargeCatalog[0] = renamedFirst;
        QPointer<ImageFile> stableImage = firstSlot->property("model")
                                              .value<ImageFile *>();
        QVERIFY(stableImage);
        QSignalSpy textChangedSpy(stableImage, &ImageFile::textChanged);
        timer.restart();
        QVERIFY(applyCatalog(renamedLargeCatalog, revision++,
                             QStringLiteral("D:/synthetic/large")));
        const qint64 stableResetNs = timer.nsecsElapsed();
        resetDurationsNs.append(stableResetNs);
        QVERIFY2(stableResetNs < 33'000'000,
                 qPrintable(QStringLiteral(
                     "same-ID Masonry reset took %1 ms")
                     .arg(stableResetNs / 1'000'000.0, 0, 'f', 3)));
        QCOMPARE(firstSlot->property("model").value<ImageFile *>(),
                 stableImage.data());
        QCOMPARE(stableImage->fileName(), QStringLiteral("large-renamed.png"));
        QVERIFY(textChangedSpy.count() > 0);

        // A DecodeManager batch publishes one broad known-size range and pays
        // for only one full Masonry rewrap. Row 0 and row 4 deliberately
        // receive opposite aspect ratios for the reset-geometry check below.
        auto *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QList<ImageInfo> metadataBatch;
        for (int row = 0; row < renamedLargeCatalog.size(); ++row) {
            const QVariantMap entry = renamedLargeCatalog.at(row).toMap();
            if (!entry.value(QStringLiteral("isImage")).toBool()) {
                continue;
            }
            ImageInfo info;
            info.path = QFileInfo(entry.value(
                QStringLiteral("localPath")).toString()).absoluteFilePath();
            // Decoder metadata can know the effective size before a deferred
            // semantic metadata chunk updates Entry::size. Snapshot-owned
            // Details fields must match ImageFile defaults in that interval.
            info.fileSize = row == 0 ? 12'345 : -1;
            info.sourceVersionToken = 0;
            info.imageSize = row == 0
                ? QSize(600, 100)
                : (row == 4 ? QSize(100, 600)
                            : QSize(320 + row % 5 * 20, 180));
            info.orientation = ExifOrientation::Horizontal;
            info.requestNamespace = session->sessionId();
            metadataBatch.append(std::move(info));
        }
        QVERIFY(!metadataBatch.isEmpty());
        metadataBatch.last().isLast = true;
        int knownSizeNotifications = 0;
        connect(model, &QAbstractItemModel::dataChanged, this,
                [&](const QModelIndex &, const QModelIndex &,
                    const QList<int> &roles) {
                    if (roles.contains(
                            ZoinGallery::ExternalCatalogModel::
                                KnownImageSizeRole)) {
                        ++knownSizeNotifications;
                    }
                });
        QSignalSpy layoutBandsSpy(layout, &MasonryLayout::layoutBandsChanged);
        timer.restart();
        decodeManager->imagesInfoReady(metadataBatch);
        const qint64 metadataBatchNs = timer.nsecsElapsed();
        QCOMPARE(knownSizeNotifications, 1);
        QVERIFY2(metadataBatchNs < 33'000'000,
                 qPrintable(QStringLiteral(
                     "447-row metadata batch dispatch took %1 ms")
                     .arg(metadataBatchNs / 1'000'000.0, 0, 'f', 3)));
        QTRY_COMPARE_WITH_TIMEOUT(layoutBandsSpy.count(), 1, 1000);
        const QVariantMap metadataVisual = model->index(0, 0).data(
            ZoinGallery::ExternalCatalogModel::VisualSnapshotRole).toMap();
        const QString snapshotSize = metadataVisual.value(
            QStringLiteral("displayFields")).toMap().value(
                QStringLiteral("sizeText")).toString();
        QCOMPARE(snapshotSize, QStringLiteral("12.06 KB"));
        QCOMPARE(stableImage->displayFields().value(
                     QStringLiteral("sizeText")).toString(),
                 snapshotSize);

        // Reordering known, unequal aspect ratios retains the painted item.
        // Its geometry must equal the new hit-test geometry immediately; a
        // model reset is not a 500 ms cross-catalog layout animation.
        const QRectF geometryBeforeReorder = firstSlot->geometry();
        const QVariant identityBeforeReorder = firstSlot->visualRow().value("entryId");
        QVariantList reorderedCatalog = renamedLargeCatalog;
        reorderedCatalog.swapItemsAt(0, 4);
        timer.restart();
        QVERIFY(applyCatalog(reorderedCatalog, revision++,
                             QStringLiteral("D:/synthetic/large")));
        const qint64 reorderedResetNs = timer.nsecsElapsed();
        resetDurationsNs.append(reorderedResetNs);
        QVERIFY2(reorderedResetNs < 33'000'000,
                 qPrintable(QStringLiteral(
                     "known-size reordered reset took %1 ms")
                     .arg(reorderedResetNs / 1'000'000.0, 0, 'f', 3)));
        const QRectF expectedResetGeometry = ZoinGallery::PixelGrid::snapDeviceRect(
            layout->indexGeometry(4), layout->devicePixelRatio());
        QCOMPARE(firstSlot->visualRow().value("entryId"), identityBeforeReorder);
        QVERIFY(geometryBeforeReorder != expectedResetGeometry);
        QCOMPARE(firstSlot->geometry(), expectedResetGeometry);

        // Quick-search highlighting is applied only to current materialized
        // facades. Matching and repeated cursor changes must not construct the
        // remaining hundreds of ImageFile QObjects.
        const int materializedBeforeSearch = materializedCount();
        layout->quickSearch()->setMask(QStringLiteral("large"));
        for (int index = 1; index < 120; ++index) {
            layout->setCurrentIndex(index);
        }
        QCOMPARE(materializedCount(), materializedBeforeSearch);
        layout->quickSearch()->setMask(QString());

        qint64 worstResetNs = 0;
        for (const qint64 duration : std::as_const(resetDurationsNs)) {
            worstResetNs = qMax(worstResetNs, duration);
        }
        qInfo() << "Masonry alternating reset worst ms"
                << worstResetNs / 1'000'000.0
                << "metadata batch ms" << metadataBatchNs / 1'000'000.0
                << "materialized" << materializedCount();

        QPointer<ImageFile> shutdownOrphan = firstSlot->property("model")
                                                 .value<ImageFile *>();
        QVERIFY(shutdownOrphan);
        model->resetExternalSource();
        QCOMPARE(model->rowCount(), 0);
        QVERIFY(shutdownOrphan);
        model->shutdown();
        QVERIFY(shutdownOrphan.isNull());
        runtime->shutdown();
    }

    void reorderKeepsCursorViewportOffset_data() {
        QTest::addColumn<QString>("presentation");
        QTest::addColumn<bool>("delta");
        for (const char *mode : {"details", "icons", "grid", "masonry", "columns"}) {
            QTest::newRow(mode) << QString::fromLatin1(mode) << false;
            QTest::newRow(qPrintable(QString::fromLatin1(mode)+"-delta")) << QString::fromLatin1(mode) << true;
        }
    }

    void reorderKeepsCursorViewportOffset() {
        QFETCH(QString, presentation);
        QFETCH(bool, delta);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("reorder-anchor"));
        auto catalog = prefixedCatalog(QStringLiteral("anchor"), 200);
        QVariantMap catalogOptions{{"currentPath", "D:/synthetic/anchor"},
                                   {"catalogRowsDeferred", delta}, {"totalCount", 200}};
        QVERIFY(session->applyExternalCatalog(catalog, 1, catalogOptions));
        QVERIFY(session->applyExternalState(QStringLiteral("anchor-entry-80"), 80, {}, 1));
        auto *panel = createPanel(view, session, QStringLiteral("anchorSession"), presentation);
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", 1.75);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE(layout->count(), 200);
        QTRY_COMPARE(layout->currentIndex(), 80);
        QTest::qWait(150);
        const bool horizontal = presentation == QStringLiteral("columns");
        const auto position = [layout, horizontal](int index) {
            const auto rect = layout->indexGeometry(index);
            return (horizontal ? rect.x() : rect.y()) - layout->contentY();
        };
        const auto rect = layout->indexGeometry(80);
        layout->setContentY((horizontal ? rect.x() : rect.y()) - 80);
        QTest::qWait(100);
        const qreal offset = position(80);
        QPersistentModelIndex persistent(session->model()->index(80, 0));
        QSignalSpy layoutChanges(session->model(), &QAbstractItemModel::layoutChanged);
        QSignalSpy rowMoves(session->model(), &QAbstractItemModel::rowsMoved);
        std::reverse(catalog.begin(), catalog.end());
        if (delta) {
            QVariantList ranges;
            for (int index=0; index<200; ++index) {
                auto entry = catalog[index].toMap();
                entry["index"] = index;
                catalog[index] = entry;
                ranges.append(QVariantMap{{"oldIndex", 199-index}, {"index", index}, {"count", 1}});
            }
            catalogOptions["catalogDelta"] = QVariantMap{{"baseCatalogRevision", 1},
                {"oldTotalCount", 200}, {"ranges", ranges}};
        }
        QVERIFY(QMetaObject::invokeMethod(panel, "beginPresentationStateUpdate",
                                          Q_ARG(QVariant, false)));
        QVERIFY(session->applyExternalCatalog(catalog, 2, catalogOptions));
        QVERIFY(session->applyExternalState(QStringLiteral("anchor-entry-80"), 119, {}, 2));
        QVERIFY(QMetaObject::invokeMethod(panel, "endPresentationStateUpdate",
                                          Q_ARG(QVariant, false)));
        qInfo() << "[FIX:sort-anchor] immediate" << layout->currentIndex() << position(119);
        QVERIFY(qAbs(position(119)-offset) < 0.6);
        QCOMPARE(persistent.row(), 119);
        QCOMPARE(layoutChanges.count(), 1);
        QCOMPARE(rowMoves.count(), 0);
        QTRY_COMPARE(layout->currentIndex(), 119);
        QTest::qWait(200);
        qInfo() << "[FIX:sort-anchor]" << presentation << offset << position(119);
        QVERIFY(qAbs(position(119)-offset) < 0.6);
        runtime->shutdown();
    }

    void sparsePageReplacementRebindsVisibleFacadeBeforeReset_data() {
        QTest::addColumn<QString>("presentation");
        QTest::newRow("details") << QStringLiteral("details");
        QTest::newRow("icons") << QStringLiteral("icons");
        QTest::newRow("masonry") << QStringLiteral("masonry");
    }

    void sparsePageReplacementRebindsVisibleFacadeBeforeReset() {
        QFETCH(QString, presentation);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("sparse-page-facade-lifetime"));
        QVERIFY(session);

        constexpr int logicalCount = 29'291;
        const QVariantList firstPage = prefixedCatalog(
            QStringLiteral("sparse-a"), 128);
        const QVariantList preview = firstPage.mid(0, 64);
        const QVariantMap sparseOptions{
            {QStringLiteral("currentPath"),
             QStringLiteral("D:/synthetic/sparse-a")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), logicalCount},
            {QStringLiteral("cursorIndex"), 0},
            {QStringLiteral("cursorEntryId"),
             QStringLiteral("sparse-a-entry-0")},
        };
        QVERIFY(session->applyExternalCatalog(preview, 1, sparseOptions));

        QObject *panel = createPanel(
            view, session, QStringLiteral("sparseFacadeLifetimeSession"),
            presentation);
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(layout && model);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), logicalCount, 3000);

        QQuickItem *surface = nullptr;
        QPointer<BrickItem> slot;
        QTRY_VERIFY_WITH_TIMEOUT(
            (surface = panel->findChild<QQuickItem *>(
                 QStringLiteral("gallerySelectionSurface-0")))
            && (slot = qobject_cast<BrickItem *>(surface->parentItem()))
            && slot->property("model").value<ImageFile *>(), 3000);
        QPointer<ImageFile> previewFacade =
            slot->property("model").value<ImageFile *>();
        QVERIFY(previewFacade);

        // An identical page must retain its facade. Change an actual input
        // while keeping the stable ID to exercise synchronous replacement.
        QVERIFY(session->applyExternalCatalogRows(preview, 1));
        QCOMPARE(slot->property("model").value<ImageFile *>(), previewFacade.data());
        auto changedPage = firstPage;
        auto changed = changedPage.first().toMap();
        // Size and timestamps are deferred for this preview.
        changed["name"] = QStringLiteral("sparse-a-revised.png");
        changedPage[0] = changed;
        QVERIFY(session->applyExternalCatalogRows(changedPage, 1));
        QVERIFY(previewFacade);
        ImageFile *pageFacade = slot->property("model").value<ImageFile *>();
        QVERIFY(pageFacade);
        QVERIFY(pageFacade != previewFacade.data());
        QVERIFY(slot->visualFacadeReady());
        QCOMPARE(slot->displayName(),
                 QStringLiteral("sparse-a-revised.png"));
        QCOMPARE(slot->visualRow()
                     .value(QStringLiteral("entryId")).toString(),
                 QStringLiteral("sparse-a-entry-0"));

        // Reproduce the production sequence without yielding to deleteLater:
        // an immediate directory reset used to dereference the retired page
        // facade while preserving the current item position.
        const QVariantList nextPreview = prefixedCatalog(
            QStringLiteral("sparse-b"), 64);
        QVariantMap nextOptions = sparseOptions;
        nextOptions[QStringLiteral("currentPath")] =
            QStringLiteral("D:/synthetic/sparse-b");
        nextOptions[QStringLiteral("cursorEntryId")] =
            QStringLiteral("sparse-b-entry-0");
        QVERIFY(session->applyExternalCatalog(
            nextPreview, 2, nextOptions));
        QCOMPARE(layout->count(), logicalCount);
        QCOMPARE(slot->visualRow()
                     .value(QStringLiteral("entryId")).toString(),
                 QStringLiteral("sparse-b-entry-0"));

        // Both obsolete generations are reclaimed after their synchronous
        // hand-off.  The live facade count remains viewport-sized rather than
        // scaling with the 29k-row logical catalog.
        QPointer<ImageFile> authoritativeFacade = pageFacade;
        QTRY_VERIFY_WITH_TIMEOUT(previewFacade.isNull(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(authoritativeFacade.isNull(), 3000);
        // Revisit retained rows after the retired facades have actually died.
        // A raw cached pointer could be passed back into QML on this scroll.
        layout->setContentY(1);
        layout->setContentY(0);
        QTRY_VERIFY_WITH_TIMEOUT(slot->property("model").value<ImageFile *>(), 3000);
        QCOMPARE(slot->property("model").value<ImageFile *>(),
                 model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>());
        const int liveFacades = model->findChildren<ImageFile *>(
            QString(), Qt::FindDirectChildrenOnly).size();
        QVERIFY2(liveFacades < 256,
                 qPrintable(QStringLiteral(
                     "sparse catalog materialized %1 ImageFile facades")
                     .arg(liveFacades)));
        runtime->shutdown();
    }

    void detailsLiveSizeCatalogResetPaintsWithinKeyboardFrame() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-live-size-reset"));
        QVERIFY(session);

        const auto catalogWithIcon = [](const QString &prefix, int count,
                                        const QString &iconPath) {
            QVariantList catalog = prefixedCatalog(prefix, count);
            for (int row = 0; row < catalog.size(); ++row) {
                QVariantMap entry = catalog.at(row).toMap();
                entry.insert(QStringLiteral("highlightStyle"), QVariantMap{
                    {QStringLiteral("icon"), iconPath},
                });
                catalog[row] = entry;
            }
            return catalog;
        };
        const QVariantList warmCatalog = catalogWithIcon(
            QStringLiteral("live-warm"), 80,
            QStringLiteral("qrc:/ZoinGallery/resources/FolderIcon.svg"));
        QVariantList largeCatalog = catalogWithIcon(
            QStringLiteral("live-large"), 447,
            QStringLiteral("qrc:/ZoinGallery/resources/FileIcon.svg"));
        for (int row = 0; row < largeCatalog.size(); ++row) {
            QVariantMap entry = largeCatalog.at(row).toMap();
            entry.insert(
                QStringLiteral("name"),
                QStringLiteral(
                    "amd64_microsoft-windows-component-with-a-long-"
                    "winsxs-identity_31bf3856ad364e35_10.0.26100.%1_"
                    "none_48fdcfd155028bbe-%2.txt")
                    .arg(row % 1000)
                    .arg(row));
            largeCatalog[row] = entry;
        }
        const auto applyCatalog = [&](const QVariantList &catalog,
                                      qulonglong revision,
                                      const QString &path) {
            return session->applyExternalCatalog(
                catalog, revision,
                {{QStringLiteral("currentPath"), path},
                 {QStringLiteral("metadataDeferred"), true}});
        };
        QVERIFY(applyCatalog(warmCatalog, 1,
                             QStringLiteral("D:/synthetic/live-warm")));
        QObject *panel = createPanel(
            view, session, QStringLiteral("detailsLiveSizeSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        QVERIFY(panelItem && layout);
        layout->setDensity(24.2);
        panelItem->setHeight(1200);
        view.resize(640, 1200);
        QTRY_VERIFY_WITH_TIMEOUT(layout->height() >= 1100, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->visibleIndexes().size() >= 49, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            panel->findChild<QQuickItem *>(
                QStringLiteral("gallerySelectionSurface-0")), 3000);

        QSignalSpy frameSpy(&view, &QQuickWindow::frameSwapped);
        QElapsedTimer applyToFrameTimer;
        applyToFrameTimer.start();
        QVERIFY(applyCatalog(largeCatalog, 2,
                             QStringLiteral("D:/synthetic/live-large")));
        const qint64 synchronousResetNs = applyToFrameTimer.nsecsElapsed();
        const QVariantList visibleRows = layout->visibleIndexes();
        QVERIFY2(visibleRows.size() >= 49,
                 qPrintable(QStringLiteral("live-size delegates=%1")
                                .arg(visibleRows.size())));
        QQuickItem *firstSurface = panel->findChild<QQuickItem *>(
            QStringLiteral("gallerySelectionSurface-0"));
        QVERIFY(firstSurface);
        auto *firstSlot = qobject_cast<BrickItem *>(
            firstSurface->parentItem());
        QVERIFY(firstSlot);
        QVERIFY(!firstSlot->property("model").value<ImageFile *>());
        QCOMPARE(firstSlot->property("entryId").toString(),
                 QStringLiteral("live-large-entry-0"));
        view.update();
        QVERIFY(frameSpy.wait(3000));
        const qint64 applyToFrameNs = applyToFrameTimer.nsecsElapsed();

        // The offscreen threaded render loop batches swaps at a platform-
        // dependent cadence (about 50 ms on the Windows CI backend), so the
        // deterministic contract here is that all 49+ correct delegates are
        // synchronously ready within one 60-Hz frame for the next scene-graph
        // sync. Canonical live profiling measures the actual window's
        // apply-to-swap latency.
        QVERIFY2(synchronousResetNs < 16'000'000,
                 qPrintable(QStringLiteral(
                     "49-row synchronous snapshot took %1 ms")
                     .arg(synchronousResetNs / 1'000'000.0, 0, 'f', 3)));
        QVERIFY2(applyToFrameNs < 100'000'000,
                 qPrintable(QStringLiteral(
                     "offscreen 49-row apply-to-frame stalled for %1 ms")
                     .arg(applyToFrameNs / 1'000'000.0, 0, 'f', 3)));
        for (const QVariant &rowValue : visibleRows) {
            const int row = rowValue.toInt();
            QQuickItem *surface = panel->findChild<QQuickItem *>(
                QStringLiteral("gallerySelectionSurface-%1").arg(row));
            QVERIFY(surface);
            auto *slot = qobject_cast<BrickItem *>(surface->parentItem());
            QVERIFY(slot);
            QCOMPARE(slot->property("entryId").toString(),
                     QStringLiteral("live-large-entry-%1").arg(row));
            QObject *visualModel = slot->visualModel();
            QVERIFY(visualModel);
            QCOMPARE(visualModel->property("text").toString(),
                     largeCatalog.at(row).toMap()
                         .value(QStringLiteral("name")).toString());
        }
        qInfo() << "Masonry live-size typed snapshot delegates"
                << visibleRows.size()
                << "sync ms" << synchronousResetNs / 1'000'000.0
                << "apply-to-frame ms" << applyToFrameNs / 1'000'000.0;
        runtime->shutdown();
    }

    void sparseCatalogFinalizationKeepsViewportBoundedAndAtomic() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("sparse-atomic-finalization"));
        QVERIFY(session);

        const QVariantList finalWindow = prefixedCatalog(
            QStringLiteral("sparse-final"), 48);
        const QVariantMap provisionalOptions{
            {QStringLiteral("currentPath"),
             QStringLiteral("C:/Windows/WinSxS")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("catalogProvisional"), true},
            {QStringLiteral("totalCount"), 43},
            {QStringLiteral("cursorIndex"), 0},
            {QStringLiteral("cursorEntryId"),
             QStringLiteral("sparse-final-entry-0")},
        };
        QVERIFY(session->applyExternalCatalog(
            finalWindow.mid(0, 40), 1, provisionalOptions));

        QObject *panel = createPanel(
            view, session, QStringLiteral("sparseFinalSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(layout && model);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 43, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleIndexes().isEmpty(), 3000);

        QSignalSpy resetSpy(model, &QAbstractItemModel::modelReset);
        const quint64 commitsBefore = layout->delegateCommitRevision();
        QVariantMap finalOptions = provisionalOptions;
        finalOptions.remove(QStringLiteral("catalogProvisional"));
        finalOptions[QStringLiteral("totalCount")] = 30'000;

        QElapsedTimer timer;
        timer.start();
        layout->beginLayoutUpdate();
        QVERIFY(session->applyExternalCatalog(
            finalWindow, 2, finalOptions));
        layout->endLayoutUpdate();
        const qint64 elapsedNs = timer.nsecsElapsed();

        QCOMPARE(resetSpy.size(), 0);
        QCOMPARE(layout->count(), 30'000);
        QCOMPARE(model->materializedRows().size(), 48);
        QCOMPARE(layout->delegateCommitRevision(), commitsBefore + 1);
        QVERIFY2(elapsedNs < 33'000'000,
                 qPrintable(QStringLiteral(
                     "sparse 43-to-30k finalization took %1 ms")
                                .arg(elapsedNs / 1'000'000.0, 0, 'f', 3)));
        QVERIFY(layout->visibleIndexes().size() < 96);
        QVERIFY(layout->overscanIndexes().size() < 96);
        QVERIFY(layout->findChildren<BrickItem *>().size() < 128);

        runtime->shutdown();
    }

    void incrementalCatalogPublishesRestoredThumbnailSizes() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage portrait(300, 500, QImage::Format_RGB32);
        portrait.fill(QColor(192, 70, 32));
        QVariantList catalog;
        for (int row = 0; row < 3; ++row) {
            const QString path = directory.filePath(QString("portrait-%1.png").arg(row));
            QVERIFY(portrait.save(path));
            catalog.append(catalogEntry(row, path));
        }
        catalog.append(catalogEntry(3));

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        decoder->setImageCacheMode(CacheUsageMode::On);
        auto *session = runtime->createExternalSession("restored-dimensions");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        model->suspendPreviewReads(true);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(view, session, "restoredSession"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("showCursor", false);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTRY_VERIFY(layout->itemForIndex(0));

        // A worker fills the metadata cache before its queued completion arrives.
        // Another file's display change reconciles the same rows in that gap.
        QList<ImageInfo> completions;
        for (int row = 0; row < 3; ++row) {
            auto *file = model->index(row, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
            QVERIFY(file);
            QVERIFY(model->imageOriginalSizeAt(row).isEmpty());
            ImageInfo info = file->info();
            info.imageSize = portrait.size();
            info.orientation = ExifOrientation::Horizontal;
            PersistentDerivedImageCache::storeMetadata(info);
            completions.append(info);
        }
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        auto other = catalog.last().toMap();
        other.insert("sizeText", "updated");
        catalog.last() = other;
        QVERIFY(session->applyExternalCatalog(catalog, 2));
        QCOMPARE(resets.size(), 0);
        QCOMPARE(model->imageOriginalSizeAt(0), portrait.size());
        decoder->imagesInfoReady(completions);
        model->suspendPreviewReads(false);
        QTRY_VERIFY_WITH_TIMEOUT(layout->itemForIndex(0)
            && layout->itemForIndex(0)->property("thumbnailReady").toBool(), 2500);
        int sizeUpdates = 0;
        for (const auto &change : changes) {
            const auto roles = change.at(2).value<QList<int>>();
            if (!roles.contains(FileListModel::ImageFullSizeRole)) continue;
            ++sizeUpdates;
            QCOMPARE(change.at(0).toModelIndex().row(), 0);
            QCOMPARE(change.at(1).toModelIndex().row(), 2);
        }
        QCOMPARE(sizeUpdates, 1);
        for (int row = 0; row < 3; ++row) {
            QTRY_VERIFY(layout->itemForIndex(row)
                && layout->itemForIndex(row)->property("thumbnailReady").toBool());
            const auto rect = layout->indexGeometry(row);
            QVERIFY(rect.height() > rect.width());
        }
        // On re-entry the dimensions and decoded frames are already in
        // memory. The first paint should not contain a row of blank tiles.
        QVERIFY(session->applyExternalCatalog(plainCatalog(4), 3,
            {{"currentPath", "/virtual/other"}}));
        QVERIFY(session->applyExternalCatalog(catalog, 4,
            {{"currentPath", directory.path()}}));
        for (int row = 0; row < 3; ++row) {
            auto *item = layout->itemForIndex(row);
            QVERIFY(item);
            QVERIFY(item->property("masonryGeometryReady").toBool());
            QVERIFY(item->property("thumbnailReady").toBool());
        }
        runtime->shutdown();
    }

    void thumbnailPublicationWaitsForMasonryGeometry_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QByteArray>("delay");
        QTest::addColumn<QSize>("imageSize");
        for (const auto &mode : {"masonry", "grid", "icons", "details", "columns"}) {
            for (const auto &delay : {QByteArray("0"), QByteArray("1000")}) {
                QTest::newRow(qPrintable(QString::fromLatin1(mode) + '-' + delay))
                    << QString::fromLatin1(mode) << delay << QSize(1170, 2532);
            }
        }
        QTest::newRow("masonry-placeholder-size")
            << QStringLiteral("masonry") << QByteArray("0") << QSize(1, 1);
        QTest::newRow("masonry-terminal-metadata-error")
            << QStringLiteral("masonry") << QByteArray("0") << QSize();
    }

    void thumbnailPublicationWaitsForMasonryGeometry() {
        QFETCH(QString, mode);
        QFETCH(QByteArray, delay);
        QFETCH(QSize, imageSize);
        const QByteArray previous = qgetenv("F4_GALLERY_ROW_DELAY_MS");
        const auto restore = qScopeGuard([previous] {
            if (previous.isNull()) qunsetenv("F4_GALLERY_ROW_DELAY_MS");
            else qputenv("F4_GALLERY_ROW_DELAY_MS", previous);
        });
        qputenv("F4_GALLERY_ROW_DELAY_MS", delay);
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("publication"));
        QVariantList catalog = prefixedCatalog(QStringLiteral("publication"), 24);
        for (auto &value : catalog) {
            auto entry = value.toMap();
            entry[QStringLiteral("isImage")] = true;
            value = entry;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1, {
            {QStringLiteral("metadataDeferred"), true}}));
        const bool stallNeighbor = mode == "masonry" && delay == "0" && imageSize.height() > 1;
        if (stallNeighbor) {
            auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
            QVERIFY(model);
            model->suspendPreviewReads(true);
        }
        auto *panel = createPanel(view, session, QStringLiteral("publicationSession"), mode);
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        auto *file = session->model()->index(0, 0)
            .data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(file);
        // Simulate a retained/cached thumbnail arriving independently of metadata.
        file->setImageId(QStringLiteral("publication-fixture"));
        session->model()->dataChanged(session->model()->index(0, 0),
            session->model()->index(0, 0), {});
        auto thumbnail = [panel]() {
            return panel->findChild<QQuickItem *>(QStringLiteral("galleryThumbnail-0"));
        };
        QTRY_VERIFY(thumbnail());
        QTest::qWait(50);
        const QRectF before = layout->indexGeometry(0);
        if (mode == QStringLiteral("masonry"))
            QVERIFY2(thumbnail()->property("source").toUrl().isEmpty(),
                     "Thumbnail leaked before its masonry row geometry was committed");
        else
            QCOMPARE(thumbnail()->property("source").toUrl().toString(), file->imageIdUrl());

        if (mode == QStringLiteral("masonry")) {
            // The same cached URL must open immediately in fixed modes and
            // close again on return to a still-unresolved masonry row.
            for (const auto &fixed : {"grid", "icons", "details", "columns"}) {
                panel->setProperty("presentationMode", QString::fromLatin1(fixed));
                QTRY_VERIFY(thumbnail());
                QTRY_COMPARE(thumbnail()->property("source").toUrl().toString(), file->imageIdUrl());
            }
            panel->setProperty("presentationMode", mode);
            QTRY_VERIFY(thumbnail());
            QVERIFY(thumbnail()->property("source").toUrl().isEmpty());
        }

        QList<ImageInfo> infos;
        for (const auto &value : catalog) {
            ImageInfo info;
            info.path = QFileInfo(value.toMap().value(QStringLiteral("localPath")).toString()).absoluteFilePath();
            info.requestNamespace = session->sessionId();
            info.imageSize = imageSize;
            info.isCached = delay != "0";
            infos.append(info);
        }
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        if (stallNeighbor) {
            // A cached photo must not stay hidden indefinitely when its
            // neighbour never sends dimensions. Still coalesce quick batches.
            decoder->imageInfoReady(infos.first());
            QTest::qWait(80);
            QVERIFY(thumbnail()->property("source").toUrl().isEmpty());
            QTRY_COMPARE_WITH_TIMEOUT(thumbnail()->property("source").toUrl().toString(),
                                      file->imageIdUrl(), 1500);
            QVERIFY(layout->indexGeometry(0).height() > layout->indexGeometry(0).width());
            QVERIFY(layout->itemForIndex(1));
            QVERIFY(!layout->itemForIndex(1)->property("masonryGeometryReady").toBool());
        }
        decoder->imagesInfoReady(infos);
        if (mode == QStringLiteral("masonry")) {
            if (delay != "0") {
                QTest::qWait(200);
                QCOMPARE(layout->indexGeometry(0), before);
                QVERIFY(thumbnail()->property("source").toUrl().isEmpty());
            }
            if (imageSize.isValid() && imageSize.width() != imageSize.height())
                QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(0) != before, 2500);
        }
        QTRY_COMPARE(thumbnail()->property("source").toUrl().toString(), file->imageIdUrl());
        if (mode == QStringLiteral("masonry") && delay != "0") {
            QVERIFY(session->applyExternalCatalog(catalog, 2, {
                {QStringLiteral("metadataDeferred"), true},
                {QStringLiteral("currentPath"), QStringLiteral("/reentry")}}));
            QTRY_VERIFY(thumbnail());
            QVERIFY(thumbnail()->property("source").toUrl().isEmpty());
            QTRY_VERIFY_WITH_TIMEOUT(!thumbnail()->property("source").toUrl().isEmpty(), 2500);
        }
        runtime->shutdown();
    }

    void diagnosticMasonryPacesRowsAndReentry() {
        const QByteArray previous = qgetenv("F4_GALLERY_ROW_DELAY_MS");
        const auto restore = qScopeGuard([previous] {
            if (previous.isNull()) qunsetenv("F4_GALLERY_ROW_DELAY_MS");
            else qputenv("F4_GALLERY_ROW_DELAY_MS", previous);
        });
        qputenv("F4_GALLERY_ROW_DELAY_MS", "1000");
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("slow-rows"));
        QVariantList catalog = prefixedCatalog(QStringLiteral("slow-rows"), 24);
        for (int row = 0; row < catalog.size(); ++row) {
            auto entry = catalog[row].toMap();
            entry[QStringLiteral("isImage")] = true;
            catalog[row] = entry;
        }
        const QVariantMap state{{QStringLiteral("metadataDeferred"), true}};
        QVERIFY(session->applyExternalCatalog(catalog, 1, state));
        auto *panel = createPanel(view, session, QStringLiteral("slowRowsSession"),
                                  QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(layout && decoder);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        const QRectF before = layout->indexGeometry(0);
        QList<ImageInfo> infos;
        for (int row = 0; row < catalog.size(); ++row) {
            ImageInfo info;
            info.path = QFileInfo(catalog[row].toMap().value(QStringLiteral("localPath")).toString()).absoluteFilePath();
            info.requestNamespace = session->sessionId();
            info.imageSize = QSize(1170, 2532);
            info.isCached = true;
            infos.append(info);
        }
        decoder->imagesInfoReady(infos);
        QTest::qWait(300);
        QCOMPARE(layout->indexGeometry(0), before);
        QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(0) != before, 2000);
        const auto isPortrait = [layout](int row) {
            const auto rect = layout->indexGeometry(row);
            return rect.height() > 1.5 * rect.width();
        };
        QVERIFY(!isPortrait(23));
        QTest::qWait(300);
        QVERIFY(!isPortrait(23));
        QTRY_VERIFY_WITH_TIMEOUT(isPortrait(23), 6000);
        // Retained metadata must be replayable without clearing a user's cache.
        QVERIFY(session->applyExternalCatalog(catalog, 2, {
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("currentPath"), QStringLiteral("/reentry")},
        }));
        QVERIFY(!isPortrait(23));
        QTRY_VERIFY_WITH_TIMEOUT(isPortrait(23), 6000);
        runtime->shutdown();
    }

    void masonryMetadataCommitsCompleteRows() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("row-metadata"));
        QVariantList catalog = prefixedCatalog(QStringLiteral("row-metadata"), 13);
        for (int row = 0; row < catalog.size(); ++row) {
            QVariantMap entry = catalog[row].toMap();
            entry[QStringLiteral("isImage")] = true;
            catalog[row] = entry;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1, {
            {QStringLiteral("currentPath"), QStringLiteral("/DCIM/100APPLE")},
            {QStringLiteral("metadataDeferred"), true},
        }));
        QObject *panel = createPanel(view, session, QStringLiteral("rowMetadataSession"),
                                     QStringLiteral("masonry"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(layout && decoder);
        QTRY_VERIFY(!layout->visibleIndexes().isEmpty());
        QTest::qWait(50);
        QList<QRectF> before;
        for (int row = 0; row < catalog.size(); ++row)
            before.append(layout->indexGeometry(row));
        int firstRowEnd = 1;
        while (firstRowEnd < before.size()
               && qAbs(before[firstRowEnd].bottom() - before[0].bottom()) < 1)
            ++firstRowEnd;
        QVERIFY(firstRowEnd > 1 && firstRowEnd < catalog.size());
        const auto deliver = [&](int row, bool failed = false, bool cached = false) {
            ImageInfo info;
            info.path = QFileInfo(catalog[row].toMap().value(QStringLiteral("localPath")).toString()).absoluteFilePath();
            info.sourceVersionToken = 0;
            info.fileSize = -1;
            info.requestNamespace = session->sessionId();
            info.imageSize = failed ? QSize() : QSize(1170, 2532);
            info.orientation = ExifOrientation::Horizontal;
            info.isCached = cached;
            info.isLast = true; // Submission order is not a completion barrier.
            decoder->imageInfoReady(info);
        };
        deliver(0);
        QTest::qWait(50);
        for (int row = 0; row < catalog.size(); ++row)
            QCOMPARE(layout->indexGeometry(row), before[row]);
        for (int row = firstRowEnd - 1; row > 0; --row)
            deliver(row);
        QTest::qWait(50);
        // A row of square placeholders is NOT a complete portrait row:
        // narrower real images will pull more entries into the same row.
        QCOMPARE(layout->indexGeometry(0), before[0]);
        const int finalRowStart = firstRowEnd + 1;
        for (int row = catalog.size() - 1; row >= finalRowStart; --row)
            deliver(row);
        QTRY_VERIFY(layout->indexGeometry(catalog.size() - 1).height()
                    > layout->indexGeometry(catalog.size() - 1).width());
        QCOMPARE(layout->indexGeometry(0), before[0]);
        // Resolve all remaining rows in reverse order, including an unreadable
        // image and the incomplete final visual row. Neither may block forever.
        for (int row = finalRowStart - 1; row >= firstRowEnd; --row)
            deliver(row, row == firstRowEnd);
        QTRY_VERIFY(layout->indexGeometry(0) != before[0]);
        QTRY_VERIFY(layout->indexGeometry(catalog.size() - 1).height()
                    > layout->indexGeometry(catalog.size() - 1).width());
        QTest::qWait(50);
        const qreal dpr = view.devicePixelRatio();
        int checkedLeaves = 0;
        for (const QVariant &value : layout->visibleIndexes()) {
            for (const QString &prefix : {QStringLiteral("galleryMasonryLabel-"),
                                          QStringLiteral("galleryFallbackIcon-")}) {
                auto *leaf = panel->findChild<QQuickItem *>(prefix + value.toString());
                if (!leaf || !leaf->isVisible())
                    continue;
                ++checkedLeaves;
                const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
                QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.001,
                         qPrintable(leaf->objectName()));
                QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.001,
                         qPrintable(QStringLiteral("%1 physical y=%2")
                             .arg(leaf->objectName()).arg(origin.y() * dpr, 0, 'f', 6)));
                QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(1, 0)) - origin,
                         QPointF(1, 0));
                QCOMPARE(leaf->mapToItem(view.contentItem(), QPointF(0, 1)) - origin,
                         QPointF(0, 1));
            }
        }
        QVERIFY(checkedLeaves > 0);
        const QString capture = qEnvironmentVariable("F4_ROW_METADATA_CAPTURE");
        if (!capture.isEmpty())
            QVERIFY(view.grabWindow().save(capture));
        runtime->shutdown();
    }

    void densePromotionWithDeltaRestoresNaturalMasonrySizes() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("dense-promotion"));
        const QVariantList catalog = prefixedCatalog(QStringLiteral("promotion"), 136);
        QVariantMap state{
            {QStringLiteral("currentPath"), QStringLiteral("/DCIM/100APPLE")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), catalog.size()},
        };
        QVERIFY(session->applyExternalCatalog(catalog.mid(0, 48), 1, state));
        QObject *panel = createPanel(view, session, QStringLiteral("promotionSession"),
                                     QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(layout && model);
        QVERIFY(model->sparseCatalog());
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        const QVariant survivor = model->data(model->index(0), FileListModel::ImageFileRole);
        QPersistentModelIndex persistent(model->index(0));
        state[QStringLiteral("catalogRowsDeferred")] = false;
        state[QStringLiteral("catalogDelta")] = QVariantMap{
            {QStringLiteral("baseCatalogRevision"), 1},
            {QStringLiteral("oldTotalCount"), catalog.size()},
            {QStringLiteral("ranges"), QVariantList{QVariantMap{
                {QStringLiteral("oldIndex"), 0}, {QStringLiteral("index"), 0},
                {QStringLiteral("count"), catalog.size()},
            }}},
        };
        QVERIFY(session->applyExternalCatalog(catalog, 2, state));
        QCOMPARE(resets.size(), 0);
        QCOMPARE(persistent.row(), 0);
        QCOMPARE(model->data(model->index(0), FileListModel::ImageFileRole), survivor);
        QVERIFY2(!model->sparseCatalog(), "completed catalog must stop using uniform sparse geometry");
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        QList<ImageInfo> metadata;
        for (int row : {0, 4}) {
            ImageInfo info;
            info.path = QFileInfo(catalog[row].toMap().value(QStringLiteral("localPath")).toString()).absoluteFilePath();
            info.sourceVersionToken = 0;
            info.fileSize = -1;
            info.requestNamespace = session->sessionId();
            info.imageSize = row == 0 ? QSize(1170, 2532) : QSize(2532, 1170);
            info.orientation = ExifOrientation::Horizontal;
            info.isCached = true;
            metadata.append(info);
        }
        decoder->imagesInfoReady(metadata);
        QTRY_VERIFY(layout->indexGeometry(0).height() > layout->indexGeometry(0).width());
        QTRY_VERIFY(layout->indexGeometry(4).width() > layout->indexGeometry(4).height());
        runtime->shutdown();
    }

    void sparseMasonryFitsPhotosAtPhysicalResolution() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QList<QSize> originals{QSize(900, 600), QSize(600, 900)};
        QVariantList page;
        for (qsizetype row = 0; row < originals.size(); ++row) {
            QImage pixels(originals[row], QImage::Format_RGB32);
            pixels.fill(Qt::red);
            const QString path = directory.filePath(
                QStringLiteral("photo-%1.png").arg(row));
            QVERIFY(pixels.save(path));
            page.append(catalogEntry(row, path));
        }
        for (int row = 2; row < 48; ++row)
            page.append(catalogEntry(row));

        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("sparse-photo-aspects"));
        QVERIFY(session->applyExternalCatalog(page, 1, {
            {QStringLiteral("currentPath"), directory.path()},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), 802},
            {QStringLiteral("cursorIndex"), 2},
            {QStringLiteral("cursorEntryId"), QStringLiteral("layout-entry-2")},
        }));
        auto *panel = qobject_cast<QQuickItem *>(
            createPanel(view, session, QStringLiteral("sparsePhotoSession")));
        QVERIFY(panel);
        const qreal dpr = view.devicePixelRatio();
        QVERIFY(panel->setProperty("devicePixelRatio", dpr));
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        QTRY_COMPARE(layout->count(), 802);
        QTRY_VERIFY2(layout->indexGeometry(0).width() > layout->indexGeometry(1).width() * 1.5,
                     qPrintable(QStringLiteral("landscape cell %1 px, portrait cell %2 px")
                         .arg(layout->indexGeometry(0).width() * dpr)
                         .arg(layout->indexGeometry(1).width() * dpr)));
        const QRectF landscape = layout->indexGeometry(0);
        const QRectF portrait = layout->indexGeometry(1);
        QCOMPARE(landscape.height(), portrait.height());
        QCOMPARE(landscape.top(), portrait.top());
        QCOMPARE(landscape.right(), portrait.left());
        QCOMPARE(layout->indexAt(landscape.center().x(), landscape.center().y()), 0);
        QCOMPARE(layout->indexAt(portrait.center().x(), portrait.center().y()), 1);
        QCOMPARE(layout->neighborIndex(0, MasonryLayout::NavigateRight), 1);
        const int nextBlock = layout->neighborIndex(255, MasonryLayout::NavigateDown);
        QVERIFY(nextBlock >= 256 && nextBlock < 512);
        QVERIFY(layout->neighborIndex(nextBlock, MasonryLayout::NavigateUp) < 256);
        QVERIFY(layout->indexGeometry(801).isValid());
        for (qsizetype row = 0; row < originals.size(); ++row) {
            QQuickItem *image = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (image = findVisualItem(panel, QStringLiteral("galleryThumbnailImage-%1").arg(row)))
                && image->property("status").toInt() == 1, 5000);
            auto *shader = findVisualItem(panel, QStringLiteral("galleryThumbnailShader-%1").arg(row));
            QVERIFY(shader);
            const QSize display(qRound(shader->width() * dpr), qRound(shader->height() * dpr));
            const QSizeF expected = QSizeF(originals[row]).scaled(display, Qt::KeepAspectRatio);
            QVERIFY2(qAbs(display.width() - expected.width()) <= 1
                         && qAbs(display.height() - expected.height()) <= 1,
                     qPrintable(QStringLiteral("row %1 displayed at %2x%3 physical pixels")
                         .arg(row).arg(display.width()).arg(display.height())));
            QVERIFY(image->implicitWidth() >= display.width());
            QVERIFY(image->implicitHeight() >= display.height());
            const auto *tile = qobject_cast<GalleryDelegateItem *>(layout->itemForIndex(row));
            QVERIFY(tile);
            QCOMPARE(display, QSize(qRound(tile->previewWidth() * dpr),
                                    qRound(tile->previewHeight() * dpr)));
            auto *caption = findVisualItem(panel, QStringLiteral("galleryMasonryLabel-%1").arg(row));
            QVERIFY(caption);
            for (const QQuickItem *leaf : {shader, caption}) {
                const QPointF origin = leaf->mapToScene({});
                for (const qreal coordinate : {origin.x(), origin.y()})
                    QVERIFY(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < 0.01);
                QCOMPARE(leaf->mapToScene({1, 0}) - origin, QPointF(1, 0));
                QCOMPARE(leaf->mapToScene({0, 1}) - origin, QPointF(0, 1));
            }
        }
        const QImage frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!capture.isEmpty())
            QVERIFY(frame.save(capture + "/sparse-masonry-photo-aspects.png"));
        runtime->shutdown();
    }

    void sparseMasonryContinuesRowAcrossBlockBoundary() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVariantList catalog = plainCatalog(264);
        for (int row : {255, 256}) {
            QImage pixels(QSize(900, 600), QImage::Format_RGB32);
            pixels.fill(row == 255 ? QColor("#c03258") : QColor("#1583a4"));
            const QString path = directory.filePath(QString("photo-%1.png").arg(row));
            QVERIFY(pixels.save(path));
            catalog[row] = catalogEntry(row, path);
        }

        QQuickView view;
        const qreal dpr = view.devicePixelRatio();
        if (!qFuzzyCompare(dpr, 1.75))
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(QStringLiteral("sparse-seam"));
        QVERIFY(session->applyExternalCatalog(catalog, 1, {
            {QStringLiteral("currentPath"), directory.path()},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), 267},
            {QStringLiteral("cursorIndex"), 255},
            {QStringLiteral("cursorEntryId"), QStringLiteral("layout-entry-255")},
        }));
        auto *panel = qobject_cast<QQuickItem *>(
            createPanel(view, session, QStringLiteral("sparseSeamSession")));
        QVERIFY(panel);
        QVERIFY(panel->setProperty("devicePixelRatio", dpr));
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        layout->setDensity(180);
        QTRY_COMPARE(layout->count(), 267);
        QTRY_VERIFY(layout->indexGeometry(255).isValid());
        layout->setContentY(layout->indexGeometry(255).top() - 25 / dpr);

        for (int row : {255, 256}) {
            QQuickItem *image = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (image = findVisualItem(panel, QString("galleryThumbnailImage-%1").arg(row)))
                && image->property("status").toInt() == 1, 5000);
        }
        const auto before = layout->indexGeometry(255);
        const auto after = layout->indexGeometry(256);
        QVERIFY2(qAbs(before.top() - after.top()) * dpr < 0.01,
                 qPrintable(QString("Tiles across the block boundary start at y=%1 and y=%2 physical px")
                     .arg(before.top() * dpr).arg(after.top() * dpr)));
        QVERIFY(qAbs(before.right() - after.left()) * dpr < 0.01);
        QCOMPARE(layout->neighborIndex(255, MasonryLayout::NavigateRight), 256);
        QCOMPARE(layout->indexAtViewport(after.center().x(),
                                         after.center().y() - layout->contentY()), 256);
        for (int row : {255, 256}) {
            for (const QString &name : {QString("galleryThumbnailShader-%1"),
                                        QString("galleryMasonryLabel-%1")}) {
                const auto *leaf = findVisualItem(panel, name.arg(row));
                QVERIFY(leaf);
                const QPointF origin = leaf->mapToScene({});
                for (const qreal coordinate : {origin.x(), origin.y()})
                    QVERIFY(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < 0.01);
                QCOMPARE(leaf->mapToScene({1, 0}) - origin, QPointF(1, 0));
                QCOMPARE(leaf->mapToScene({0, 1}) - origin, QPointF(0, 1));
            }
        }
        const QImage frame = view.grabWindow();
        QVERIFY(!frame.isNull());
        const QString capture = qEnvironmentVariable("ZOIN_PIXEL_CAPTURE_DIR");
        if (!capture.isEmpty())
            QVERIFY(frame.save(capture + "/sparse-masonry-block-seam.png"));
        runtime->shutdown();
    }

    void sparseMasonryKeepsFirstViewportWhenLeadingPaddingAppears() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession(QStringLiteral("sparse-top-padding"));
        const QVariantList page = plainCatalog(48);
        QVERIFY(session->applyExternalCatalog(page, 1));
        QObject *panel = createPanel(view, session, QStringLiteral("sparseTopSession"),
                                     QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(QStringLiteral("galleryViewportItem"));
        QVERIFY(layout);
        const qreal dpr = view.devicePixelRatio();
        QVERIFY(panel->setProperty("devicePixelRatio", dpr));
        const qreal padding = 25.0 / dpr;
        layout->setPaddingTop(padding);
        layout->setContentY(0);
        QVERIFY(session->applyExternalCatalog(page, 2, {
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), 194},
        }));
        QTRY_COMPARE(layout->count(), 194);
        QVERIFY(qAbs(layout->indexGeometry(0).top() * dpr - 25) < 0.01);
        QCOMPARE(layout->contentY() * dpr, 0.0);
    }

    void sparseCatalogRendersMasonryGridAndIconsWithoutFullScene() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("sparse-presentation-modes"));
        QVERIFY(session);

        constexpr int logicalCount = 30'000;
        const QVariantList preview = prefixedCatalog(
            QStringLiteral("sparse-modes"), 64);
        const QVariantMap sparseOptions{
            {QStringLiteral("currentPath"),
             QStringLiteral("C:/Windows/WinSxS")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), logicalCount},
            {QStringLiteral("cursorIndex"), 0},
            {QStringLiteral("cursorEntryId"),
             QStringLiteral("sparse-modes-entry-0")},
        };
        QVERIFY(session->applyExternalCatalog(preview, 1, sparseOptions));

        QObject *panel = createPanel(
            view, session, QStringLiteral("sparseModesSession"),
            QStringLiteral("masonry"));
        QVERIFY(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(layout && model);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), logicalCount, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleIndexes().isEmpty(), 3000);
        const QVariantList groups{
            QVariantMap{{QStringLiteral("key"), QStringLiteral("first")},
                        {QStringLiteral("title"), QStringLiteral("First")},
                        {QStringLiteral("startIndex"), 1},
                        {QStringLiteral("count"), 14999}},
            QVariantMap{{QStringLiteral("key"), QStringLiteral("second")},
                        {QStringLiteral("title"), QStringLiteral("Second")},
                        {QStringLiteral("startIndex"), 15000},
                        {QStringLiteral("count"), 15000}},
        };
        QVERIFY(panel->setProperty("groupDescriptors", groups));
        QVERIFY(panel->setProperty(
            "groupStateKey", QStringLiteral("sparse-presentation-groups")));
        QTRY_VERIFY_WITH_TIMEOUT(layout->groupForIndex(1) == 0
                                     && !layout->visibleGroupHeaders().isEmpty(),
                                 3000);
        const qreal secondGroupTop = layout->indexGeometry(15000).top();
        QVERIFY(layout->setGroupCollapsed(QStringLiteral("first"), true));
        QVERIFY(layout->indexGeometry(1).isEmpty());
        QVERIFY(layout->indexGeometry(15000).top() < secondGroupTop);
        QVERIFY(layout->setGroupCollapsed(QStringLiteral("first"), false));
        QCOMPARE(layout->indexGeometry(15000).top(), secondGroupTop);

        const QList<QPair<QString, MasonryLayout::PresentationMode>> modes{
            {QStringLiteral("masonry"), MasonryLayout::Masonry},
            {QStringLiteral("grid"), MasonryLayout::Grid},
            {QStringLiteral("icons"), MasonryLayout::Icons},
        };
        for (const auto &[name, mode] : modes) {
            panel->setProperty("presentationMode", name);
            QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(), mode, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!layout->visibleIndexes().isEmpty(),
                                     3000);

            const int row = layout->visibleIndexes().constFirst().toInt();
            QVERIFY(row >= 0 && row < preview.size());
            const QRectF geometry = layout->indexGeometry(row);
            QVERIFY(geometry.isValid() && !geometry.isEmpty());

            const QString objectName = mode == MasonryLayout::Masonry
                ? QStringLiteral("galleryMasonryLabel-%1").arg(row)
                : mode == MasonryLayout::Grid
                    ? QStringLiteral("galleryGridLabel-%1").arg(row)
                    : QStringLiteral("galleryIconsLabel-%1").arg(row);
            QQuickItem *label = nullptr;
            QTRY_VERIFY_WITH_TIMEOUT(
                (label = panel->findChild<QQuickItem *>(objectName))
                && label->isVisible()
                && !label->property("text").toString().isEmpty(), 3000);
            QCOMPARE(label->property("text").toString(),
                     session->entryNameAt(row));

            if (mode == MasonryLayout::Masonry) {
                // A retained slot can briefly have neither a valid visual
                // snapshot nor its heavyweight ImageFile facade while a
                // sparse page is handed over. The one-row session lookup is
                // the intended bounded fallback and must keep the label
                // paintable in that interval.
                auto *slot = qobject_cast<BrickItem *>(layout->itemAt(
                    geometry.center().x(), geometry.center().y()));
                QVERIFY(slot);
                slot->setProperty("model", QVariant());
                slot->setVisualFacadeReady(false);
                slot->setVisualRow({
                    {QStringLiteral("valid"), false},
                    {QStringLiteral("sourceIndex"), row},
                });
                QTRY_COMPARE_WITH_TIMEOUT(
                    label->property("text").toString(),
                    session->entryNameAt(row), 3000);
            }
        }

        QVERIFY(layout->setGroupCollapsed(QStringLiteral("first"), true));
        QTRY_VERIFY_WITH_TIMEOUT(layout->indexGeometry(1).isEmpty(), 3000);
        QCOMPARE(layout->nearestVisibleIndex(1, true), 15000);
        QVERIFY(layout->setGroupCollapsed(QStringLiteral("first"), false));

        // The logical catalog is large, but only the page supplied by the
        // host and the bounded active/overscan window may be materialized.
        QVERIFY(model->materializedRows().size() < 256);
        runtime->shutdown();
    }

    void sparseDetailsScrollBarUsesAnalyticExtentAndHomeIsBounded() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("details-scroll-metrics"));
        QVERIFY(session);

        constexpr int logicalCount = 29'291;
        const QVariantList preview = prefixedCatalog(
            QStringLiteral("details-analytic"), 64);
        const QVariantMap sparseOptions{
            {QStringLiteral("currentPath"),
             QStringLiteral("C:/Windows/WinSxS")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), logicalCount},
            {QStringLiteral("cursorIndex"), 0},
            {QStringLiteral("cursorEntryId"),
             QStringLiteral("details-analytic-entry-0")},
        };
        QVERIFY(session->applyExternalCatalog(preview, 1, sparseOptions));

        QObject *panel = createPanel(
            view, session, QStringLiteral("detailsMetricsSession"),
            QStringLiteral("details"));
        QVERIFY(panel);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("showDetailsHeader", false);
        panel->setProperty("density", 24.2);
        panel->setProperty("height", 435.2);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *externalModel =
            qobject_cast<ZoinGallery::ExternalCatalogModel *>(
                session->model());
        auto *scrollBar = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryPanelScrollBar"));
        QVERIFY(panelItem && layout && externalModel && scrollBar);
        QVERIFY(!panel->findChild<QQuickItem *>(
            QStringLiteral("galleryDetailsScrollMetrics")));
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), logicalCount, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(layout->needScroll(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(scrollBar->isVisible(), 3000);

        // The scroll range must use the actual pixel-snapped row height.
        // Multiplying the requested density by 29k compounds rounding error.
        const qreal pitch = layout->indexGeometry(0).height();
        const int rows = qFloor(layout->height() / pitch + 1e-9);
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(layout->contentHeight() - layout->height()
            - (logicalCount - rows) * pitch) < .0001, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(scrollBar->property("size").toReal()
                 - layout->height() / layout->contentHeight()) < 0.0001,
            3000);

        // A provisional streaming count must not expose a transient thumb.
        auto *handle = scrollBar->findChild<QQuickItem *>(
            QStringLiteral("galleryScrollBarHandle"));
        QVERIFY(handle);
        qInfo() << "large catalog thumb height" << handle->height();
        QVERIFY2(handle->height() >= 16, "Scrollbar thumb disappears in large directories");
        panel->setProperty("scrollBarsReady", false);
        QTRY_VERIFY_WITH_TIMEOUT(!scrollBar->isVisible(), 3000);
        panel->setProperty("scrollBarsReady", true);
        QTRY_VERIFY_WITH_TIMEOUT(scrollBar->isVisible(), 3000);

        const int lastIndex = logicalCount - 1;
        session->setCurrentIndex(lastIndex);
        QVERIFY(invokeEnsureCurrentVisible(panel, false, QVariant(1)));
        const qreal exactEndpoint = qMax<qreal>(
            0, layout->contentHeight() - layout->height());
        QTRY_COMPARE_WITH_TIMEOUT(layout->currentIndex(), lastIndex, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(layout->contentY() - exactEndpoint) < 0.0001, 3000);

        // This is the production WinSxS regression: an auxiliary ListView
        // used to walk its 29k-row estimator synchronously when currentIndex
        // jumped backwards, blocking the Qt main thread for ~1.2 seconds.
        QElapsedTimer homeTimer;
        homeTimer.start();
        session->setCurrentIndex(0);
        QVERIFY(invokeEnsureCurrentVisible(panel, false, QVariant(-1)));
        const qint64 homeNs = homeTimer.nsecsElapsed();
        QVERIFY2(homeNs < 33'000'000,
                 qPrintable(QStringLiteral(
                     "29k Details End-to-Home jump took %1 ms")
                                .arg(homeNs / 1'000'000.0, 0, 'f', 3)));
        QCOMPARE(layout->currentIndex(), 0);
        QCOMPARE(layout->contentY(), qreal(0));
        QTRY_COMPARE_WITH_TIMEOUT(
            scrollBar->property("position").toReal(), qreal(0), 3000);

        const auto materializedCount = [&]() {
            return externalModel->findChildren<ImageFile *>(
                QString(), Qt::FindDirectChildrenOnly).size();
        };
        constexpr int MaxWarmPresentationFacades = 96;
        QTRY_VERIFY2_WITH_TIMEOUT(
            materializedCount() <= MaxWarmPresentationFacades,
            qPrintable(QStringLiteral(
                "29k Details catalog materialized %1 ImageFile objects")
                .arg(materializedCount())), 3000);
        qInfo() << "29k Details End-to-Home ms"
                << homeNs / 1'000'000.0
                << "materialized" << materializedCount();
        runtime->shutdown();
    }

    void verticalScrollBarDoesNotChangeViewportWidth() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("stable-scrollbar-lane"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(1), 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("stableScrollbarLaneSession"),
            QStringLiteral("grid"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollBar = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryPanelScrollBar"));
        QVERIFY(panelItem && layout && scrollBar);
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 1, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(!scrollBar->isVisible(), 3000);

        const qreal widthWithoutScrollBar = layout->width();
        const qreal leftInset = layout->x();
        const qreal rightInset = panelItem->width()
            - layout->x() - layout->width();
        QCOMPARE(leftInset, 0.0);
        QCOMPARE(rightInset, leftInset);
        QCOMPARE(layout->paddingLeft(), 6.0);
        QCOMPARE(layout->paddingRight(), 6.0);
        QCOMPARE(widthWithoutScrollBar, panelItem->width());

        // The embedded host adds eight pixels of internal panel padding.
        QVERIFY(panel->setProperty("contentHorizontalInset", 8.0));
        QTRY_COMPARE(layout->paddingRight(), 14.0);
        QVERIFY(session->applyExternalCatalog(plainCatalog(200), 2));
        QTRY_COMPARE_WITH_TIMEOUT(layout->count(), 200, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(scrollBar->isVisible(), 3000);
        QCOMPARE(layout->x(), leftInset);
        QCOMPARE(layout->width(), widthWithoutScrollBar);
        QCOMPARE(panelItem->width() - layout->x() - layout->width(),
                 rightInset);
        const qreal tileEdge = panelItem->width() - layout->paddingRight()
            - layout->spacing() / 2.0;
        const qreal gapCenter = (tileEdge + panelItem->width()) / 2;
        const qreal expectedScrollX = qRound((gapCenter - scrollBar->width() / 2)
                                             * view.devicePixelRatio()) / view.devicePixelRatio();
        QTRY_VERIFY_WITH_TIMEOUT(qAbs(scrollBar->x() - expectedScrollX) < 0.0001, 3000);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QTest::qWait(100);
        const qreal dpr = view.devicePixelRatio();
        for (const auto &name : {"galleryScrollBarHandle", "galleryScrollBarTrack"}) {
            auto *leaf = scrollBar->findChild<QQuickItem *>(QString::fromLatin1(name));
            QVERIFY(leaf);
            const QPointF origin = leaf->mapToScene(QPointF());
            qInfo() << name << "DPR" << dpr << "physical origin" << origin * dpr;
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < 0.01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < 0.01);
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        QVERIFY(!view.grabWindow().isNull());
        if (qEnvironmentVariableIsSet("F4_SCROLLBAR_CAPTURE"))
            QVERIFY(view.grabWindow().save(qEnvironmentVariable("F4_SCROLLBAR_CAPTURE")));
        const QPoint grab = scrollBar->mapToScene(QPointF(scrollBar->width() / 2, 10)).toPoint();
        QTest::mouseMove(&view, grab);
        QTRY_VERIFY(scrollBar->property("hovered").toBool());
        QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, grab);
        QTRY_VERIFY(scrollBar->property("pressed").toBool());
        QTest::mouseMove(&view, grab + QPoint(0, 80));
        QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, grab + QPoint(0, 80));
        QTRY_VERIFY(layout->contentY() > 0);

        runtime->shutdown();
    }

    void hiddenHorizontalScrollBarDoesNotTrackVerticalScrolling() {
        const QFont originalFont = QGuiApplication::font();
        const auto restoreFont = qScopeGuard([originalFont] { QGuiApplication::setFont(originalFont); });
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
        QGuiApplication::setFont(QFont(QStringLiteral("Segoe UI"), 9));
#endif
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("hidden-horizontal-scrollbar");
        QVERIFY(session->applyExternalCatalog(plainCatalog(400), 1));
        auto *panel = qobject_cast<QQuickItem *>(createPanel(
            view, session, "hiddenHorizontalSession", "masonry"));
        QVERIFY(panel);
        QQmlProperty::write(panel, "metrics.panelFontFamily", QStringLiteral("Segoe UI"));
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        panel->setProperty("animateLayoutChanges", false);
        view.resize(640, 480);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        auto *horizontal = panel->findChild<QQuickItem *>("galleryPanelColumnsScrollBar");
        auto *vertical = panel->findChild<QQuickItem *>("galleryPanelScrollBar");
        QVERIFY(layout && horizontal && vertical);
        QTRY_VERIFY(vertical->isVisible());
        QVERIFY(!horizontal->isVisible());
        QSignalSpy hiddenUpdates(horizontal, SIGNAL(positionChanged()));
        QVERIFY(hiddenUpdates.isValid());
        for (int step = 1; step <= 6; ++step) {
            layout->setContentY(layout->height() * step / 8);
            QCoreApplication::processEvents();
        }
        QVERIFY(vertical->property("position").toReal() > 0);
        QCOMPARE(hiddenUpdates.count(), 0);
        panel->setProperty("presentationMode", "columns");
        QTRY_VERIFY(horizontal->isVisible());
        QTest::qWait(100);
        layout->setContentY(layout->contentHeight() / 3);
        QTRY_VERIFY(qAbs(horizontal->property("position").toReal() - 1.0/3) < .001);
        QTest::qWait(100);
        QVERIFY(qAbs(horizontal->property("position").toReal()
            - layout->contentY()/layout->contentHeight()) < .001);
        const qreal dpr = view.devicePixelRatio();
        if (qEnvironmentVariableIsSet("ZOIN_EXPECT_TEST_DPR"))
            QCOMPARE(dpr, qEnvironmentVariable("ZOIN_EXPECT_TEST_DPR").toDouble());
        for (const auto &name : {"galleryScrollBarHandle", "galleryScrollBarTrack"}) {
            auto *leaf = horizontal->findChild<QQuickItem *>(QString::fromLatin1(name));
            QVERIFY(leaf);
            if (QString::fromLatin1(name) == QLatin1String("galleryScrollBarHandle")) {
                auto *alignment = qobject_cast<ZoinGallery::PixelGridAlignment *>(
                    qmlAttachedPropertiesObject<ZoinGallery::PixelGridAlignment>(leaf, false));
                QVERIFY(alignment);
                QVERIFY(alignment->isEnabled());
                layout->setScrollAnimationRunning(true);
                QTRY_VERIFY(!alignment->isEnabled());
                layout->setScrollAnimationRunning(false);
                QTRY_VERIFY(alignment->isEnabled());
                ZoinGallery::PixelGridContext::flushWindow(&view);
            }
            const QPointF origin = leaf->mapToScene(QPointF());
            QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .001,
                qPrintable(QString("%1 physical x=%2").arg(name).arg(origin.x()*dpr,0,'f',6)));
            QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .001,
                qPrintable(QString("%1 physical y=%2").arg(name).arg(origin.y()*dpr,0,'f',6)));
            QVERIFY(qAbs(leaf->width()*dpr-qRound(leaf->width()*dpr)) < .001);
            QVERIFY(qAbs(leaf->height()*dpr-qRound(leaf->height()*dpr)) < .001);
            QCOMPARE(leaf->mapToScene(QPointF(1,0))-origin,QPointF(1,0));
            QCOMPARE(leaf->mapToScene(QPointF(0,1))-origin,QPointF(0,1));
        }
        QVERIFY(view.grabWindow().save("hidden-horizontal-bar-switch-175.png"));
        runtime->shutdown();
    }

    void horizontalScrollBarIsFlushWithPanelBottom() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            view.engine(), options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("horizontal-scrollbar-lane"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));

        QObject *panel = createPanel(
            view, session, QStringLiteral("horizontalScrollbarLaneSession"),
            QStringLiteral("columns"));
        QVERIFY(panel);
        auto *panelItem = qobject_cast<QQuickItem *>(panel);
        auto *layout = panel->findChild<MasonryLayout *>(
            QStringLiteral("galleryViewportItem"));
        auto *scrollBar = panel->findChild<QQuickItem *>(
            QStringLiteral("galleryPanelColumnsScrollBar"));
        QVERIFY(panelItem && layout && scrollBar);

        QTRY_COMPARE_WITH_TIMEOUT(layout->presentationMode(),
                                  MasonryLayout::Columns, 3000);
        for (const int columnCount : {2, 3}) {
            panel->setProperty("columnCount", columnCount);
            QTRY_COMPARE_WITH_TIMEOUT(layout->columnCount(), columnCount,
                                      3000);
            QTRY_VERIFY_WITH_TIMEOUT(scrollBar->isVisible(), 3000);
            QTRY_VERIFY_WITH_TIMEOUT(
                qAbs(scrollBar->mapToItem(
                         panelItem, QPointF(0, scrollBar->height())).y()
                     - panelItem->height()) < 0.01,
                3000);

        // The viewport still owns its six-pixel tile inset; the scrollbar
        // is deliberately outside that inset and flush with the panel.
            QVERIFY(qAbs(panelItem->height()
                         - (layout->y() + layout->height()) - 6.0) < 0.01);
        }

        runtime->shutdown();
    }
};

#ifndef Q_MOC_RUN
void MasonryLayoutModesTest::nativeScrollClampsShrinkingGeometry() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    QCOMPARE(view.devicePixelRatio(), qreal(1.75));
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    const auto shutdown = qScopeGuard([runtime] { runtime->shutdown(); });
    auto *session = runtime->createExternalSession("native-shrinking-geometry");
    auto catalog = prefixedCatalog("native-shrinking-geometry", 200);
    QList<ImageInfo> metadata;
    for (int row = 0; row < catalog.size(); ++row) {
        auto entry = catalog[row].toMap();
        entry["isImage"] = true;
        catalog[row] = entry;
        ImageInfo info;
        info.path = QFileInfo(entry.value("localPath").toString()).absoluteFilePath();
        info.requestNamespace = session->sessionId();
        info.imageSize = QSize(640, 640);
        info.isCached = true;
        metadata.append(info);
    }
    QVERIFY(session->applyExternalCatalog(catalog, 1, {{"metadataDeferred", true}}));
    auto *panel = createPanel(view, session, "nativeShrinkSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *decoder = runtime->findChild<DecodeManager *>();
    QVERIFY(layout && decoder);
    view.show();
    QTRY_VERIFY(layout->viewport());
    decoder->imagesInfoReady(metadata);
    QTest::qWait(400);
    const qreal oldMaximum = layout->contentHeight() - layout->height();
    QVERIFY(oldMaximum > layout->height() * 4);
    layout->setContentY(oldMaximum * .7);
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(animation);
    animation->setNativeEnabled(true);
    animation->setDuration(1000);
    animation->setEasing(QEasingCurve(QEasingCurve::OutSine));
    animation->setFrom(layout->contentY());
    animation->setTo(oldMaximum);
    animation->retarget();
    QTRY_VERIFY(animation->nativeRunning());
    QTRY_VERIFY(layout->contentY() > oldMaximum * .7 + 20);
    QSignalSpy running(animation, &QQuickAbstractAnimation::runningChanged);
    QSignalSpy finished(animation, &QQuickAbstractAnimation::finished);
    QSignalSpy bands(layout, &MasonryLayout::layoutBandsChanged);
    qreal beforePose = 0, anchoredPose = 0, rebasedUnclampedTarget = 0;
    bool observing = false;
    QList<qreal> poses;
    connect(layout, &MasonryLayout::rewrapAboutToBegin, this, [&] {
        beforePose = layout->contentY();
    });
    connect(layout, &MasonryLayout::rewrapFinished, this, [&] {
        anchoredPose = layout->contentY();
        rebasedUnclampedTarget = oldMaximum + anchoredPose - beforePose;
        observing = true;
        poses.append(anchoredPose);
    });
    connect(layout, &MasonryLayout::contentYChanged, this, [&] {
        if (observing && !layout->rewrapInProgress()) poses.append(layout->contentY());
    });
    QTest::qSleep(25);
    for (auto &info : metadata) info.imageSize = QSize(8000, 100);
    decoder->imagesInfoReady(metadata);
    QTRY_VERIFY_WITH_TIMEOUT(bands.count() > 0, 500);
    const qreal maximum = layout->contentHeight() - layout->height();
    QVERIFY(maximum < oldMaximum * .5);
    QVERIFY2(rebasedUnclampedTarget > maximum + 1,
        "Regression did not force endpoint clamping");
    QCOMPARE(animation->to(), maximum);
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 2000);
    QCOMPARE(animation->nativeJobStarts(), quint64(1));
    QCOMPARE(running.count(), 1);
    QCOMPARE(finished.count(), 1);
    QVERIFY(poses.size() > 2);
    const qreal minimumPose = *std::min_element(poses.cbegin(), poses.cend());
    QVERIFY2(minimumPose >= anchoredPose - .01,
        qPrintable(QString("Forward scroll moved backward after extent shrink: anchor %1, minimum %2")
            .arg(anchoredPose, 0, 'f', 6).arg(minimumPose, 0, 'f', 6)));
    QVERIFY(qAbs(layout->contentY() - maximum) < .01);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(50);
    int captions = 0;
    for (auto *leaf : panel->findChildren<QQuickItem *>()) {
        if (!leaf->isVisible() || !leaf->objectName().startsWith("galleryMasonryLabel-")) continue;
        const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
        const qreal dpr = view.devicePixelRatio();
        QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .001,
            qPrintable(leaf->objectName()));
        QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .001,
            qPrintable(leaf->objectName()));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {1,0})-origin, QPointF(1,0));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {0,1})-origin, QPointF(0,1));
        ++captions;
    }
    QVERIFY(captions > 0);
    const auto nativeRest = view.grabWindow();
    QVERIFY(nativeRest.save("native-scroll-shrink-rest-175.png"));
    animation->setNativeEnabled(false);
    layout->setContentY(0);
    QTest::qWait(20);
    layout->setContentY(maximum);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(50);
    const auto reference = view.grabWindow();
    QVERIFY(reference.save("native-scroll-shrink-reference-175.png"));
    QCOMPARE(nativeRest, reference);
}

void MasonryLayoutModesTest::nativeScrollSurvivesMetadataRewrap() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    QCOMPARE(view.devicePixelRatio(), qreal(1.75));
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    const auto shutdown = qScopeGuard([runtime] { runtime->shutdown(); });
    auto *session = runtime->createExternalSession("native-metadata-rewrap");
    auto catalog = prefixedCatalog("native-metadata-rewrap", 200);
    QList<ImageInfo> metadata;
    for (int row = 0; row < catalog.size(); ++row) {
        auto entry = catalog[row].toMap();
        entry["isImage"] = true;
        catalog[row] = entry;
        ImageInfo info;
        info.path = QFileInfo(entry.value("localPath").toString()).absoluteFilePath();
        info.requestNamespace = session->sessionId();
        info.imageSize = QSize(640, 640);
        info.isCached = true;
        metadata.append(info);
    }
    QVERIFY(session->applyExternalCatalog(catalog, 1, {{"metadataDeferred", true}}));
    auto *panel = createPanel(view, session, "nativeMetadataSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *decoder = runtime->findChild<DecodeManager *>();
    QVERIFY(layout && decoder);
    view.show();
    QTRY_VERIFY(layout->viewport());
    decoder->imagesInfoReady(metadata);
    QTRY_VERIFY(layout->indexGeometry(0).height() > 0);
    QTest::qWait(400);
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(animation);
    layout->setContentY(layout->height() * 2);
    animation->setNativeEnabled(true);
    animation->setDuration(1200);
    animation->setFrom(layout->contentY());
    animation->setTo(layout->height() * 5);
    animation->retarget();
    QTRY_VERIFY(animation->nativeRunning());
    QTRY_VERIFY(layout->contentY() > layout->height() * 2 + 20);
    const auto jobStarts = animation->nativeJobStarts();
    QSignalSpy running(animation, &QQuickAbstractAnimation::runningChanged);
    QSignalSpy bands(layout, &MasonryLayout::layoutBandsChanged);
    int anchor = -1;
    qreal phaseBefore = 0;
    qreal phaseAfter = 0;
    qreal capturedPose = 0;
    qreal targetBefore = 0;
    qreal geometryDelta = 0;
    connect(layout, &MasonryLayout::rewrapAboutToBegin, this, [&] {
        // Masonry anchors the first row whose top is visible. The clipped
        // row above it can change height by a physical pixel on reflow.
        // Use the pose captured for this transaction, not a live hit test
        // that may already see the next render-thread tick.
        capturedPose = layout->contentY();
        anchor = -1;
        for (const auto &value : layout->visibleIndexes()) {
            const int index = value.toInt();
            const qreal offset = layout->indexGeometry(index).top() - capturedPose;
            if (offset >= -.001 && offset < layout->height()) {
                anchor = index;
                phaseBefore = offset;
                break;
            }
        }
        targetBefore = animation->to();
    });
    connect(layout, &MasonryLayout::rewrapFinished, this, [&] {
        if (anchor < 0) return;
        phaseAfter = layout->indexGeometry(anchor).top() - layout->contentY();
        geometryDelta = layout->contentY() - capturedPose;
    });
    metadata = metadata.mid(0, 12);
    qreal expectedTarget = 0;
    for (const QSize size : {QSize(160, 960), QSize(960, 160), QSize(640, 640)}) {
        const QRectF oldGeometry = layout->indexGeometry(12);
        const int previousBands = bands.count();
        const qreal guiPoseBeforeStall = layout->contentY();
        // Several transactions can complete before the next GUI event pass or
        // render synchronization. Each must adopt the current-space camera.
        QTest::qSleep(25);
        for (auto &info : metadata) info.imageSize = size;
        decoder->imagesInfoReady(metadata);
        QTRY_VERIFY_WITH_TIMEOUT(bands.count() > previousBands, 500);
        QVERIFY(layout->indexGeometry(12) != oldGeometry);
        QVERIFY2(animation->nativeRunning(),
            "Metadata geometry update cancelled the running native trajectory");
        QVERIFY(anchor >= 12);
        QVERIFY2(capturedPose > guiPoseBeforeStall,
            "Regression did not exercise native motion leading the GUI pose");
        QVERIFY2(qAbs(phaseBefore - phaseAfter) < .001,
            qPrintable(QString("Anchor %1 changed viewport phase from %2 to %3")
                .arg(anchor).arg(phaseBefore).arg(phaseAfter)));
        expectedTarget = qBound<qreal>(0, targetBefore + geometryDelta,
            layout->contentHeight() - layout->height());
        QVERIFY(qAbs(animation->to() - expectedTarget) < .001);
        QCOMPARE(animation->nativeJobStarts(), jobStarts);
        QCOMPARE(running.count(), 0);
    }
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 3000);
    QCOMPARE(animation->nativeJobStarts(), jobStarts);
    QCOMPARE(running.count(), 1);
    QVERIFY(qAbs(layout->contentY() - expectedTarget) < .01);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(50);
    int captions = 0;
    for (auto *leaf : panel->findChildren<QQuickItem *>()) {
        if (!leaf->isVisible() || !leaf->objectName().startsWith("galleryMasonryLabel-")) continue;
        const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
        const qreal dpr = view.devicePixelRatio();
        QVERIFY(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .001);
        QVERIFY(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .001);
        QCOMPARE(leaf->mapToItem(view.contentItem(), {1,0})-origin, QPointF(1,0));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {0,1})-origin, QPointF(0,1));
        ++captions;
    }
    QVERIFY(captions > 0);
    const auto nativeRest = view.grabWindow();
    QVERIFY(nativeRest.save("native-scroll-metadata-rest-175.png"));
    const qreal finalPose = layout->contentY();
    animation->setNativeEnabled(false);
    layout->setContentY(0);
    QTest::qWait(20);
    layout->setContentY(finalPose);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(50);
    const auto reference = view.grabWindow();
    QVERIFY(reference.save("native-scroll-metadata-reference-175.png"));
    QCOMPARE(nativeRest, reference);
}

void MasonryLayoutModesTest::nativeScrollThumbFollowsCameraDuringGuiPause_data() {
    QTest::addColumn<int>("catalogCount");
    QTest::newRow("proportional-thumb") << 200;
    QTest::newRow("minimum-size-thumb") << 1000;
}

void MasonryLayoutModesTest::nativeScrollThumbFollowsCameraDuringGuiPause() {
    QFETCH(int, catalogCount);
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    if (qAbs(view.devicePixelRatio() - 1.75) > .001)
        QSKIP("Requires DPR 1.75");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-scroll-thumb");
    QVERIFY(session->applyExternalCatalog(plainCatalog(catalogCount), 1));
    auto *panel = createPanel(view, session, "nativeThumbSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *bar = panel->findChild<QQuickItem *>("galleryPanelScrollBar");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && bar && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport() && bar->isVisible());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(200);
    auto *thumb = bar->property("contentItem").value<QQuickItem *>();
    QVERIFY(thumb);
    QMutex samplesMutex;
    bool sampling = false;
    int samples = 0;
    qreal firstCamera = 0, lastCamera = 0, firstThumb = 0, lastThumb = 0;
    const auto connection = connect(&view, &QQuickWindow::afterRendering, &view, [&] {
        QMutexLocker lock(&samplesMutex);
        if (!sampling) return;
        auto *cameraNode = QQuickItemPrivate::get(layout->viewport())->itemNodeInstance;
        auto *thumbNode = QQuickItemPrivate::get(thumb)->itemNodeInstance;
        if (!cameraNode || !thumbNode) return;
        const qreal camera = cameraNode->matrix()(1, 3);
        const qreal position = thumbNode->matrix()(1, 3);
        if (!samples) { firstCamera = camera; firstThumb = position; }
        lastCamera = camera; lastThumb = position; ++samples;
    }, Qt::DirectConnection);
    const auto disconnectRender = qScopeGuard([&] { disconnect(connection); });
    animation->setNativeEnabled(true);
    animation->setDuration(600);
    animation->setEasing(QEasingCurve(QEasingCurve::Linear));
    animation->setTo(qMin(layout->height() * 2, layout->contentHeight() - layout->height()));
    animation->retarget();
    QTRY_VERIFY(animation->nativeRunning() && layout->contentY() > 10);
    const qreal size = bar->property("size").toReal();
    if (catalogCount == 1000) QVERIFY(bar->property("visualSize").toReal() > size);
    const qreal scale = bar->property("availableHeight").toReal()
        * (1 - bar->property("visualSize").toReal()) / (1 - size) / layout->contentHeight();
    const qreal logicalBeforePause = layout->contentY();
    { QMutexLocker lock(&samplesMutex); sampling = true; }
    QTest::qSleep(120);
    qreal cameraDelta, thumbDelta;
    {
        QMutexLocker lock(&samplesMutex);
        sampling = false;
        cameraDelta = firstCamera - lastCamera;
        thumbDelta = lastThumb - firstThumb;
    }
    QVERIFY(samples >= 3);
    QVERIFY(cameraDelta * view.devicePixelRatio() > 20);
    const qreal expected = cameraDelta * scale;
    qInfo() << "Native thumb physical delta" << thumbDelta * view.devicePixelRatio()
            << "expected" << expected * view.devicePixelRatio();
    QVERIFY(expected * view.devicePixelRatio() > 1);
    QVERIFY2(qAbs(thumbDelta - expected) * view.devicePixelRatio() < .02,
             "The rendered thumb must follow native camera motion while GUI delivery is paused");
    const QPointF pressPosition(bar->width() / 2, lastThumb + thumb->height() / 2);
    QMouseEvent press(QEvent::MouseButtonPress, pressPosition, pressPosition,
                      Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(bar, &press);
    QVERIFY2(!animation->nativeRunning(), "Pressing the moving thumb must stop the camera before drag handling");
    QVERIFY(!animation->isRunning());
    QVERIFY(layout->contentY() > logicalBeforePause + 10);
    const qreal stopped = layout->contentY();
    QMouseEvent release(QEvent::MouseButtonRelease, pressPosition, pressPosition,
                        Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QCoreApplication::sendEvent(bar, &release);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(80);
    QCOMPARE(layout->contentY(), stopped);
    auto *leaf = bar->findChild<QQuickItem *>("galleryScrollBarHandle");
    QVERIFY(leaf);
    const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
    const auto *alignment = qobject_cast<ZoinGallery::PixelGridAlignment *>(
        qmlAttachedPropertiesObject<ZoinGallery::PixelGridAlignment>(leaf, false));
    QVERIFY(alignment);
    QVERIFY(!bar->property("motionActive").toBool());
    QVERIFY(alignment->isEnabled());
    const QPointF pixels = origin * view.devicePixelRatio();
    QVERIFY2(qAbs(pixels.x() - qRound(pixels.x())) < .001,
             qPrintable(QString("Stopped thumb x=%1 px").arg(pixels.x(), 0, 'f', 6)));
    QVERIFY2(qAbs(pixels.y() - qRound(pixels.y())) < .001,
             qPrintable(QString("Stopped thumb y=%1 px").arg(pixels.y(), 0, 'f', 6)));
    QVERIFY(qAbs(leaf->width() * 1.75 - qRound(leaf->width() * 1.75)) < .001);
    QVERIFY(qAbs(leaf->height() * 1.75 - qRound(leaf->height() * 1.75)) < .001);
    QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
    QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
    const auto nativeRest = view.grabWindow();
    QVERIFY(nativeRest.save(QString("native-scroll-thumb-rest-%1-175.png").arg(catalogCount)));
    const qreal pose = layout->contentY();
    animation->setNativeEnabled(false);
    layout->setContentY(0);
    QTest::qWait(20);
    layout->setContentY(pose);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(80);
    const auto reference = view.grabWindow();
    QVERIFY(reference.save(QString("native-scroll-thumb-reference-%1-175.png").arg(catalogCount)));
    QCOMPARE(nativeRest, reference);
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeHomeEndKeepsItsDeadlineAcrossUnpreparedRows() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-edge-deadline");
    QVERIFY(session->applyExternalCatalog(plainCatalog(802), 1));
    auto *panel = createPanel(view, session, "nativeEdgeSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QTRY_VERIFY(layout->viewport());
    qobject_cast<QQuickItem *>(panel)->forceActiveFocus();
    const qreal maximum = layout->contentHeight() - layout->height();
    QVERIFY(maximum > layout->height() * 8);

    for (const auto key : {Qt::Key_End, Qt::Key_Home}) {
        QElapsedTimer elapsed;
        elapsed.start();
        QTest::keyClick(&view, key);
        QVERIFY(animation->nativeRunning());
        const int endpoint = key == Qt::Key_End ? 801 : 0;
        QVERIFY(layout->metadataDemandIndexes().contains(endpoint));
        QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 350);
        QVERIFY2(elapsed.elapsed() < 350, "Edge scroll waited for intermediate delegates");
        QCOMPARE(session->currentIndex(), endpoint);
        QVERIFY(layout->indexIntersectsViewport(endpoint));
        QVERIFY(qAbs(layout->contentY() - (endpoint ? maximum : 0)) < 1);
    }
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeScrollRetargetKeepsOneJob() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-scroll-retarget");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeScrollSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    QVERIFY(layout);
    view.show();
    QTRY_VERIFY(layout->viewport());
    QTest::qWait(100);
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(animation);
    auto *motion = panel->property("motionController").value<QObject *>();
    QVERIFY(motion);
    const auto restart = [motion] { return QMetaObject::invokeMethod(motion, "restartScroll"); };
    animation->setNativeEnabled(true);
    animation->setDuration(240);
    animation->setEasing(QEasingCurve(QEasingCurve::OutSine));
    QSignalSpy running(animation, &QQuickAbstractAnimation::runningChanged);
    QSignalSpy finished(animation, &QQuickAbstractAnimation::finished);
    animation->setFrom(0);
    animation->setTo(layout->height());
    QVERIFY(restart());
    QTRY_VERIFY(animation->nativeRunning());
    QTRY_VERIFY(layout->contentY() > 20);
    const auto firstPose = layout->contentY();
    animation->setTo(layout->height() * 2);
    QVERIFY(restart());
    QCOMPARE(animation->nativeJobStarts(), quint64(1));
    QCOMPARE(running.count(), 1);
    QTRY_VERIFY(layout->contentY() > firstPose + 20);
    animation->setTo(20.13);
    QVERIFY(restart());
    QCOMPARE(animation->nativeJobStarts(), quint64(1));
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 3000);
    QVERIFY(!animation->nativeRunning());
    QVERIFY(qAbs(layout->contentY() - animation->to()) < .01);
    QCOMPARE(running.count(), 2);
    QCOMPARE(finished.count(), 1);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(50);
    int captions = 0;
    for (auto *leaf : panel->findChildren<QQuickItem *>()) {
        if (!leaf->isVisible() || !leaf->objectName().startsWith("galleryMasonryLabel-")) continue;
        const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
        const auto dpr = view.devicePixelRatio();
        QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .001,
            qPrintable(QString("%1 physical x=%2").arg(leaf->objectName()).arg(origin.x()*dpr)));
        QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .001,
            qPrintable(QString("%1 physical y=%2").arg(leaf->objectName()).arg(origin.y()*dpr)));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {1,0})-origin, QPointF(1,0));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {0,1})-origin, QPointF(0,1));
        ++captions;
    }
    QVERIFY(captions > 0);
    const QImage nativeRest = view.grabWindow();
    QVERIFY(nativeRest.save("native-scroll-retarget-rest-175.png"));
    const qreal finalPose = layout->contentY();
    animation->setNativeEnabled(false);
    layout->setContentY(0);
    QTest::qWait(20);
    layout->setContentY(finalPose);
    ZoinGallery::PixelGridContext::flushWindow(&view);
    QTest::qWait(50);
    const QImage guiReference = view.grabWindow();
    QVERIFY(guiReference.save("native-scroll-retarget-reference-175.png"));
    QCOMPARE(nativeRest, guiReference);
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeScrollInterruptionPreservesPose_data() {
    QTest::addColumn<int>("interruption");
    QTest::newRow("panel-hidden") << 0;
    QTest::newRow("window-hidden") << 1;
    QTest::newRow("scrollbar-detached") << 2;
}

void MasonryLayoutModesTest::nativeScrollInterruptionPreservesPose() {
    QFETCH(int, interruption);
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-interruption");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeInterruptionSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(150);
    animation->setNativeEnabled(true);
    animation->setDuration(800);
    animation->setEasing(QEasingCurve(QEasingCurve::Linear));
    animation->setTo(layout->height() * 2);
    animation->retarget();
    QTRY_VERIFY(animation->nativeRunning() && layout->contentY() > 10);
    const qreal before = layout->contentY();
    // No GUI events: the visible camera advances independently of contentY.
    QTest::qSleep(120);
    if (interruption == 0) panel->setProperty("visible", false);
    else if (interruption == 1) view.hide();
    else animation->setScrollBar(nullptr);
    QVERIFY(!animation->nativeRunning());
    const qreal stopped = layout->contentY();
    qInfo() << "Interrupted camera pose" << before << "->" << stopped;
    QVERIFY2(stopped > before + 10, "Interruption discarded the rendered camera position");
    panel->setProperty("visible", true);
    view.show();
    QTest::qWait(100);
    QCOMPARE(layout->contentY(), stopped);
    animation->setTo(stopped + 100);
    animation->retarget();
    QTRY_VERIFY(animation->nativeRunning());
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 2000);
    QVERIFY(qAbs(layout->contentY() - stopped - 100) < .01);
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeScrollFirstFrameIncludesHandoffTime() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-first-frame");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeFirstFrameSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(200);
    const qreal baseline = QQuickItemPrivate::get(layout->viewport())->itemNodeInstance->matrix()(1,3);
    std::atomic_bool armed{false}, synchronized{false}, captured{false};
    std::atomic<qreal> firstDelta{0};
    const auto before = connect(&view, &QQuickWindow::beforeSynchronizing, &view, [&] {
        if (armed.load()) synchronized = true;
    }, Qt::DirectConnection);
    const auto after = connect(&view, &QQuickWindow::afterRendering, &view, [&] {
        if (!synchronized.load() || captured.load()) return;
        firstDelta = baseline - QQuickItemPrivate::get(layout->viewport())->itemNodeInstance->matrix()(1,3);
        captured = true;
    }, Qt::DirectConnection);
    const auto cleanup = qScopeGuard([&] { disconnect(before); disconnect(after); });
    animation->setNativeEnabled(true);
    animation->setDuration(400);
    animation->setEasing(QEasingCurve(QEasingCurve::Linear));
    animation->setTo(400);
    animation->retarget();
    // The request has been accepted, but GUI synchronization has not run yet.
    QTest::qSleep(50);
    armed = true;
    QTRY_VERIFY(captured.load());
    qInfo() << "First native frame after handoff" << firstDelta.load();
    QVERIFY2(firstDelta.load() >= 40,
        "The first rendered frame restarted the curve instead of accounting for handoff time");
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 1500);
    QVERIFY(qAbs(layout->contentY() - 400) < .01);
    runtime->shutdown();
}

void MasonryLayoutModesTest::masonryNativeDefaultHandlesPanelInput() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-default-input");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeDefaultInputSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(150);
    QVERIFY2(animation->nativeEnabled(), "Masonry must use the verified native path without an opt-in");
    const auto wheel = [&](qreal delta) {
        QVariant handled;
        const bool invoked = QMetaObject::invokeMethod(panel, "handlePanelWheel", Qt::DirectConnection,
            Q_RETURN_ARG(QVariant, handled), Q_ARG(QVariant, QVariant(0.0)),
            Q_ARG(QVariant, QVariant(delta)), Q_ARG(QVariant, QVariant(int(Qt::NoModifier))),
            Q_ARG(QVariant, QVariant(0.0)), Q_ARG(QVariant, QVariant(0.0)));
        return invoked && handled.toBool();
    };
    QVERIFY(wheel(-120));
    QTRY_VERIFY(animation->nativeRunning() && layout->contentY() > 10);
    const auto starts = animation->nativeJobStarts();
    QVERIFY(wheel(-120));
    QVERIFY(wheel(360));
    QCOMPARE(animation->nativeJobStarts(), starts);
    QCOMPARE(animation->to(), qreal(0));
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 1500);
    QVERIFY(qAbs(layout->contentY()) < .01);
    QVERIFY(wheel(-120));
    QTRY_VERIFY(animation->nativeRunning());
    QVERIFY(QMetaObject::invokeMethod(panel, "setPanelContentY", Qt::DirectConnection,
        Q_ARG(QVariant, QVariant(300.0)), Q_ARG(QVariant, QVariant(true))));
    QVERIFY(!animation->nativeRunning() && !animation->isRunning());
    QCOMPARE(layout->contentY(), qreal(300));
    QTest::qWait(100);
    QCOMPARE(layout->contentY(), qreal(300));
    panel->setProperty("presentationMode", "grid");
    QTRY_COMPARE(layout->presentationMode(), MasonryLayout::Grid);
    QVERIFY(wheel(-120));
    QVERIFY(animation->isRunning() && !animation->nativeRunning());
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 1500);
    runtime->shutdown();
}

void MasonryLayoutModesTest::masonryResizePreservesFirstFullyVisibleRow_data() {
    QTest::addColumn<bool>("cursorOnAnchor");
    QTest::newRow("cursor-offscreen") << false;
    QTest::newRow("cursor-on-anchor") << true;
}

void MasonryLayoutModesTest::masonryResizePreservesFirstFullyVisibleRow() {
    QFETCH(bool, cursorOnAnchor);
    QQuickView view;
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("masonry-resize-anchor");
    auto catalog = prefixedCatalog("masonry-resize-anchor", 802);
    QList<ImageInfo> metadata;
    for (int index = 0; index < catalog.size(); ++index) {
        auto entry = catalog[index].toMap();
        entry["isImage"] = true;
        catalog[index] = entry;
        ImageInfo info;
        info.path = QFileInfo(entry.value("localPath").toString()).absoluteFilePath();
        info.requestNamespace = session->sessionId();
        info.imageSize = index % 3 == 0 ? QSize(600, 900)
            : index % 3 == 1 ? QSize(1200, 800) : QSize(1600, 600);
        info.isCached = true;
        metadata.append(info);
    }
    QVERIFY(session->applyExternalCatalog(catalog, 1, {
        {"metadataDeferred", true}, {"currentPath", "/masonry-resize-anchor"}}));
    auto *panel = createPanel(view, session, "masonryResizeAnchorSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("height", 760);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    QVERIFY(layout);
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    auto *decoder = runtime->findChild<DecodeManager *>();
    QVERIFY(decoder);
    decoder->imagesInfoReady(metadata);
    QTest::qWait(250);
    const qreal dpr = view.devicePixelRatio();
    layout->setContentY(layout->indexGeometry(180).top() + 25 / dpr);
    int anchor = -1;
    for (const auto &value : layout->visibleIndexes()) {
        const int index = value.toInt();
        if (layout->indexGeometry(index).top() >= layout->contentY()) {
            anchor = index;
            break;
        }
    }
    QVERIFY(anchor > 0);
    const qreal offset = layout->indexGeometry(anchor).top() - layout->contentY();
    QVERIFY(offset > 0 && offset < layout->height());
    if (cursorOnAnchor) {
        session->setCurrentIndex(anchor);
        QTRY_VERIFY(!panel->property("panelScrollAnimationRunning").toBool());
    }
    session->setPanelScrollOffset(layout->contentY());
    const qreal baseline = layout->indexGeometry(anchor).top() - layout->contentY();
    QVERIFY(qAbs(baseline - offset) < 1 / dpr);
    for (const int width : {1040, 380, 880, 640}) {
        panel->setProperty("width", width);
        QTest::qWait(80);
        const qreal actual = layout->indexGeometry(anchor).top() - layout->contentY();
        QVERIFY2(qAbs(actual - baseline) <= 1 / dpr,
                 qPrintable(QStringLiteral("width=%1 anchor=%2 expectedY=%3 actualY=%4")
                                .arg(width).arg(anchor).arg(baseline).arg(actual)));
        int leaves = 0;
        for (auto *leaf : layout->viewport()->findChildren<QQuickItem *>()) {
            if (!visibleInScene(leaf)
                || !(leaf->inherits("QQuickText") || leaf->inherits("QQuickImage")))
                continue;
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF{});
            QVERIFY(!leaf->objectName().isEmpty());
            for (const qreal coordinate : {origin.x(), origin.y()})
                QVERIFY2(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < .01,
                         qPrintable(QStringLiteral("%1 physical coordinate=%2")
                                        .arg(leaf->objectName()).arg(coordinate * dpr)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
            ++leaves;
        }
        QVERIFY(leaves > 0);
        QVERIFY(view.grabWindow().save(QStringLiteral("masonry-resize-anchor-%1-%2.png")
                                          .arg(cursorOnAnchor).arg(width)));
    }
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeMasonryWheelHidesStaleGeometryAt175Percent() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    if (view.devicePixelRatio() != 1.75)
        QSKIP("Requires DPR 1.75");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("stale-wheel-tile");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "staleWheelSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QVERIFY(layout->viewport());

    layout->setContentY(layout->height() * 1.5);
    const auto visible = layout->visibleIndexes();
    QVERIFY(!visible.isEmpty());
    const int index = visible.last().toInt();
    auto *stale = qobject_cast<GalleryDelegateItem *>(layout->itemForIndex(index));
    QVERIFY(stale);
    const QRectF expected = layout->indexGeometry(index);
    QVERIFY(expected.top() > layout->height() + 120);
    layout->setContentY(0);
    QCOMPARE(layout->itemForIndex(index), stale);
    QVERIFY(!stale->sceneVisible());

    // Model the retained delegate after a rewrap moves its row away. The
    // visible layout commits new rows while this offscreen slot keeps its
    // old geometry until it is reused.
    const qreal dpr = view.devicePixelRatio();
    const QRectF old(45 / dpr, 350 / dpr, 80 / dpr, 50 / dpr);
    stale->setGeometry(old, false, false);
    stale->setZ(1000);
    QQmlComponent markerComponent(view.engine());
    markerComponent.setData("import QtQuick\nRectangle { "
                            "objectName: \"staleTileMarker\"; color: \"#ff00ec\" }", {});
    QVERIFY2(markerComponent.isReady(), qPrintable(markerComponent.errorString()));
    auto *marker = qobject_cast<QQuickItem *>(markerComponent.create());
    QVERIFY(marker);
    marker->setParent(stale);
    marker->setParentItem(stale);
    marker->setSize(old.size());
    const QPointF origin = marker->mapToItem(view.contentItem(), QPointF{});
    for (const qreal coordinate : {origin.x(), origin.y()})
        QVERIFY(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < .001);
    QCOMPARE(marker->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
    QCOMPARE(marker->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
    const auto markerPixels = [](const QImage &frame) {
        int pixels = 0;
        const auto rgb = frame.convertToFormat(QImage::Format_RGB32);
        for (int y = 0; y < rgb.height(); ++y) {
            const auto *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
            pixels += std::count(line, line + rgb.width(), qRgb(255, 0, 236));
        }
        return pixels;
    };
    const QImage resting = view.grabWindow();
    QVERIFY(!resting.isNull());
    QCOMPARE(markerPixels(resting), 0);
    animation->setFrom(0);
    animation->setTo(80);
    animation->setDuration(700);
    animation->retarget();
    QTRY_VERIFY(animation->nativeRunning() && layout->contentY() > 1);
    const QImage moving = view.grabWindow();
    QVERIFY(animation->nativeRunning());
    QVERIFY(!moving.isNull());
    QVERIFY(moving.save("masonry-wheel-stale-tile-175.png"));
    QCOMPARE(markerPixels(moving), 0);
    QTRY_VERIFY(!animation->isRunning());
    QVERIFY(qAbs(layout->contentY() - 80) < .01);
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeMasonryPageRepeatSurvivesRewrap() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("page-repeat-rewrap");
    auto catalog = prefixedCatalog("page-repeat-rewrap", 240);
    QList<ImageInfo> metadata;
    for (int i = 0; i < catalog.size(); ++i) {
        auto entry = catalog[i].toMap();
        entry["isImage"] = true;
        catalog[i] = entry;
        ImageInfo info;
        info.path = QFileInfo(entry.value("localPath").toString()).absoluteFilePath();
        info.requestNamespace = session->sessionId();
        info.imageSize = QSize(640, 640);
        info.isCached = true;
        metadata.append(info);
    }
    QVERIFY(session->applyExternalCatalog(catalog, 1, {{"metadataDeferred", true}}));
    auto *panel = createPanel(view, session, "pageRepeatRewrapSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    auto *decoder = runtime->findChild<DecodeManager *>();
    QVERIFY(decoder);
    decoder->imagesInfoReady(metadata);
    QTest::qWait(400);
    qobject_cast<QQuickItem *>(panel)->forceActiveFocus();
    const auto press = [&](bool repeat) {
        QKeyEvent event(QEvent::KeyPress, Qt::Key_PageDown,
                        Qt::NoModifier, {}, repeat);
        QCoreApplication::sendEvent(&view, &event);
    };
    press(false);
    press(true);
    QVERIFY(animation->nativeRunning());
    const auto starts = animation->nativeJobStarts();
    const int target = session->currentIndex();
    const qreal targetInset = layout->indexGeometry(target).top() - animation->to();
    QSignalSpy bands(layout, &MasonryLayout::layoutBandsChanged);
    metadata = metadata.mid(0, 12);
    for (auto &info : metadata) info.imageSize = QSize(160, 960);
    decoder->imagesInfoReady(metadata);
    QTRY_VERIFY_WITH_TIMEOUT(!bands.isEmpty(), 500);
    QVERIFY(animation->nativeRunning());
    QCOMPARE(animation->nativeJobStarts(), starts);
    QVERIFY(qAbs(layout->indexGeometry(target).top() - animation->to() - targetInset) < 1);
    const qreal rebasedTarget = animation->to();
    press(true);
    QVERIFY(session->currentIndex() > target);
    QVERIFY(animation->to() > rebasedTarget);
    for (int repeat = 0; repeat < 30; ++repeat) press(true);
    QCOMPARE(session->currentIndex(), catalog.size() - 1);
    const qreal lastTarget = animation->to();
    QVERIFY(lastTarget - layout->contentY() > layout->height() * 2);
    qreal lastPose = layout->contentY();
    qreal largestStep = 0;
    const auto poseChanges = connect(layout, &MasonryLayout::contentYChanged, this, [&] {
        const qreal pose = layout->contentY();
        largestStep = qMax(largestStep, qAbs(pose - lastPose));
        lastPose = pose;
    });
    const auto disconnectPoseChanges = qScopeGuard([&] { disconnect(poseChanges); });
    QKeyEvent release(QEvent::KeyRelease, Qt::Key_PageDown, Qt::NoModifier);
    QCoreApplication::sendEvent(&view, &release);
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 3500);
    QVERIFY2(largestStep < layout->height(),
             qPrintable(QStringLiteral("Largest page landing step was %1 logical pixels")
                            .arg(largestStep)));
    QVERIFY(qAbs(layout->contentY() - lastTarget) < 1);
    QVERIFY(layout->indexIntersectsViewport(session->currentIndex()));
    runtime->shutdown();
}

void MasonryLayoutModesTest::preciseAnimationClockPreservesQtTimeline() {
    static double sample = 0;
    static bool available = true;
    const auto read = +[](double *milliseconds) {
        *milliseconds = sample;
        return available;
    };
    F4AnimationClockInterface api{1, sizeof(F4AnimationClockInterface), read};
    GalleryAnimationClock clock(160);
    QCOMPARE(clock.deltaSeconds(6, &api), .006); // first sample establishes a domain
    sample = 6.25;
    QCOMPARE(clock.deltaSeconds(6, &api), .00625);
    sample = 12.5;
    QCOMPARE(clock.deltaSeconds(7, &api), .00625);
    available = false;
    QCOMPARE(clock.deltaSeconds(7, &api), .007);
    available = true;
    sample = 1000;
    QCOMPARE(clock.deltaSeconds(6, &api), .006); // no catch-up after an unavailable clock
    sample = 1006.25;
    QCOMPARE(clock.deltaSeconds(6, &api), .00625);
    sample = 0;
    QCOMPARE(clock.deltaSeconds(6, &api), .006); // driver restart
    sample = std::numeric_limits<double>::quiet_NaN();
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    sample = std::numeric_limits<double>::infinity();
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    sample = -1;
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    api.version = 2;
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    api.version = 1;
    api.size = 0;
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    api.size = sizeof(api);
    api.sample = nullptr;
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    QCOMPARE(clock.deltaSeconds(6, nullptr), .00625);
    QCOMPARE(clock.deltaSeconds(-1, nullptr), 0.0);
    api.sample = read;
    sample = 100;
    clock.deltaSeconds(6, &api);
    clock.reset();
    sample = 10000;
    QCOMPARE(clock.deltaSeconds(6, &api), .006);
    auto replacement = api;
    sample = 20000;
    QCOMPARE(clock.deltaSeconds(6, &replacement), .006);
}

void MasonryLayoutModesTest::stockAnimationClockRestoresFractionalTicks() {
    for (int hz : {60, 120, 144, 160, 240}) {
        GalleryAnimationClock clock(hz);
        for (int phase : {0, 1, 3, 7}) {
            clock.reset();
            int previous = phase * 1000 / hz;
            for (int tick = 1; tick <= hz; ++tick) {
                const int now = (phase + tick) * 1000 / hz;
                QCOMPARE(clock.deltaSeconds(now - previous, nullptr), 1.0 / hz);
                previous = now;
            }
        }
    }

    GalleryAnimationClock clock(160);
    QCOMPARE(clock.deltaSeconds(6, nullptr), .00625);
    QCOMPARE(clock.deltaSeconds(0, nullptr), 0.0);
    QCOMPARE(clock.deltaSeconds(13, nullptr), .013);
    QCOMPARE(clock.deltaSeconds(1, nullptr), .001);
    QCOMPARE(clock.deltaSeconds(100, nullptr), .1);
    clock.reset();
    qreal elapsed = 0;
    for (int i = 1; i <= 1000; ++i) {
        elapsed += clock.deltaSeconds(6, nullptr);
        QVERIFY(qAbs(elapsed - i * .006) < .001);
    }
    clock.reset();
    QCOMPARE(clock.deltaSeconds(6, nullptr), .00625);
    QCOMPARE(GalleryAnimationClock().deltaSeconds(6, nullptr), .006);
}

void MasonryLayoutModesTest::renderJobRegistrationFinishedAtFirstSync() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("registration-sync");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "registrationSyncSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(150);
    std::atomic<int> pending{-1};
    std::atomic_bool separateRenderThread{false};
    const auto connection = connect(&view, &QQuickWindow::afterSynchronizing, &view, [&] {
        if (pending.load() != -1) return;
        if (auto *timer = QQmlAnimationTimer::instance(false);
            timer && (timer->hasStartAnimationPending() || timer->runningAnimationCount() > 0))
        {
            separateRenderThread.store(QThread::currentThread() != view.thread());
            pending.store(timer->hasStartAnimationPending() ? 1 : 0);
        }
    }, Qt::DirectConnection);
    const auto disconnectSync = qScopeGuard([&] { disconnect(connection); });
    animation->setNativeEnabled(true);
    animation->setDuration(400);
    animation->setTo(400);
    animation->restart();
    QVERIFY(animation->nativeRunning());
    QTRY_VERIFY(pending.load() >= 0);
    animation->stop();
    if (separateRenderThread.load()) QCOMPARE(pending.load(), 0);
}

void MasonryLayoutModesTest::genericAnimatorCompletesAcrossRestarts() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    QQmlComponent component(view.engine());
    component.setData(R"(
import QtQuick
Rectangle {
    objectName: "registrationAnimationRoot"
    width: 640; height: 360; color: "black"
    Rectangle {
        id: square
        objectName: "registrationAnimatedSquare"
        x: 40; y: 40; width: 80; height: 80; color: "white"
    }
    OpacityAnimator {
        objectName: "registrationOpacityAnimator"
        target: square
        from: 1; to: 0.25; duration: 1000
    }
}
)", QUrl());
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    auto *root = qobject_cast<QQuickItem *>(component.create());
    QVERIFY(root);
    view.setContent(QUrl(), &component, root);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    auto *square = root->findChild<QQuickItem *>("registrationAnimatedSquare");
    auto *animation = root->findChild<QObject *>("registrationOpacityAnimator");
    QVERIFY(square && animation);
    for (auto *item : {root, square}) {
        const auto origin = item->mapToScene(QPointF());
        const auto dpr = view.devicePixelRatio();
        QVERIFY(qAbs(origin.x()*dpr - qRound(origin.x()*dpr)) < .001);
        QVERIFY(qAbs(origin.y()*dpr - qRound(origin.y()*dpr)) < .001);
        QVERIFY(qAbs(item->width()*dpr - qRound(item->width()*dpr)) < .001);
        QVERIFY(qAbs(item->height()*dpr - qRound(item->height()*dpr)) < .001);
        QCOMPARE(item->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(item->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
    }
    for (int cycle = 0; cycle < 3; ++cycle) {
        square->setOpacity(1);
        QVERIFY(animation->setProperty("duration", 1000));
        QVERIFY(animation->setProperty("running", true));
        QTest::qWait(80);
        QVERIFY(animation->setProperty("running", false));
        QVERIFY(!animation->property("running").toBool());
        QVERIFY(animation->setProperty("duration", 80));
        QVERIFY(animation->setProperty("running", true));
        QTRY_VERIFY_WITH_TIMEOUT(!animation->property("running").toBool(), 1000);
        QVERIFY(qAbs(square->opacity() - .25) < .001);
    }
    const auto rendered = view.grabWindow();
    QVERIFY(!rendered.isNull());
    const auto sample = square->mapToScene(QPointF(40, 40))*view.devicePixelRatio();
    const auto color = rendered.pixelColor(qRound(sample.x()), qRound(sample.y()));
    QVERIFY(color.red() > 30 && color.red() < 240);
    QVERIFY(rendered.save("generic-animator-registration-175.png"));
}

void MasonryLayoutModesTest::nativeIdenticalRetargetKeepsDeadline() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("identical-retarget");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "identicalRetargetSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(150);
    animation->setNativeEnabled(true);
    animation->setDuration(200);
    animation->setEasing(QEasingCurve::OutSine);
    animation->setTo(400);
    animation->restart();
    QVERIFY(animation->nativeRunning());
    QElapsedTimer elapsed;
    elapsed.start();
    while (animation->nativeRunning() && elapsed.elapsed() < 600) {
        QTest::qWait(30);
        if (animation->nativeRunning()) animation->retarget();
    }
    qInfo() << "Identical target completion milliseconds" << elapsed.elapsed();
    QVERIFY2(!animation->nativeRunning(), "Identical requests must not postpone completion");
    QVERIFY(elapsed.elapsed() < 400);
    QVERIFY(qAbs(layout->contentY() - 400) < .01);

    // A genuinely changed duration must still retarget an identical destination.
    layout->setContentY(0);
    animation->setDuration(1000);
    animation->setTo(400);
    animation->restart();
    QTest::qWait(50);
    animation->setDuration(100);
    animation->retarget();
    QTRY_VERIFY_WITH_TIMEOUT(!animation->nativeRunning(), 300);
    QVERIFY(qAbs(layout->contentY() - 400) < .01);
}

void MasonryLayoutModesTest::nativeFiniteMotionUsesPreciseClock() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-finite-precise");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeFinitePreciseSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(150);
    animation->setNativeEnabled(true);
    animation->setDuration(1000);
    animation->setEasing(QEasingCurve::Linear);
    animation->setTo(500);
    animation->restart();
    QTRY_VERIFY(animation->nativeRunning() && layout->contentY() > 5);
    QMutex mutex;
    QList<qreal> positions;
    bool threaded = false;
    const auto rendered = connect(&view, &QQuickWindow::afterRendering, &view, [&] {
        QMutexLocker lock(&mutex);
        threaded = QThread::currentThread() != view.thread();
        auto *node = QQuickItemPrivate::get(layout->viewport())->itemNodeInstance;
        if (node && positions.size() < 128) positions.append(node->matrix()(1,3));
    }, Qt::DirectConnection);
    const auto disconnectRender = qScopeGuard([&] { disconnect(rendered); });
    QTest::qSleep(120);
    QList<qreal> captured;
    bool separateRenderThread;
    { QMutexLocker lock(&mutex); captured = positions; separateRenderThread = threaded; }
    animation->stop();
    if (!separateRenderThread)
        QSKIP("Requires a render thread that can animate during a GUI pause");
    QVERIFY(captured.size() >= 6);
    const qreal expected = 500 / QGuiApplication::primaryScreen()->refreshRate();
    qreal worst = 0;
    for (int i = 3; i < captured.size(); ++i)
        worst = qMax(worst, qAbs(captured[i-1] - captured[i] - expected));
    qInfo() << "Finite camera step error logical pixels" << worst << "expected step" << expected;
    QVERIFY2(worst < .02, "Finite motion must preserve Qt's fractional VSync tick");
}

void MasonryLayoutModesTest::nativeContinuousMotionSurvivesGuiPause() {
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-continuous");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeContinuousSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(layout && animation);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(150);
    const auto drive = [&](qreal velocity) {
        bool accepted = false;
        const bool invoked = QMetaObject::invokeMethod(animation, "setContinuousVelocity",
            Qt::DirectConnection, Q_RETURN_ARG(bool, accepted), Q_ARG(qreal, velocity));
        return invoked && accepted;
    };
    QVERIFY(drive(300));
    QTRY_VERIFY(animation->nativeRunning() && layout->contentY() > 10);
    const auto starts = animation->nativeJobStarts();
    QVERIFY(drive(300));
    QCOMPARE(animation->nativeJobStarts(), starts);
    QMutex renderMutex;
    bool sampling = true;
    int renderedFrames = 0;
    qreal firstY = 0, lastY = 0;
    const auto rendered = connect(&view, &QQuickWindow::afterRendering, &view, [&] {
        QMutexLocker lock(&renderMutex);
        if (!sampling) return;
        auto *node = QQuickItemPrivate::get(layout->viewport())->itemNodeInstance;
        if (!node) return;
        if (!renderedFrames) firstY = node->matrix()(1,3);
        lastY = node->matrix()(1,3);
        ++renderedFrames;
    }, Qt::DirectConnection);
    const auto disconnectRender = qScopeGuard([&] { disconnect(rendered); });
    const qreal before = layout->contentY();
    QTest::qSleep(120);
    {
        QMutexLocker lock(&renderMutex);
        sampling = false;
        QVERIFY(renderedFrames >= 3);
        QVERIFY2(firstY - lastY > 25,
            "Continuous camera updates must reach rendered frames during a GUI pause");
    }
    QCOMPARE(layout->contentY(), before);
    animation->stop();
    const qreal stopped = layout->contentY();
    qInfo() << "Continuous native movement during GUI pause" << stopped-before;
    QVERIFY(stopped-before > 25 && stopped-before < 65);
    QVERIFY(!animation->nativeRunning());
    QTest::qWait(80);
    QCOMPARE(layout->contentY(), stopped);
    QVERIFY(drive(-300));
    QTRY_VERIFY(layout->contentY() < stopped - 10);
    animation->stop();
    const qreal maximum = layout->contentHeight() - layout->height();
    layout->setContentY(maximum - 10);
    QVERIFY(drive(300));
    QTest::qWait(150);
    animation->stop();
    QVERIFY(qAbs(layout->contentY() - maximum) < .01);
    layout->setContentY(0);
    auto *scroll = panel->findChild<QObject *>("galleryMouseAutoScrollController");
    QVERIFY(scroll);
    QQmlPropertyMap pointer;
    pointer.insert("mouseX", 100.0);
    pointer.insert("mouseY", 100.0);
    const QVariant originalPointer = scroll->property("pointerSource");
    const auto restorePointer = qScopeGuard([&] {
        QMetaObject::invokeMethod(scroll, "end");
        scroll->setProperty("pointerSource", originalPointer);
    });
    QVERIFY(scroll->setProperty("pointerSource", QVariant::fromValue<QObject *>(&pointer)));
    QVERIFY(QMetaObject::invokeMethod(scroll, "start"));
    QVERIFY(!scroll->property("animationRunning").toBool());
    scroll->setProperty("scrollExtent", 320);
    pointer.insert("mouseY", 180.0);
    QVERIFY(QMetaObject::invokeMethod(scroll, "updatePointerMotion"));
    QVERIFY2(animation->continuousRunning(), "The middle gesture still drives GUI frame ticks");
    QTRY_VERIFY(layout->contentY() > 10);
    const qreal gestureBefore = layout->contentY();
    QTest::qSleep(80);
    QVERIFY(QMetaObject::invokeMethod(scroll, "end"));
    QVERIFY(layout->contentY() > gestureBefore + 10);
    QVERIFY(!animation->continuousRunning());
    pointer.insert("mouseY", 100.0);
    QVERIFY(QMetaObject::invokeMethod(scroll, "start"));
    QVERIFY(!scroll->property("animationRunning").toBool());
    const qreal neutral = layout->contentY();
    QTest::qWait(60);
    QCOMPARE(layout->contentY(), neutral);
    pointer.insert("mouseY", 180.0);
    QVERIFY(QMetaObject::invokeMethod(scroll, "updatePointerMotion"));
    QVERIFY(animation->continuousRunning());
    QVariant handled;
    QVERIFY(QMetaObject::invokeMethod(panel, "handlePanelWheel", Qt::DirectConnection,
        Q_RETURN_ARG(QVariant, handled), Q_ARG(QVariant, QVariant(0.0)),
        Q_ARG(QVariant, QVariant(-120.0)), Q_ARG(QVariant, QVariant(int(Qt::NoModifier))),
        Q_ARG(QVariant, QVariant(0.0)), Q_ARG(QVariant, QVariant(0.0))));
    QVERIFY(handled.toBool());
    QVERIFY(!scroll->property("scrollingMode").toBool());
    QVERIFY(!animation->continuousRunning());
    animation->stop();
    panel->setProperty("presentationMode", "grid");
    QTRY_COMPARE(layout->presentationMode(), MasonryLayout::Grid);
    QVERIFY(!drive(300));
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeContinuousWindowSuspensionStopsMotion_data() {
    QTest::addColumn<bool>("gesture");
    QTest::addColumn<bool>("minimize");
    QTest::newRow("direct-hide") << false << false;
    QTest::newRow("direct-minimize") << false << true;
    QTest::newRow("gesture-hide") << true << false;
    QTest::newRow("gesture-minimize") << true << true;
}

void MasonryLayoutModesTest::nativeContinuousWindowSuspensionStopsMotion() {
    QFETCH(bool, gesture);
    QFETCH(bool, minimize);
    QQuickView view;
    if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
        QSKIP("Requires the native animator");
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("continuous-window-suspension");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "continuousWindowSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    panel->setProperty("devicePixelRatio", view.devicePixelRatio());
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    auto *scroll = panel->findChild<QObject *>("galleryMouseAutoScrollController");
    QVERIFY(layout && animation && scroll);
    QQmlPropertyMap pointer;
    const QVariant originalPointer = scroll->property("pointerSource");
    const auto restore = qScopeGuard([&] {
        QMetaObject::invokeMethod(scroll, "end");
        scroll->setProperty("pointerSource", originalPointer);
    });
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(100);
    if (gesture) {
        pointer.insert("mouseX", 100.0); pointer.insert("mouseY", 100.0);
        scroll->setProperty("scrollExtent", 320);
        scroll->setProperty("pointerSource", QVariant::fromValue<QObject *>(&pointer));
        QVERIFY(QMetaObject::invokeMethod(scroll, "start"));
        pointer.insert("mouseY", 180.0);
        QVERIFY(QMetaObject::invokeMethod(scroll, "updatePointerMotion"));
    } else {
        QVERIFY(animation->setContinuousVelocity(300));
    }
    QTRY_VERIFY(animation->continuousRunning() && layout->contentY() > 10);
    const qreal before = layout->contentY();
    if (minimize) view.showMinimized();
    else view.hide();
    QTRY_VERIFY_WITH_TIMEOUT(!animation->continuousRunning(), 1500);
    if (gesture) QVERIFY2(!scroll->property("scrollingMode").toBool(),
        "Window suppression left the middle gesture armed");
    QVERIFY(!animation->setContinuousVelocity(300));
    const qreal stopped = layout->contentY();
    QVERIFY(stopped >= before - .01);
    QTest::qWait(150);
    QCOMPARE(layout->contentY(), stopped);
    view.showNormal();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTest::qWait(150);
    QCOMPARE(layout->contentY(), stopped);
    QVERIFY(!animation->isRunning());
    int leaves = 0;
    const qreal dpr = view.devicePixelRatio();
    for (auto *leaf : layout->viewport()->findChildren<QQuickItem *>()) {
        if (!visibleInScene(leaf) || !(leaf->inherits("QQuickText") || leaf->inherits("QQuickImage")))
            continue;
        QVERIFY(!leaf->objectName().isEmpty());
        const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
        QVERIFY2(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .01,
            qPrintable(QString("%1 restored physical x %2").arg(leaf->objectName()).arg(origin.x()*dpr)));
        QVERIFY2(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .01,
            qPrintable(QString("%1 restored physical y %2").arg(leaf->objectName()).arg(origin.y()*dpr)));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {1,0})-origin, QPointF(1,0));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {0,1})-origin, QPointF(0,1));
        ++leaves;
    }
    QVERIFY(leaves > 0);
    const QImage restored = view.grabWindow();
    animation->setNativeEnabled(false);
    layout->setContentY(stopped + 1);
    layout->setContentY(stopped);
    QTest::qWait(50);
    QCOMPARE(view.grabWindow(), restored);
    QVERIFY(restored.save(QString("continuous-window-%1-%2-175.png")
        .arg(gesture ? "gesture" : "direct", minimize ? "minimize" : "hide")));
    animation->setNativeEnabled(true);
    QVERIFY(animation->setContinuousVelocity(300));
    QTRY_VERIFY(layout->contentY() > stopped + 10);
    animation->stopContinuous();
    runtime->shutdown();
}

void MasonryLayoutModesTest::nativeScrollStopsAndFallsBack() {
    QQuickView view;
    ZoinGallery::RuntimeOptions options;
    options.persistentCache = false;
    auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
    auto *session = runtime->createExternalSession("native-scroll-stop");
    QVERIFY(session->applyExternalCatalog(plainCatalog(200), 1));
    auto *panel = createPanel(view, session, "nativeScrollStopSession", "masonry");
    QVERIFY(panel);
    panel->setProperty("animateLayoutChanges", false);
    auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
    QVERIFY(layout);
    view.show(); QTRY_VERIFY(layout->viewport());
    QTRY_VERIFY(!panel->property("pathViewportPlacementPending").toBool());
    QTest::qWait(100);
    auto *animation = panel->findChild<GalleryScrollAnimation *>("galleryPanelScrollAnimation");
    QVERIFY(animation);
    animation->setNativeEnabled(false);
    animation->setDuration(150); animation->setTo(100);
    // The disabled/native-ineligible path remains an ordinary GUI animation.
    animation->retarget();
    QVERIFY(!animation->nativeRunning());
    QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 1500);
    QVERIFY(qAbs(layout->contentY()-100) < .01);
    if (view.rendererInterface()->graphicsApi() != QSGRendererInterface::Software) {
        animation->setNativeEnabled(true);
        animation->setTo(layout->height()); animation->retarget();
        QTRY_VERIFY(animation->nativeRunning());
        QTRY_VERIFY(layout->contentY() > 120);
        // Let native motion advance while GUI bookkeeping is stalled, as it
        // can during collection or layout work, then stop before queued sync.
        QTest::qSleep(25);
        animation->stop();
        QVERIFY(!animation->nativeRunning());
        const qreal stopped = layout->contentY();
        QTest::qWait(100);
        QCOMPARE(layout->contentY(), stopped);
        animation->setTo(layout->height()*2); animation->retarget();
        QTRY_VERIFY(animation->nativeRunning());
        view.resize(view.width()+20, view.height()+20);
        QTRY_VERIFY(!animation->nativeRunning());
        QVERIFY(!animation->isRunning());
        animation->setTo(layout->height()*2); animation->retarget();
        QTRY_VERIFY(animation->nativeRunning());
        panel->setProperty("presentationMode", "grid");
        QTRY_VERIFY(!animation->nativeRunning());
        QVERIFY(!animation->isRunning());
        const auto starts = animation->nativeJobStarts();
        animation->setFrom(layout->contentY());
        animation->setTo(layout->contentY()+100); animation->retarget();
        QVERIFY(!animation->nativeRunning());
        QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 1500);
        QCOMPARE(animation->nativeJobStarts(), starts);
        panel->setProperty("presentationMode", "masonry");
        QTRY_COMPARE(layout->presentationMode(), MasonryLayout::Masonry);
        animation->setTo(layout->height()); animation->retarget();
        QTRY_VERIFY(animation->nativeRunning());
        QVERIFY(session->applyExternalCatalog(plainCatalog(4), 2));
        QTRY_VERIFY(!animation->nativeRunning());
        QVERIFY(!animation->isRunning());
        const auto replacementPose = layout->contentY();
        QTest::qWait(100);
        QCOMPARE(layout->contentY(), replacementPose);
    } else {
        animation->setNativeEnabled(true);
        animation->setFrom(layout->contentY());
        animation->setTo(200);
        animation->retarget();
        QVERIFY(!animation->nativeRunning());
        QTRY_VERIFY_WITH_TIMEOUT(!animation->isRunning(), 1500);
        QVERIFY(qAbs(layout->contentY()-200) < .01);
    }
    runtime->shutdown();
}

void MasonryLayoutModesTest::hitTestingUsesCommittedViewportCamera() {
        QQuickView view;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        auto *session = runtime->createExternalSession("camera-hit-test");
        QVERIFY(session->applyExternalCatalog(plainCatalog(96), 1));
        auto *panel = createPanel(view, session, "cameraHitSession", "masonry");
        QVERIFY(panel);
        panel->setProperty("animateLayoutChanges", false);
        panel->setProperty("devicePixelRatio", view.devicePixelRatio());
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        view.show();
        QTRY_VERIFY(layout->viewport());
        layout->setContentY(0);
        QTest::qWait(100);
        auto state = std::make_shared<GalleryViewportMotionState>();
        layout->setViewportMotionState(state);
        auto *scope = qobject_cast<ZoinGallery::PixelGridScope *>(layout->viewport());
        QVERIFY(scope);
        const QRectF coverageWindow(0, layout->height(), layout->width(), layout->height());
        const auto coverageCandidates = layout->viewportMotionCandidates(coverageWindow);
        QVERIFY(!coverageCandidates.isEmpty());
        QVERIFY(coverageCandidates.size() < 96);
        for (int index = 0; index < 96; ++index)
            QCOMPARE(coverageCandidates.contains(index),
                layout->indexGeometry(index).intersects(coverageWindow));
        for (const int index : {24, 40, 16}) {
            const QRectF geometry = layout->indexGeometry(index);
            QVERIFY(geometry.height() > 0);
            const qreal cameraY = geometry.center().y() - layout->height() / 2;
            QVERIFY(cameraY > 0);
            const QPointF logicalPoint = scope->mapToItem(layout, geometry.center());
            const QPointF point = logicalPoint - QPointF(0,
                cameraY + scope->appliedMotionOffset().y());
            const int ordinaryIndex = layout->indexAtViewport(point.x(), point.y());
            QVERIFY(ordinaryIndex != index);
            state->contentY.store(cameraY);
            state->active.store(true);
            QCOMPARE(layout->viewportMotionCandidates(coverageWindow), coverageCandidates);
            QCOMPARE(layout->contentY(), 0);
            QCOMPARE(layout->indexAtViewport(point.x(), point.y()), index);
            QCOMPARE(layout->indexesInViewportRect(point.x() - 1,
                point.y() - 1, 2, 2), QVariantList{index});
            state->active.store(false);
            QCOMPARE(layout->indexAtViewport(point.x(), point.y()), ordinaryIndex);
        }
        layout->setViewportMotionState({});
        runtime->shutdown();
    }

void verifyNativeViewportCamera(bool includeSvg) {
        QQuickView view;
        if (qAbs(view.devicePixelRatio() - 1.75) > .001)
            QSKIP("Run this regression with QT_SCALE_FACTOR=1.75");
        if (view.rendererInterface()->graphicsApi() == QSGRendererInterface::Software)
            QSKIP("Native subtree culling requires a hardware renderer");
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(view.engine(), options);
        view.engine()->addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        QTemporaryDir svgDirectory;
        QVERIFY(svgDirectory.isValid());
        const QString svgPath = svgDirectory.filePath("camera.svg");
        QFile svgFile(svgPath);
        QVERIFY(svgFile.open(QIODevice::WriteOnly));
        svgFile.write(R"SVG(<svg xmlns="http://www.w3.org/2000/svg" width="160" height="160"><rect width="160" height="160" fill="#f59e0b"/><path d="M8 0 V160" stroke="white" stroke-width="1"/></svg>)SVG");
        svgFile.close();
        view.engine()->rootContext()->setContextProperty("cameraVectorCase", includeSvg);
        view.engine()->rootContext()->setContextProperty("cameraVectorSource", QUrl::fromLocalFile(svgPath));
        view.engine()->addImageProvider("camera-test", new CompactIconProvider(true));
        QQmlComponent component(view.engine());
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery.Native 1.0
            import ZoinGallery 1.0
            Item {
                width: 320; height: 160; clip: true
                Item {
                    objectName: "cameraSurface"
                    width: 320; height: 640
                    GallerySceneItem {
                        objectName: "cameraNearRow"
                        x: 0; y: 0; width: 320; height: 160
                        sceneVisible: true
                        Rectangle { anchors.fill: parent; color: "#4567ab" }
                    }
                    GallerySceneItem {
                        objectName: "cameraFarRow"
                        x: 0; y: 320; width: 320; height: 160
                        sceneVisible: false
                        Rectangle { anchors.fill: parent; color: "#d35d4b" }
                        Text {
                            objectName: "cameraCaption"
                            x: 8; y: 8; text: "Camera caption"
                            font.pixelSize: 16; color: "white"
                            renderType: Text.NativeRendering
                        }
                        Text {
                            objectName: "cameraSecondaryCaption"
                            x: 8; y: 36; text: "Small secondary caption"
                            font.pixelSize: 8; color: "white"
                            renderType: Text.NativeRendering
                        }
                        Image {
                            objectName: "cameraRaster"
                            x: 8; y: 64; width: 16; height: 16
                            sourceSize: Qt.size(16, 16)
                            source: "image://camera-test/icon"
                        }
                        Loader {
                            active: cameraVectorCase
                            x: 160; y: 0; width: 160; height: 160
                            sourceComponent: Component {
                                GalleryVectorImage {
                                    objectName: "cameraVector"
                                    width: 160; height: 160
                                    source: cameraVectorSource
                                    displayEnabled: false
                                    prepareWhenHidden: true
                                }
                            }
                        }
                    }
                }
            }
        )QML", QUrl("inline:ViewportCameraCulling.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(component.create());
        QVERIFY(root);
        view.setContent(QUrl(), &component, root);
        view.resize(320, 160);
        auto *surface = root->findChild<QQuickItem *>("cameraSurface");
        auto *nearRow = root->findChild<GallerySceneItem *>("cameraNearRow");
        auto *farRow = root->findChild<GallerySceneItem *>("cameraFarRow");
        QVERIFY(surface && nearRow && farRow);
        auto *vector = root->findChild<GalleryVectorUploadGate *>("cameraVector");
        if (includeSvg) QVERIFY(vector);
        auto state = std::make_shared<GalleryViewportMotionState>();
        state->contentY.store(320);
        state->active.store(true);
        std::atomic_bool seen{false}, farBlocked{true}, nearBlocked{false}, detachState{false};
        std::atomic_bool bindVector{true}, readyVector{true}, detachVector{false}, vectorInside{true};
        auto staleOwner = std::make_shared<GalleryViewportMotionState>();
        auto sync = QObject::connect(&view, &QQuickWindow::afterSynchronizing, &view, [&] {
            state->renderViewport = QRectF(0, 320, 320, 160);
            state->renderVisibleViewport = state->renderViewport;
            if (!vectorInside.load()) state->renderVisibleViewport.translate(0, 320);
            for (auto *row : {nearRow, farRow}) {
                auto *node = QQuickItemPrivate::get(row)->itemNodeInstance;
                if (!node) continue;
                GallerySceneItem::setNodeViewportMotion(node, state,
                    row->mapRectToItem(surface, row->boundingRect()));
                GallerySceneItem::clearNodeViewportMotion(node,
                    detachState.load() ? state : staleOwner);
                GallerySceneItem::updateNodeViewportMotion(node);
            }
            if (vector) {
                auto *node = QQuickItemPrivate::get(vector)->itemNodeInstance;
                if (bindVector.load())
                    GalleryVectorUploadGate::setNodeViewportMotion(node, state,
                        vector->mapRectToItem(surface, vector->boundingRect()),
                        readyVector.load() && vector->nativeReady());
                GalleryVectorUploadGate::clearNodeViewportMotion(node,
                    detachState.load() || detachVector.load() ? state : staleOwner);
                GalleryVectorUploadGate::updateNodeViewportMotion(node);
            }
            if (state->active.load()) {
                auto *node = QQuickItemPrivate::get(surface)->itemNodeInstance;
                if (node) {
                    QMatrix4x4 matrix(surface->itemTransform(root, nullptr));
                    matrix(1, 3) -= 320;
                    node->setMatrix(matrix);
                }
            }
            auto *nearNode = QQuickItemPrivate::get(nearRow)->itemNodeInstance;
            auto *farNode = QQuickItemPrivate::get(farRow)->itemNodeInstance;
            if (nearNode && farNode) {
                nearBlocked.store(nearNode->isSubtreeBlocked());
                farBlocked.store(farNode->isSubtreeBlocked());
                seen.store(true);
            }
        }, Qt::DirectConnection);
        const auto cleanup = qScopeGuard([&] { QObject::disconnect(sync); });
        view.show();
        QTRY_VERIFY(seen.load());
        QVERIFY2(!farBlocked.load(), "A row entering the native camera is still culled at the GUI pose");
        QVERIFY2(nearBlocked.load(), "The old GUI-visible row is not culled at the native camera");
        if (vector) {
            QTRY_VERIFY_WITH_TIMEOUT(vector->nativeKnown(), 5000);
            if (!vector->nativeAvailable()) QSKIP("SVG camera regression requires the native upload-gate capability");
            QTRY_VERIFY_WITH_TIMEOUT(vector->nativeReady(), 5000);
            QVERIFY(vector->cpuComplete());
            QVERIFY(!vector->present());
        }
        const QImage cameraImage = view.grabWindow();
        QVERIFY(!cameraImage.isNull());
        const QString prefix = includeSvg ? "viewport-camera-svg" : "viewport-camera";
        QVERIFY(cameraImage.save(prefix + "-active-175.png"));
        if (vector) {
            const QColor sample = cameraImage.pixelColor(qRound(240 * view.devicePixelRatio()),
                qRound(80 * view.devicePixelRatio()));
            QVERIFY2(qAbs(sample.red() - 245) + qAbs(sample.green() - 158) + qAbs(sample.blue() - 11) < 6,
                qPrintable(QStringLiteral("SVG entering camera is absent: rendered %1 instead of orange").arg(sample.name())));
            const auto loadStarted = vector->property("loadStartedAt");
            const auto centerColor = [&] {
                const QImage frame = view.grabWindow();
                return frame.pixelColor(qRound(240 * view.devicePixelRatio()),
                    qRound(80 * view.devicePixelRatio()));
            };
            const auto isOrange = [&] {
                const QColor color = centerColor();
                return qAbs(color.red() - 245) + qAbs(color.green() - 158) + qAbs(color.blue() - 11) < 6;
            };
            const auto isBackdrop = [&] {
                const QColor color = centerColor();
                return qAbs(color.red() - 211) + qAbs(color.green() - 93) + qAbs(color.blue() - 75) < 6;
            };
            readyVector.store(false);
            QTRY_VERIFY(isBackdrop());
            readyVector.store(true);
            QTRY_VERIFY(isOrange());
            vector->setCpuComplete(false);
            QTRY_VERIFY(isBackdrop());
            vector->setCpuComplete(true);
            QTRY_VERIFY(isOrange());
            vectorInside.store(false);
            QTRY_VERIFY(isBackdrop());
            vectorInside.store(true);
            QTRY_VERIFY(isOrange());
            detachVector.store(true);
            QTRY_VERIFY(isBackdrop());
            detachVector.store(false);
            QTRY_VERIFY(isOrange());
            bindVector.store(false);
            vector->setSourceKey(vector->sourceKey() + "-replacement");
            QTRY_VERIFY_WITH_TIMEOUT(vector->nativeReady(), 5000);
            QVERIFY(vector->cpuComplete());
            QVERIFY(!vector->present());
            QTRY_VERIFY(isBackdrop());
            QVERIFY(view.grabWindow().save("viewport-camera-svg-stale-175.png"));
            bindVector.store(true);
            QTRY_VERIFY(isOrange());
            QCOMPARE(vector->property("loadStartedAt"), loadStarted);
        }
        for (const QString &name : {"cameraCaption", "cameraSecondaryCaption", "cameraRaster"}) {
            auto *leaf = root->findChild<QQuickItem *>(name);
            QVERIFY(leaf);
            const QPointF logicalOrigin = leaf->mapToItem(view.contentItem(), QPointF());
            const QPointF renderedOrigin = logicalOrigin - QPointF(0, 320);
            for (const qreal coordinate : {renderedOrigin.x(), renderedOrigin.y()})
                QVERIFY2(qAbs(coordinate * 1.75 - qRound(coordinate * 1.75)) < .001,
                    qPrintable(QStringLiteral("%1 physical coordinate=%2").arg(name).arg(coordinate * 1.75)));
            QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - logicalOrigin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - logicalOrigin, QPointF(0, 1));
        }
        detachState.store(true);
        view.update();
        QTRY_VERIFY(farBlocked.load() && !nearBlocked.load());
        state->active.store(false);
        surface->setY(-320);
        nearRow->setSceneVisible(false);
        farRow->setSceneVisible(true);
        if (vector) QVERIFY(vector->setProperty("displayEnabled", true));
        view.update();
        QTest::qWait(50);
        const QImage ordinaryImage = view.grabWindow();
        QVERIFY(ordinaryImage.save(prefix + "-settled-175.png"));
        QCOMPARE(cameraImage, ordinaryImage);
        for (const QString &name : {"cameraCaption", "cameraSecondaryCaption", "cameraRaster"}) {
            auto *leaf = root->findChild<QQuickItem *>(name);
            const QPointF origin = leaf->mapToItem(view.contentItem(), QPointF());
            QVERIFY(qAbs(origin.x() * 1.75 - qRound(origin.x() * 1.75)) < .001);
            QVERIFY(qAbs(origin.y() * 1.75 - qRound(origin.y() * 1.75)) < .001);
        }
        runtime->shutdown();
    }

void MasonryLayoutModesTest::nativeViewportCullingUsesCameraAt175Percent() {
    verifyNativeViewportCamera(false);
}

void MasonryLayoutModesTest::nativeViewportSvgUsesCameraAt175Percent() {
    verifyNativeViewportCamera(true);
}

#endif

void MasonryLayoutModesTest::pixelGridScopeDefersDirtyLeavesDuringMotionAt175Percent_data() {
    QTest::addColumn<bool>("attached");
    QTest::newRow("explicit-scope") << false;
    QTest::newRow("attached-scope") << true;
}

void MasonryLayoutModesTest::pixelGridScopeDefersDirtyLeavesDuringMotionAt175Percent() {
    QFETCH(bool, attached);
    QQuickView view;
    view.setResizeMode(QQuickView::SizeRootObjectToView);
    view.setColor(QColor("#18202a"));
    QCOMPARE(view.devicePixelRatio(), 1.75);
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QImage raster(32, 32, QImage::Format_ARGB32_Premultiplied);
    raster.fill(QColor("#269cdd"));
    for (int i = 0; i < 32; ++i) {
        raster.setPixelColor(i, 0, Qt::white);
        raster.setPixelColor(15, i, Qt::white);
    }
    const QString path = temporary.filePath("thin-raster.png");
    QVERIFY(raster.save(path));
    ZoinGallery::registerPixelGridTypes();
    QQmlComponent component(view.engine());
    QByteArray qml = R"(
import QtQuick
import ZoinGallery.PixelGrid 1.0
Item {
    id: testRoot
    required property url rasterUrl
    width: 320; height: 200
    PixelGridScope {
        id: scope
        objectName: "dirtyMotionScope"
        property bool moving: false
        motionActive: moving
        x: 20 / 1.75; y: 12 / 1.75
        width: 280; height: 160
        Text {
            id: caption
            objectName: "dirtyMotionCaption"
            x: 7.3; y: 9.4
            width: 200 / 1.75; height: 32 / 1.75
            text: "Caption"; color: "white"
            font.family: "Segoe UI"; font.pixelSize: 13
            renderType: Text.NativeRendering
            transform: Translate { x: caption.PixelGridAlignment.offsetX; y: caption.PixelGridAlignment.offsetY }
        }
        Text {
            id: secondary
            objectName: "dirtyMotionSecondary"
            x: 7.3; y: 38.4
            width: 200 / 1.75; height: 24 / 1.75
            text: "small 175%"; color: "#cbd2dc"
            font.family: "Segoe UI"; font.pixelSize: 9
            renderType: Text.NativeRendering
            transform: Translate { x: secondary.PixelGridAlignment.offsetX; y: secondary.PixelGridAlignment.offsetY }
        }
        Image {
            id: icon
            objectName: "dirtyMotionRaster"
            x: 7.3; y: 65.4
            width: 32 / 1.75; height: 32 / 1.75
            source: testRoot.rasterUrl; sourceSize: Qt.size(32, 32)
            smooth: false
            transform: Translate { x: icon.PixelGridAlignment.offsetX; y: icon.PixelGridAlignment.offsetY }
        }
    }
})";
    if (attached) {
        qml.replace("PixelGridScope {", "Item {");
        qml.replace("motionActive: moving", "PixelGridScope.motionActive: moving");
    }
    component.setData(qml, QUrl());
    QTRY_VERIFY(component.status() != QQmlComponent::Loading);
    QVERIFY2(component.isReady(), qPrintable(component.errorString()));
    auto *root = qobject_cast<QQuickItem *>(component.createWithInitialProperties(
        {{"rasterUrl", QUrl::fromLocalFile(path)}}));
    QVERIFY(root);
    view.setContent(QUrl(), &component, root);
    view.resize(320, 200);
    view.show();
    QVERIFY(QTest::qWaitForWindowExposed(&view));
    QTest::qWait(50);
    auto *scope = root->findChild<QQuickItem *>("dirtyMotionScope");
    QVERIFY(scope);
    auto *grid = ZoinGallery::PixelGridContext::forWindow(&view);
    grid->flush();
    QList<QQuickItem *> leaves;
    QList<QPointF> corrections;
    for (const auto &name : {"dirtyMotionCaption", "dirtyMotionSecondary", "dirtyMotionRaster"}) {
        auto *leaf = root->findChild<QQuickItem *>(name);
        QVERIFY(leaf);
        leaves.append(leaf);
        corrections.append(ZoinGallery::PixelGridAlignment::forItem(leaf)->offset());
    }
    QVERIFY(scope->setProperty("moving", true));
    if (attached) scope->setY(scope->y() - 3.47);
    else qobject_cast<ZoinGallery::PixelGridScope *>(scope)->setMotionOffset({.13, -3.47});
    grid->resetCounters();
    for (auto *leaf : leaves) leaf->setPosition(leaf->position() + QPointF(.17, .19));
    grid->flush();
    const auto maps = grid->counters().value("sceneMaps").toULongLong();
    QVERIFY2(maps == 0, qPrintable(QString("Moving scope recalculated %1 scene maps").arg(maps)));
    for (int i = 0; i < leaves.size(); ++i)
        QCOMPARE(ZoinGallery::PixelGridAlignment::forItem(leaves[i])->offset(), corrections[i]);
    const auto registered = grid->counters().value("registeredLeaves").toInt();
    grid->resetCounters();
    auto *outside = new QQuickItem(root);
    outside->setObjectName("staticSiblingProbe");
    ZoinGallery::PixelGridAlignment::forItem(outside);
    outside->setPosition({1.3, 1.7});
    grid->flush();
    QCOMPARE(grid->counters().value("sceneMaps").toULongLong(), quint64(2));
    delete outside;
    auto *discarded = new QQuickItem(scope);
    discarded->setObjectName("discardedMotionProbe");
    ZoinGallery::PixelGridAlignment::forItem(discarded);
    discarded->setPosition({1.3, 1.7});
    grid->resetCounters();
    grid->flush();
    QCOMPARE(grid->counters().value("sceneMaps").toULongLong(), quint64(0));
    delete discarded;
    QCOMPARE(grid->counters().value("registeredLeaves").toInt(), registered);
    QVERIFY(scope->setProperty("moving", false));
    grid->flush();
    view.update();
    QTest::qWait(50);
    for (auto *leaf : leaves) {
        const auto origin = leaf->mapToItem(view.contentItem(), QPointF());
        for (qreal physical : {origin.x() * 1.75, origin.y() * 1.75,
                               leaf->width() * 1.75, leaf->height() * 1.75})
            QVERIFY2(qAbs(physical - qRound(physical)) < .001,
                qPrintable(QString("%1 physical=%2").arg(leaf->objectName()).arg(physical, 0, 'f', 6)));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {1, 0}) - origin, QPointF(1, 0));
        QCOMPARE(leaf->mapToItem(view.contentItem(), {0, 1}) - origin, QPointF(0, 1));
    }
    const QString output = qEnvironmentVariable("F4_PIXEL_SCOPE_MOTION_OUTPUT");
    QVERIFY(!output.isEmpty());
    QVERIFY(view.grabWindow().save(output + (attached
        ? "/dirty-motion-attached-settled-175.png" : "/dirty-motion-explicit-settled-175.png")));
}

QTEST_MAIN(MasonryLayoutModesTest)

#include "MasonryLayoutModesTest.moc"
