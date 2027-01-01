#include <ZoinGallery/GalleryRuntime.h>
#include <ZoinGallery/GallerySession.h>
#include <ZoinGallery/GalleryPreferences.h>

#include "DecodeManager.h"
#include "MasonryLayout.h"
#include "ViewerImageCache.h"
#include "Decoders/HeicDecoder.h"
#include "Decoders/RawBitmapPreview.h"
#include "Decoders/RawDecoder.h"
#include "Decoders/TextThumbnail.h"
#include "FileListModel.h"
#include "GalleryViewModel.h"
#include "GalleryEntryVisual.h"
#include "PersistentImageCache.h"
#include "PersistentDerivedImageCache.h"
#include "StorageLocations.h"
#include "QmlAsyncImageProvider.h"
#include "src/embed/DecodeSizePolicy.h"
#if defined(ZOIN_ENABLE_VIDEO_THUMBNAILS)
#include "src/embed/ImageSourceRangeDevice.h"
#include "Runners/VideoThumbnailRunner.h"
#endif
#include "src/embed/ExternalCatalogModel.h"
#include "tests/HeicTestFixture.h"
#include "tests/DirectoryPreviewFixture.h"
#include "FolderPreviewSelection.h"

#include <QAbstractItemModel>
#include <QAbstractItemModelTester>
#include <QBuffer>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QProcess>
#include <QFileInfo>
#include <QFile>
#include <QSaveFile>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include <QFontDatabase>
#include <QQmlProperty>
#ifndef Q_MOC_RUN
#include <QQuickWindow>
#include <QQuickItem>
#include "VectorSource.h"
#include "VectorSourceStorage_p.h"
#include "GalleryVectorUploadGate.h"
#include "GallerySceneItem.h"
#include <QSGFlatColorMaterial>
#include <QtQuick/private/qquickitem_p.h>
#include <QtQuick/private/qquicktext_p_p.h>
#include <QtQuick/private/qquickwindow_p.h>
#define private public
#include <QtQuick/private/qsgbatchrenderer_p.h>
#undef private
#include "GalleryComponentHost.h"
#include "Runners/ImageReadRunner.h"
#endif
#include <QMutex>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlAbstractUrlInterceptor>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlIncubationController>
#include <QSignalSpy>
#include <QSet>
#include <QSettings>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QThread>
#include <QThreadPool>
#include <QUuid>
#include <QTimeZone>
#include <QtTest>
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
#include "src/embed/VideoPlaybackController.h"
#include "ViewerVideoFrameSource.h"
#include <QElapsedTimer>
#include <QAudioBuffer>
#include <QAudioBufferOutput>
#include <QAudioOutput>
#include <QMediaPlayer>
#include <QUrl>
#include <QVideoFrame>
#include <QVideoSink>
#endif

#include <algorithm>
#include <iterator>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

class CountingFallbackIconProvider final : public QObject {
    Q_OBJECT
public:
    explicit CountingFallbackIconProvider(QUrl url) : _url(std::move(url)) {}
    Q_INVOKABLE qreal lucideStrokeWidth(qreal) const { return 2; }
    Q_INVOKABLE QUrl rasterizedLucideSource(const QString &, int, qreal,
                                          const QString &, qreal) {
        ++requests;
        return _url;
    }
    int requests = 0;
private:
    QUrl _url;
};

class VisualBindingReadCounter final : public QObject {
    Q_OBJECT
public:
    Q_INVOKABLE QString observeIconKey(const QString &value) {
        ++iconKeyReads;
        return value;
    }
    Q_INVOKABLE QString observeIconPath(const QString &value) {
        ++iconPathReads;
        return value;
    }
    Q_INVOKABLE QString observeImageSource(const QString &value) {
        ++imageSourceReads;
        return value;
    }
    int iconKeyReads = 0;
    int iconPathReads = 0;
    int imageSourceReads = 0;
};

namespace {

class UploadProgressTile final : public QQuickItem {
public:
    UploadProgressTile(QQuickItem *parent, QColor color) : QQuickItem(parent), _color(color) {
        setFlag(ItemHasContents);
        setSize({16, 16});
    }
protected:
    QSGNode *updatePaintNode(QSGNode *node, UpdatePaintNodeData *) override {
        if (node) return node;
        auto *result = new QSGGeometryNode;
        auto *geometry = new QSGGeometry(QSGGeometry::defaultAttributes_Point2D(),
            16384, 6, QSGGeometry::UnsignedIntType);
        geometry->setDrawingMode(QSGGeometry::DrawTriangles);
        auto *vertices = geometry->vertexDataAsPoint2D();
        for (int i = 0; i < geometry->vertexCount(); ++i) vertices[i].set(0, 0);
        vertices[1].set(16, 0); vertices[2].set(16, 16); vertices[3].set(0, 16);
        const quint32 indexes[] = {0, 1, 2, 0, 2, 3};
        std::copy(std::begin(indexes), std::end(indexes), geometry->indexDataAsUInt());
        auto *material = new QSGFlatColorMaterial;
        material->setColor(_color); material->setFlag(QSGMaterial::NoBatching);
        result->setGeometry(geometry); result->setMaterial(material);
        result->setFlag(QSGNode::OwnsGeometry); result->setFlag(QSGNode::OwnsMaterial);
        return result;
    }
private:
    QColor _color;
};

static void writeBayerDng(const QString &path) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    // Little-endian DNG with one uncompressed 16-bit RGGB strip,
    // a 90-degree orientation and no embedded preview.
    QDataStream out(&file);
    out.setByteOrder(QDataStream::LittleEndian);
    constexpr quint32 width = 128, height = 96;
    constexpr quint16 entries = 13;
    out << quint16(0x4949) << quint16(42) << quint32(8) << entries;
    const auto tag = [&](quint16 id, quint16 type, quint32 count, quint32 value) {
        out << id << type << count << value;
    };
    tag(256, 4, 1, width);
    tag(257, 4, 1, height);
    tag(258, 3, 1, 16);
    tag(259, 3, 1, 1);
    tag(262, 3, 1, 32803);
    tag(273, 4, 1, 8 + 2 + entries * 12 + 4);
    tag(274, 3, 1, 6);
    tag(277, 3, 1, 1);
    tag(278, 4, 1, height);
    tag(279, 4, 1, width * height * 2);
    tag(33421, 3, 2, 0x00020002);
    tag(33422, 1, 4, 0x02010100);
    tag(50706, 1, 4, 0x00000401);
    out << quint32(0);
    for (quint32 i = 0; i < width * height; ++i)
        out << quint16((i + 1) * 5);
    QCOMPARE(out.status(), QDataStream::Ok);
    file.close();
}

QVariantMap entry(const QString &id, int index, const QString &name,
                  bool image = false, bool selected = false,
                  qint64 version = 0) {
    return {
        {QStringLiteral("entryId"), id},
        {QStringLiteral("index"), index},
        {QStringLiteral("name"), name},
        {QStringLiteral("localPath"),
         QDir(QStringLiteral("/virtual/gallery-session-test")).filePath(name)},
        {QStringLiteral("isDir"), false},
        {QStringLiteral("isImage"), image},
        {QStringLiteral("selected"), selected},
        {QStringLiteral("mtimeNs"), version},
        {QStringLiteral("size"), 42},
    };
}

class TestSourceLease final : public ZoinGallery::ImageSourceLease {
public:
    explicit TestSourceLease(QString path, qint64 retainedBytes = -1)
        : _path(std::move(path)), _retainedBytes(retainedBytes) {}
    QString localPath() const override { return _path; }
    qint64 retainedBytes() const override { return _retainedBytes; }

private:
    QString _path;
    qint64 _retainedBytes;
};

class MaterializingTestProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    explicit MaterializingTestProvider(QString path)
        : _path(std::move(path)) {}

    std::atomic_int documentRenders{0};
    ZoinGallery::ImageSourceReadResult renderDocumentThumbnail(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &) override {
        ++documentRenders;
        if (source.contentVersion == "revision-2")
            return {.endOfFile = true};
        QImage page(ZoinGallery::TextThumbnail::PageSize, QImage::Format_RGB32);
        page.fill(Qt::white);
        page.setPixelColor(60, 120, Qt::blue);
        QBuffer buffer;
        buffer.open(QIODevice::WriteOnly);
        page.save(&buffer, "PNG");
        return {.data = buffer.data(), .endOfFile = true};
    }

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64 offset,
        qint64 length,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        ++rangeReads;
        lastOffset = offset;
        lastLength = length;
        if (cancellation && cancellation->isCanceled()) {
            return {.errorString = QStringLiteral("canceled")};
        }
        QFile file(_path);
        if (!file.open(QIODevice::ReadOnly) || !file.seek(offset)) {
            return {.errorString = file.errorString()};
        }
        const QByteArray data = file.read(length);
        return {.data = data, .endOfFile = file.atEnd()};
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        lastResourceId = source.resourceId;
        ++materializations;
        // Give a second session time to join the runtime single-flight.
        QThread::msleep(100);
        if (cancellation && cancellation->isCanceled()) {
            return {};
        }
        return QSharedPointer<TestSourceLease>::create(_path);
    }

    std::atomic_int materializations{0};
    std::atomic_int rangeReads{0};
    std::atomic<qint64> lastOffset{-1};
    std::atomic<qint64> lastLength{-1};
    QString lastResourceId;

private:
    QString _path;
};

#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
struct PlaybackTestProviderState {
    std::atomic_int rangeReads{0};
    std::atomic_int materializations{0};
    std::atomic_int releasedLeases{0};
    std::atomic_bool openedOnGuiThread{false};
    QSemaphore unblock;
    bool blockOpen = false;
};

class PlaybackTestLease final : public ZoinGallery::ImageSourceLease {
public:
    PlaybackTestLease(QString path,
                      QSharedPointer<PlaybackTestProviderState> state)
        : m_path(std::move(path)), m_state(std::move(state)) {}

    ~PlaybackTestLease() override {
        ++m_state->releasedLeases;
    }

    QString localPath() const override { return m_path; }
    qint64 retainedBytes() const override {
        // Keep this fixture out of SharedImageSourceProvider's lease cache so
        // the test measures the playback controller's own lease lifetime.
        return 2LL * 1024 * 1024 * 1024;
    }

private:
    QString m_path;
    QSharedPointer<PlaybackTestProviderState> m_state;
};

class PlaybackTestProvider final : public ZoinGallery::ImageSourceProvider {
public:
    explicit PlaybackTestProvider(QString path)
        : m_path(std::move(path)),
          state(QSharedPointer<PlaybackTestProviderState>::create()) {}

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64 offset,
        qint64 length,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        ++state->rangeReads;
        if (cancellation && cancellation->isCanceled()) {
            return {.errorString = QStringLiteral("canceled")};
        }
        QFile file(m_path);
        if (!file.open(QIODevice::ReadOnly) || !file.seek(offset)) {
            return {.errorString = file.errorString()};
        }
        const QByteArray data = file.read(length);
        return {.data = data, .endOfFile = file.atEnd()};
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        if (QThread::currentThread() == QCoreApplication::instance()->thread())
            state->openedOnGuiThread = true;
        ++state->materializations;
        if (state->openedOnGuiThread)
            return {};
        if (state->blockOpen && !state->unblock.tryAcquire(1, 5000))
            return {};
        if (cancellation && cancellation->isCanceled()) {
            return {};
        }
        return QSharedPointer<PlaybackTestLease>::create(m_path, state);
    }

    QSharedPointer<PlaybackTestProviderState> state;

private:
    QString m_path;
};
#endif

class ProgressiveTestProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    explicit ProgressiveTestProvider(QString path)
        : _path(std::move(path)) {
        QImage tiny(2, 2, QImage::Format_RGBA8888);
        tiny.fill(Qt::yellow);
        QBuffer buffer(&_tinyPreview);
        buffer.open(QIODevice::WriteOnly);
        if (!tiny.save(&buffer, "PNG")) {
            _tinyPreview.clear();
        }
    }

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        ++rangeReads;
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    ZoinGallery::ImageSourceProbeResult probeEmbedded(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        if (cancellation && cancellation->isCanceled()) {
            return {
                .status = ZoinGallery::ImageSourceProbeStatus::Failed,
                .errorString = QStringLiteral("canceled"),
            };
        }
        ++completedProbes;
        return {
            .status = ZoinGallery::ImageSourceProbeStatus::Found,
            .encodedData = _tinyPreview,
            .mimeType = QStringLiteral("image/png"),
            .pixelSize = QSize(2, 2),
        };
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        int unset = -1;
        firstMaterializationAfterProbes.compare_exchange_strong(
            unset, completedProbes.load());
        ++materializations;
        if (cancellation && cancellation->isCanceled()) {
            return {};
        }
        return QSharedPointer<TestSourceLease>::create(_path);
    }

    std::atomic_int completedProbes{0};
    std::atomic_int firstMaterializationAfterProbes{-1};
    std::atomic_int materializations{0};
    std::atomic_int rangeReads{0};

private:
    QString _path;
    QByteArray _tinyPreview;
};

class BlockingCatalogProbeProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    ZoinGallery::ImageSourceProbeResult probeEmbedded(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        if (source.sourceKey != QStringLiteral("network/unchanged")) {
            ++otherProbeCalls;
            return {
                .status = ZoinGallery::ImageSourceProbeStatus::NotFound,
            };
        }

        ++unchangedProbeCalls;
        unchangedProbeEntered.store(true, std::memory_order_release);
        while (!releaseUnchangedProbe.load(std::memory_order_acquire)) {
            if (cancellation && cancellation->isCanceled()) {
                unchangedProbeCanceled.store(true,
                                             std::memory_order_release);
                return {
                    .status = ZoinGallery::ImageSourceProbeStatus::Failed,
                    .errorString = QStringLiteral("canceled"),
                };
            }
            QThread::msleep(2);
        }
        if (cancellation && cancellation->isCanceled()) {
            unchangedProbeCanceled.store(true, std::memory_order_release);
            return {
                .status = ZoinGallery::ImageSourceProbeStatus::Failed,
                .errorString = QStringLiteral("canceled"),
            };
        }
        return {
            .status = ZoinGallery::ImageSourceProbeStatus::NotFound,
        };
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        return {};
    }

    std::atomic_int unchangedProbeCalls{0};
    std::atomic_int otherProbeCalls{0};
    std::atomic_bool unchangedProbeEntered{false};
    std::atomic_bool unchangedProbeCanceled{false};
    std::atomic_bool releaseUnchangedProbe{false};
};

class RetryingMaterializeProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    RetryingMaterializeProvider(QString path, bool failFirst)
        : _path(std::move(path)), _failFirst(failFirst) {}

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        lastDescriptorSize.store(source.size, std::memory_order_release);
        const int call = materializations.fetch_add(
            1, std::memory_order_acq_rel) + 1;
        if ((_failFirst && call == 1) ||
            (cancellation && cancellation->isCanceled())) {
            return {};
        }
        return QSharedPointer<TestSourceLease>::create(_path);
    }

    std::atomic_int materializations{0};
    std::atomic<qint64> lastDescriptorSize{-2};

private:
    QString _path;
    bool _failFirst = false;
};

class BlockingThumbnailMaterializeProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    explicit BlockingThumbnailMaterializeProvider(QString path)
        : _path(std::move(path)) {}

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        ++materializations;
        entered.store(true, std::memory_order_release);
        while (!release.load(std::memory_order_acquire)) {
            if (cancellation && cancellation->isCanceled()) {
                return {};
            }
            QThread::msleep(2);
        }
        if (cancellation && cancellation->isCanceled()) {
            return {};
        }
        return QSharedPointer<TestSourceLease>::create(_path);
    }

    std::atomic_int materializations{0};
    std::atomic_bool entered{false};
    std::atomic_bool release{false};

private:
    QString _path;
};

class ViewerProbeBarrierProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    ViewerProbeBarrierProvider(QString path, QString blockedSourceKey)
        : _path(std::move(path)),
          _blockedSourceKey(std::move(blockedSourceKey)) {}

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    ZoinGallery::ImageSourceProbeResult probeEmbedded(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        if (source.sourceKey == _blockedSourceKey) {
            blockedProbeEntered.store(true, std::memory_order_release);
            while (!releaseBlockedProbe.load(std::memory_order_acquire)) {
                if (cancellation && cancellation->isCanceled()) {
                    return {
                        .status = ZoinGallery::ImageSourceProbeStatus::Failed,
                        .errorString = QStringLiteral("canceled"),
                    };
                }
                QThread::msleep(2);
            }
        }
        if (cancellation && cancellation->isCanceled()) {
            return {
                .status = ZoinGallery::ImageSourceProbeStatus::Failed,
                .errorString = QStringLiteral("canceled"),
            };
        }
        ++completedProbes;
        return {
            .status = ZoinGallery::ImageSourceProbeStatus::NotFound,
        };
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        ++materializations;
        if (cancellation && cancellation->isCanceled()) {
            return {};
        }
        return QSharedPointer<TestSourceLease>::create(_path);
    }

    std::atomic_int completedProbes{0};
    std::atomic_int materializations{0};
    std::atomic_bool blockedProbeEntered{false};
    std::atomic_bool releaseBlockedProbe{false};

private:
    QString _path;
    QString _blockedSourceKey;
};

class PriorityTestProvider final : public ZoinGallery::ImageSourceProvider {
public:
    PriorityTestProvider(QString path, bool blockProbes)
        : path(std::move(path)), blockProbes(blockProbes) {}

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &) override {
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    ZoinGallery::ImageSourceProbeResult probeEmbedded(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &cancel) override {
        const int row = source.resourceId.section('-', -1).toInt();
        if (blockProbes && row < 2) {
            ++blocked;
            while (!(releaseMask.load() & (1 << row))) {
                if (cancel && cancel->isCanceled())
                    return {.status = ZoinGallery::ImageSourceProbeStatus::Failed};
                QThread::msleep(2);
            }
        } else if (row >= 2) {
            int unset = -1;
            firstUnblocked.compare_exchange_strong(unset, row);
        }
        ++completed;
        return {.status = ZoinGallery::ImageSourceProbeStatus::NotFound};
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &cancel) override {
        if (cancel && cancel->isCanceled()) return {};
        const int call = ++materializations;
        if (blockBackgroundMaterializations
            && source.resourceId.section('-', -1).toInt() < 2) {
            ++blockedMaterializations;
            while (!releaseBackgroundMaterializations.load()) {
                if (cancel && cancel->isCanceled()) {
                    ++canceledMaterializations;
                    return {};
                }
                QThread::msleep(2);
            }
        }
        if (blockViewerFit && call > 1) {
            fitEntered.store(true);
            while (!releaseFit.load()) {
                if (cancel && cancel->isCanceled()) return {};
                QThread::msleep(2);
            }
        }
        QMutexLocker lock(&mutex);
        materialized.insert(source.resourceId.section('-', -1).toInt());
        return QSharedPointer<TestSourceLease>::create(
            failedRows.contains(source.resourceId.section('-', -1).toInt()) ? failurePath : path,
            blockViewerFit ? qint64(2) * 1024 * 1024 * 1024 : -1);
    }

    QSet<int> materializedRows() {
        QMutexLocker lock(&mutex);
        return materialized;
    }

    QString path;
    QString failurePath;
    QSet<int> failedRows;
    bool blockProbes;
    bool blockViewerFit = false;
    bool blockBackgroundMaterializations = false;
    std::atomic_int blockedMaterializations{0};
    std::atomic_int canceledMaterializations{0};
    std::atomic_bool releaseBackgroundMaterializations{false};
    std::atomic_int materializations{0};
    std::atomic_bool fitEntered{false};
    std::atomic_bool releaseFit{false};
    std::atomic_int blocked{0};
    std::atomic_int completed{0};
    std::atomic_int releaseMask{0};
    std::atomic_int firstUnblocked{-1};
    QMutex mutex;
    QSet<int> materialized;
};

QVariantList priorityCatalog(const QString &path, int count) {
    QVariantList result;
    for (int row = 0; row < count; ++row) {
        result.append(QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("priority-%1").arg(row)},
            {QStringLiteral("index"), row},
            {QStringLiteral("name"), QStringLiteral("priority-%1.png").arg(row)},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("resourceId"), QStringLiteral("resource-%1").arg(row)},
            {QStringLiteral("sourceKey"), QStringLiteral("network/priority/%1").arg(row)},
            {QStringLiteral("contentVersion"), QStringLiteral("v1")},
            {QStringLiteral("versionStrength"), QStringLiteral("strong")},
            {QStringLiteral("storageClass"), QStringLiteral("network")},
            {QStringLiteral("accessProfile"), QStringLiteral("materializeOnce")},
            {QStringLiteral("mimeType"), QStringLiteral("image/png")},
            {QStringLiteral("size"), QFileInfo(path).size()},
        });
    }
    return result;
}

class FailFirstPerSourceProvider final
    : public ZoinGallery::ImageSourceProvider {
public:
    explicit FailFirstPerSourceProvider(QString path)
        : _path(std::move(path)) {}

    ZoinGallery::ImageSourceReadResult readRange(
        const ZoinGallery::ImageSourceDescriptor &, qint64, qint64,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        return {.errorString = QStringLiteral("unexpected range read")};
    }

    ZoinGallery::ImageSourceProbeResult probeEmbedded(
        const ZoinGallery::ImageSourceDescriptor &,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation> &)
        override {
        ++completedProbes;
        return {
            .status = ZoinGallery::ImageSourceProbeStatus::NotFound,
        };
    }

    QSharedPointer<ZoinGallery::ImageSourceLease> materialize(
        const ZoinGallery::ImageSourceDescriptor &source,
        const QSharedPointer<ZoinGallery::ImageSourceCancellation>
            &cancellation) override {
        int call = 0;
        {
            QMutexLocker locker(&_mutex);
            call = ++_calls[source.accessKey()];
        }
        ++materializations;
        if (call == 1 ||
            (cancellation && cancellation->isCanceled())) {
            return {};
        }
        return QSharedPointer<TestSourceLease>::create(_path);
    }

    std::atomic_int completedProbes{0};
    std::atomic_int materializations{0};

private:
    QString _path;
    QMutex _mutex;
    QHash<QString, int> _calls;
};

class ViewportRecordingModel final : public QStandardItemModel,
                                     public ZoinGallery::GalleryCatalogSource {
public:
    QHash<int, QByteArray> roleNames() const override {
        return {{Qt::UserRole + 1000, "entryId"},
                {Qt::UserRole + 1001, "sourceIndex"},
                {Qt::UserRole + 1002, "localPath"},
                {Qt::UserRole + 1003, "entryName"},
                {Qt::UserRole + 1004, "knownImageSize"}};
    }
    QList<int> visibleDemand;
    int calls = 0;
    void requestImageMetadata(const QList<int> &rows, bool highPriority,
                              bool = false) override {
        if (highPriority) {
            visibleDemand = rows;
            ++calls;
        }
    }
    void decodeImages(const QList<ImageDecodeRequest> &) override {}
    void cancelAllRunners() override {}
    void cancelAllDecodeRunners() override {}
};

} // namespace

class GallerySessionTest : public QObject {
    Q_OBJECT

    QTemporaryDir _cacheDirectory;

private slots:
    void initTestCase() {
        ZoinGallery::GalleryRuntime::registerTypes();
        QVERIFY(_cacheDirectory.isValid());
        QVERIFY(ZoinGallery::StorageLocations::configureCacheRoot(_cacheDirectory.path()));
    }

    void textThumbnailContent() {
        using ZoinGallery::TextThumbnail::render;
        const auto plain = QStringLiteral("notes.txt");
        const auto markdown = QStringLiteral("readme.md");
        QVERIFY(render(" \r\n\t", plain).isNull());
        QVERIFY(render(QByteArrayView("a\0b", 3), plain).isNull());
        const auto title = QStringLiteral("Заметки").toUtf8();
        QCOMPARE(render(QByteArray::fromHex("fffe170430043c04350442043a043804"), plain),
                 render(title, plain));
        QCOMPARE(render(title + QByteArray::fromHex("d0"), plain), render(title, plain));
        QVERIFY(render("## Heading", markdown) != render("## Heading", plain));
        // The first non-space character is beyond the layout limit.
        QVERIFY(render(QByteArray(1536, ' ') + "x", plain).isNull());
    }

#if QT_CONFIG(textmarkdownreader)
    void textThumbnailMarkdownResources() {
        using ZoinGallery::TextThumbnail::render;
        const auto name = QStringLiteral("notes.md");
        QTemporaryDir dir;
        QImage photo(40, 40, QImage::Format_RGB32);
        photo.fill(Qt::red);
        const QString path = dir.filePath("photo.png");
        QVERIFY(photo.save(path));
        const QByteArray url = QUrl::fromLocalFile(path).toEncoded();
        QCOMPARE(render("![photo](" + url + ")", name), render("photo", name));
        QCOMPARE(render("!![photo](" + url + ")", name), render("!photo", name));
        QCOMPARE(render("See ![](" + url + ")here", name), render("See here", name));
        QVERIFY(render("`![photo](file)`", name) != render("`[photo](file)`", name));
        const QImage link = render("[Link](https://example.org)", name);
        int blueInk = 0;
        for (int y = 0; y < 90; ++y)
            for (int x = 0; x < 120; ++x) {
                const QRgb color = link.pixel(x, y);
                blueInk += qBlue(color) > qRed(color) + 60 && qGray(color) < 130;
            }
        QVERIFY(blueInk > 10);
    }
#endif

    void textThumbnailsReadOnePrefixPerRevision_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("markdown") << QStringLiteral("Notes.MD");
        QTest::newRow("plain") << QStringLiteral("notes.txt");
        QTest::newRow("office") << QStringLiteral("report.DOC");
    }

    void textThumbnailsReadOnePrefixPerRevision() {
        QFETCH(QString, name);
        QTemporaryDir directory;
        QFile file(directory.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("# Heading\n\n**Bold** and plain text\n\n- Item one\n- Item two\n");
        file.write(QByteArray(1024 * 1024, 'x'));
        file.close();
        auto provider = QSharedPointer<MaterializingTestProvider>::create(file.fileName());
        auto row = entry("notes", 0, name);
        const bool office = name.endsWith(".DOC");
        row["thumbnailKind"] = office ? "office" : "text";
        row["size"] = file.size();
        row["resourceId"] = "opaque";
        row["sourceKey"] = file.fileName();
        row["contentVersion"] = "revision-1";
        row["versionStrength"] = "strong";
        row["accessProfile"] = "nativeRange";
        row.remove("localPath");

        QImage original;
        for (bool warm : {false, true}) {
            QQmlEngine engine;
            ZoinGallery::RuntimeOptions options;
            options.imageSourceProvider = provider;
            auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
            QVERIFY(runtime);
            auto *manager = runtime->findChild<DecodeManager *>();
            QVERIFY(manager);
            manager->setImageCacheMode(CacheUsageMode::On);
            QSignalSpy ready(manager, &DecodeManager::imageReady);
            auto *left = runtime->createExternalSession("notes-left");
            auto *right = runtime->createExternalSession("notes-right");
            QVERIFY(left->applyExternalCatalog({row}, 1));
            QVERIFY(right->applyExternalCatalog({row}, 1));
            QVERIFY(!left->isImageAt(0));
            QVERIFY(!left->isViewableAt(0));
            auto *a = qobject_cast<ZoinGallery::ExternalCatalogModel *>(left->model());
            auto *b = qobject_cast<ZoinGallery::ExternalCatalogModel *>(right->model());
            QVERIFY(a && b);
            const int role = a->roleNames().key("imageFileRole", -1);
            auto *item = a->index(0).data(role).value<ImageFile *>();
            auto *other = b->index(0).data(role).value<ImageFile *>();
            QVERIFY(item && other);
            QVERIFY(item->isImage() && !item->isViewerImage());
            QVERIFY(!item->fullSize().isEmpty());
            a->requestImageMetadata({0}, true);
            a->decodeImages({{.info = item->info(), .targetSize = QSize(32, 32)}});
            b->decodeImages({{.info = other->info(), .targetSize = QSize(850, 900)}});
            QTRY_VERIFY_WITH_TIMEOUT(!item->imageIdUrl().isEmpty(), 5000);
            QCOMPARE(other->imageIdUrl(), item->imageIdUrl());
            QCOMPARE(runtime->thumbnailCacheCoalescedRequestCount(), 1u);
            QCOMPARE(ready.size(), 1);
            QCOMPARE(ready.first().at(2).value<DecodedImageInfo>().isFromCache, warm);
            const auto request = ready.first().at(0).value<ImageDecodeRequest>();
            const QImage page = ready.first().at(1).value<QImage>();
            QCOMPARE(page.size(), item->fullSize());
            QVERIFY(page.width() >= 400);
            if (warm)
                QCOMPARE(page.convertToFormat(QImage::Format_RGB32), original);
            else
                original = page.convertToFormat(QImage::Format_RGB32);
            QTRY_VERIFY_WITH_TIMEOUT(PersistentDerivedImageCache::hasImage(request), 5000);
            a->decodeImages({{.info = item->info(), .targetSize = QSize(1200, 900)}});
            QCOMPARE(runtime->thumbnailCacheHitCount(), 1u);
            QCOMPARE(runtime->thumbnailCacheStoreCount(), 1u);
            QCOMPARE(provider->rangeReads.load(), office ? 0 : 1);
            QCOMPARE(provider->documentRenders.load(), office ? 1 : 0);
            if (office) {
                QCOMPARE(page.pixelColor(60, 120), QColor(Qt::blue));
                QCOMPARE(request.thumbnailTransformKey, QStringLiteral("office-page-v1"));
            } else {
                QCOMPARE(provider->lastOffset.load(), 0);
                QVERIFY(provider->lastLength > 0 && provider->lastLength <= 4096);
            }
            QCOMPARE(provider->materializations.load(), 0);
            auto *returning = runtime->createExternalSession("notes-return");
            QVERIFY(returning->applyExternalCatalog({row}, 1));
            const auto firstFrame = [returning] {
                return returning->model()->index(0, 0).data(ZoinGallery::ExternalCatalogModel::VisualSnapshotRole)
                    .toMap().value("imageIdUrl").toString();
            };
            QCOMPARE(firstFrame(), item->imageIdUrl());
            if (warm) {
                // A new, binary revision of the same length restores the file
                // icon instead of repeatedly trying to render the bad prefix.
                QVERIFY(file.open(QIODevice::ReadWrite));
                QCOMPARE(file.write(QByteArray(4096, '\0')), 4096);
                file.close();
                row["contentVersion"] = "revision-2";
                QVERIFY(returning->applyExternalCatalog({row}, 2));
                QVERIFY(firstFrame().isEmpty());
                QVERIFY(left->applyExternalCatalog({row}, 2));
                auto *updated = a->index(0).data(role).value<ImageFile *>();
                QVERIFY(updated && updated->imageIdUrl().isEmpty());
                a->decodeImages({{.info = updated->info(), .targetSize = QSize(120, 100)}});
                QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 2, 5000);
                QVERIFY(!updated->isImage());
                QVERIFY(updated->imageIdUrl().isEmpty());
                QCOMPARE(a->index(0).data(ZoinGallery::ExternalCatalogModel::KnownImageSizeRole).toSize(),
                         ZoinGallery::TextThumbnail::PageSize);
                QVERIFY(a->index(0).data(FileListModel::ImageFullSizeRole).toSize().isEmpty());
                a->decodeImages({{.info = updated->info(), .targetSize = QSize(256, 256)}});
                QCOMPARE(runtime->thumbnailCacheStoreCount(), 1u);
                QCOMPARE(provider->rangeReads.load(), office ? 0 : 2);
                QCOMPARE(provider->documentRenders.load(), office ? 2 : 0);
                QCOMPARE(provider->materializations.load(), 0);
            }
            runtime->shutdown();
        }
    }

    void textThumbnailDirectoryBenchmark() {
        const QString path = qEnvironmentVariable("ZOIN_TEXT_THUMBNAIL_DIRECTORY");
        if (path.isEmpty())
            QSKIP("Set ZOIN_TEXT_THUMBNAIL_DIRECTORY to benchmark a local folder");
        const auto files = QDir(path).entryInfoList({"*.md", "*.txt"}, QDir::Files | QDir::Readable);
        QVariantList rows;
        for (const auto &file : files) {
            if (rows.size() == 64)
                break;
            if (file.size() == 0)
                continue;
            auto row = entry(QString::number(rows.size()), rows.size(), file.fileName());
            row["localPath"] = file.absoluteFilePath();
            row["thumbnailKind"] = "text";
            row["size"] = file.size();
            row["contentVersion"] = QString::number(file.lastModified().toMSecsSinceEpoch());
            rows.append(row);
        }
        QVERIFY(!rows.isEmpty());
        for (bool warm : {false, true}) {
            QQmlEngine engine;
            auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
            auto *manager = runtime->findChild<DecodeManager *>();
            manager->setImageCacheMode(CacheUsageMode::On);
            auto *session = runtime->createExternalSession("text-bench");
            QVERIFY(session->applyExternalCatalog(rows, 1));
            auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
            const int role = model->roleNames().key("imageFileRole", -1);
            QList<ImageDecodeRequest> requests, delivered;
            for (int i = 0; i < rows.size(); ++i) {
                auto *item = model->index(i).data(role).value<ImageFile *>();
                requests.append({.info = item->info(), .targetSize = QSize(320, 400), .highPriority = true});
            }
            QElapsedTimer timer;
            qint64 readyNs = 0;
            int hits = 0;
            QEventLoop wait;
            connect(manager, &DecodeManager::imageReady, &wait,
                    [&](const ImageDecodeRequest &request, const QImage &image, const DecodedImageInfo &info) {
                if (!image.isNull()) {
                    delivered.append(request);
                    hits += info.isFromCache;
                    readyNs = timer.nsecsElapsed();
                    if (delivered.size() == requests.size())
                        wait.quit();
                }
            });
            timer.start();
            model->decodeImages(requests);
            QTimer::singleShot(10000, &wait, &QEventLoop::quit);
            if (delivered.size() < requests.size())
                wait.exec();
            QCOMPARE(delivered.size(), requests.size());
            QCOMPARE(hits, warm ? requests.size() : 0);
            timer.restart();
            model->decodeImages(requests);
            const qint64 memoryNs = timer.nsecsElapsed();
            QCOMPARE(runtime->thumbnailCacheHitCount(), quint64(requests.size()));
            qInfo() << "THUMB_BENCH" << (warm ? "disk" : "cold") << "pages" << requests.size()
                    << "ready_ms" << readyNs / 1e6 << "memory_ms" << memoryNs / 1e6;
            for (const auto &request : delivered)
                QTRY_VERIFY_WITH_TIMEOUT(PersistentDerivedImageCache::hasImage(request), 5000);
            runtime->shutdown();
        }
    }

    void folderPreviewNaturalSortCanRunConcurrently() {
        constexpr int workerCount = 16;
        std::atomic_int ready{0};
        std::atomic_bool start{false};
        std::atomic_bool sortedCorrectly{true};
        std::vector<std::thread> workers;
        workers.reserve(workerCount);
        for (int worker = 0; worker < workerCount; ++worker) {
            workers.emplace_back([&] {
                ready.fetch_add(1, std::memory_order_release);
                while (!start.load(std::memory_order_acquire)) {
                    std::this_thread::yield();
                }
                const QStringList names{
                    QStringLiteral("img10.jpg"), QStringLiteral("img2.jpg"),
                    QStringLiteral("img1.jpg")};
                const QStringList expected{
                    QStringLiteral("img1.jpg"), QStringLiteral("img2.jpg"),
                    QStringLiteral("img10.jpg")};
                for (int iteration = 0; iteration < 32; ++iteration) {
                    if (selectFolderPreviewNames(names) != expected) {
                        sortedCorrectly.store(false, std::memory_order_relaxed);
                        return;
                    }
                }
            });
        }
        const auto readyDeadline = std::chrono::steady_clock::now()
            + std::chrono::seconds(5);
        while (ready.load(std::memory_order_acquire) != workerCount
               && std::chrono::steady_clock::now() < readyDeadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const bool allWorkersReady =
            ready.load(std::memory_order_acquire) == workerCount;
        start.store(true, std::memory_order_release);
        for (auto &worker : workers) worker.join();
        QVERIFY(allWorkersReady);
        QVERIFY(sortedCorrectly.load(std::memory_order_relaxed));
    }

    void thumbnailsCanBeDisabledWithoutDroppingSession() {
        QQmlEngine engine;
        auto provider =
            QSharedPointer<BlockingCatalogProbeProvider>::create();
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(
            &engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("thumbnail-policy-test"));
        QVERIFY(session);
        const int propertyIndex = session->metaObject()->indexOfProperty(
            "thumbnailsEnabled");
        QVERIFY2(propertyIndex >= 0,
                 "GallerySession must expose the native thumbnail policy");
        QCOMPARE(session->property("thumbnailsEnabled").toBool(), true);

        QVariantMap image = entry(QStringLiteral("image"), 0,
                                  QStringLiteral("still.png"), true);
        image.insert(QStringLiteral("resourceId"),
                     QStringLiteral("network/still.png"));
        image.insert(QStringLiteral("sourceKey"),
                     QStringLiteral("network/unchanged"));
        image.insert(QStringLiteral("contentVersion"),
                     QStringLiteral("v1"));
        image.insert(QStringLiteral("versionStrength"),
                     QStringLiteral("strong"));
        image.insert(QStringLiteral("storageClass"),
                     QStringLiteral("network"));
        image.insert(QStringLiteral("accessProfile"),
                     QStringLiteral("thumbnail-policy-test"));
        image.insert(QStringLiteral("mimeType"),
                     QStringLiteral("image/png"));
        QVERIFY(session->applyExternalCatalog({image}, 1));
        auto *catalog = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(catalog);

        catalog->requestImageMetadata({0}, true);
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->unchangedProbeEntered.load(std::memory_order_acquire),
            5000);
        QVERIFY(session->setProperty("thumbnailsEnabled", false));
        QCOMPARE(session->property("thumbnailsEnabled").toBool(), false);
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->unchangedProbeCanceled.load(std::memory_order_acquire),
            3000);
        QTRY_COMPARE_WITH_TIMEOUT(catalog->metadataPendingRequestCount(), 0,
                                  3000);

        const int canceledProbeCalls = provider->unchangedProbeCalls.load(
            std::memory_order_acquire);
        const quint64 canceledMetadataBatches =
            catalog->metadataSubmittedBatchCount();
        catalog->requestImageMetadata({0}, true);
        session->ensurePreviews();
        QTest::qWait(80);
        QCOMPARE(provider->unchangedProbeCalls.load(
                     std::memory_order_acquire), canceledProbeCalls);
        QCOMPARE(catalog->metadataSubmittedBatchCount(),
                 canceledMetadataBatches);
        QVERIFY(!catalog->hasPublishedThumbnails());
        QCOMPARE(runtime->thumbnailCachePendingRequestCount(), qsizetype(0));

        provider->releaseUnchangedProbe.store(true,
                                              std::memory_order_release);

        // Viewer decoding is independent from the panel-preview provider and
        // must remain available while panel thumbnails are disabled.
        QTemporaryDir viewerDirectory;
        QVERIFY(viewerDirectory.isValid());
        const QString viewerPath = viewerDirectory.filePath(
            QStringLiteral("viewer-still.png"));
        QImage viewerImage(96, 64, QImage::Format_RGBA8888);
        viewerImage.fill(Qt::darkGreen);
        QVERIFY(viewerImage.save(viewerPath, "PNG"));
        auto *viewerSession = runtime->createSession(
            QStringLiteral("thumbnail-policy-viewer"));
        QVERIFY(viewerSession);
        QVERIFY(viewerSession->setProperty("thumbnailsEnabled", false));
        QVERIFY(viewerSession->cd(viewerDirectory.path()) >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(viewerSession->model()->rowCount(), 1,
                                  5000);
        viewerSession->activateIndex(0);
        viewerSession->setViewerOpen(true);
        viewerSession->requestViewer(64, 64);
        QTRY_VERIFY_WITH_TIMEOUT(
            !viewerSession->viewerSourceAt(0).isEmpty(), 10000);

        auto *otherSession = runtime->createExternalSession(
            QStringLiteral("thumbnail-policy-peer"));
        QVERIFY(otherSession);
        QVariantMap otherImage = image;
        otherImage.insert(QStringLiteral("entryId"),
                          QStringLiteral("peer-image"));
        otherImage.insert(QStringLiteral("resourceId"),
                          QStringLiteral("network/peer.png"));
        otherImage.insert(QStringLiteral("sourceKey"),
                          QStringLiteral("network/peer"));
        otherImage.insert(QStringLiteral("accessProfile"),
                          QStringLiteral("thumbnail-policy-peer"));
        QVERIFY(otherSession->applyExternalCatalog({otherImage}, 1));
        auto *otherCatalog = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            otherSession->model());
        QVERIFY(otherCatalog);
        otherCatalog->requestImageMetadata({0}, true);
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->otherProbeCalls.load(std::memory_order_acquire) > 0,
            5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            otherCatalog->metadataSubmittedBatchCount() > 0, 5000);

        QVERIFY(session->setProperty("thumbnailsEnabled", true));
        catalog->requestImageMetadata({0}, true);
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->unchangedProbeCalls.load(std::memory_order_acquire)
                > canceledProbeCalls,
            5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            catalog->metadataSubmittedBatchCount() > 0, 5000);
        runtime->shutdown();
    }

    void galleryPreferencesDefaultsAndDecoderInventory() {
        QTemporaryDir dir;
        const auto oldFormat = QSettings::defaultFormat();
        const auto oldOrganization = QCoreApplication::organizationName();
        const auto oldApplication = QCoreApplication::applicationName();
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
        QCoreApplication::setOrganizationName("GalleryPreferencesTests");
        QCoreApplication::setApplicationName("isolated-preferences");
        const auto restore = qScopeGuard([=] {
            QSettings::setDefaultFormat(oldFormat);
            QCoreApplication::setOrganizationName(oldOrganization);
            QCoreApplication::setApplicationName(oldApplication);
        });
        DecodeManager decoder(nullptr, 4);
        ZoinGallery::GalleryPreferences preferences(&decoder, false);
        QCOMPARE(preferences.values().value("diskLimitMiB").toInt(), 512);
        QVERIFY(!preferences.animateResizing());
        QVERIFY(preferences.showCheckerboard());
        QSignalSpy checkerboardChanged(&preferences, &ZoinGallery::GalleryPreferences::changed);
        preferences.setShowCheckerboard(false);
        QCOMPARE(checkerboardChanged.count(), 1);
        QVERIFY(!preferences.showCheckerboard());
        QVERIFY(!QSettings().value("Gallery/showCheckerboard", true).toBool());
        preferences.setShowCheckerboard(false);
        QCOMPARE(checkerboardChanged.count(), 1);
        ZoinGallery::GalleryPreferences restoredCheckerboard(&decoder, false);
        QVERIFY(!restoredCheckerboard.showCheckerboard());
        preferences.setShowCheckerboard(true);
        int lastPriority = std::numeric_limits<int>::max();
        const auto inventory = preferences.decoders();
        QVERIFY(inventory.size() >= 8);
        for (const auto &value : inventory) {
            const auto row = value.toMap();
            QVERIFY(!row.value("library").toString().isEmpty());
            QVERIFY(!row.value("formats").toStringList().isEmpty());
            QVERIFY(row.value("priority").toInt() <= lastPriority);
            lastPriority = row.value("priority").toInt();
        }
        auto invalid = preferences.values();
        invalid["diskLimitMiB"] = 0;
        QVERIFY(!preferences.apply(invalid));
        QCOMPARE(preferences.values().value("diskLimitMiB").toInt(), 512);
        auto changed = preferences.values();
        changed["diskLimitMiB"] = 4096;
        changed["imageMode"] = 2;
        changed["folderMode"] = 1;
        changed["animateResizing"] = true;
        // A read-only usage poll must not block an explicit settings change.
        preferences.refresh();
        QVERIFY(!preferences.busy());
        QVERIFY2(preferences.apply(changed), qPrintable(preferences.error()));
        QTRY_VERIFY(!preferences.busy());
        QCOMPARE(PersistentDerivedImageCache::byteBudget(), 4096LL * 1024 * 1024);
        QCOMPARE(decoder.imageCacheMode(), CacheUsageMode::OnlyCache);
        QCOMPARE(QSettings().value("Cache/diskLimitMiB").toInt(), 4096);
        QVERIFY(preferences.animateResizing());
        QSignalSpy cleared(&preferences, &ZoinGallery::GalleryPreferences::cacheCleared);
        preferences.refresh();
        preferences.clearCache();
        QVERIFY(preferences.busy());
        QCOMPARE(cleared.size(), 0);
        QTRY_COMPARE(cleared.size(), 1);
        QVERIFY(!preferences.busy());
        PersistentDerivedImageCache::setByteBudget(512LL * 1024 * 1024);
    }

    void directorySnapshotCacheBudgetAndBatch() {
        using namespace ZoinGallery;
        DirectoryPreviewCache cache(4096);
        DirectoryPreviewSnapshot sample;
        sample.state = DirectoryPreviewState::HasImages;
        sample.children.append({"photo.png", "source", "version", 10, 20,
            {180, 120}, {90, 60}, "transform"});
        for (int i = 0; i < 100; ++i) cache.store(QString::number(i), sample);
        QVERIFY(cache.retainedBytes() <= cache.byteBudget());
        QCOMPARE(cache.snapshot("0").state, DirectoryPreviewState::Unknown);
        QCOMPARE(cache.snapshot("99").children[0].originalSize, QSize(180, 120));
        QCOMPARE(cache.snapshot("99").children[0].thumbnailSize, QSize(90, 60));
        cache.store("empty", {DirectoryPreviewState::Empty, {}});
        QCOMPARE(cache.states({"empty", "99", "missing"}).size(), 2);
        QCOMPARE(cache.snapshot("empty").state, DirectoryPreviewState::Empty);
        cache.clear();
        QCOMPARE(cache.count(), 0);
        QCOMPARE(cache.retainedBytes(), 0);

        DirectoryPreviewCache runtimeCache;
        QCOMPARE(runtimeCache.byteBudget(), 8LL * 1024 * 1024);
        QStringList keys;
        for (int i = 0; i < 38; ++i) {
            keys.append(QString::number(i));
            runtimeCache.store(keys.last(), sample);
        }
        QList<qint64> elapsed;
        for (int i = 0; i < 20; ++i) {
            QElapsedTimer timer;
            timer.start();
            const auto states = runtimeCache.states(keys);
            elapsed.append(timer.nsecsElapsed());
            QCOMPARE(states.size(), 38);
        }
        std::sort(elapsed.begin(), elapsed.end());
        qInfo() << "38-folder RAM batch p95 ns" << elapsed[18];
        QVERIFY(elapsed[18] <= 2000000);
    }

    void directorySnapshotsSurviveEvictionAndShareAcrossPanels() {
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.jpg"};
        const auto unblock = qScopeGuard([&] { provider->block = false; });
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("directory-snapshot-owner");
        QVariantList folders;
        QList<int> rows;
        for (int i = 0; i < 38; ++i) { folders.append(previewFolder(i)); rows.append(i); }
        QVERIFY(session->applyExternalCatalog(folders, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestDirectoryPreviews(rows);
        const auto ready = [&] {
            int count = 0;
            for (int row : rows) count += model->directoryPreviewAvailable(row);
            return count;
        };
        QTRY_COMPARE(ready(), 38);
        QPointer<QAbstractItemModel> evicted = model->directoryPreviewModel(0);
        QVERIFY(evicted);
        QVERIFY(session->applyExternalCatalog({}, 2));
        QTRY_COMPARE(provider->leases.load(), 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!evicted);
        provider->block = true;
        const int oldRequests = provider->enumerations.load();
        QVERIFY(session->applyExternalCatalog(folders, 3));
        // No demand, ImageFile creation, disk or VFS is needed to restore any
        // row, including the six whose heavy models were evicted.
        QCOMPARE(ready(), 38);
        QCOMPARE(provider->enumerations.load(), oldRequests);
        auto *other = runtime->createExternalSession("directory-snapshot-other");
        QVERIFY(other->applyExternalCatalog(folders, 1));
        auto *otherModel = qobject_cast<ZoinGallery::ExternalCatalogModel *>(other->model());
        for (int row : rows) {
            QCOMPARE(otherModel->data(otherModel->index(row), ZoinGallery::ExternalCatalogModel::VisualSnapshotRole)
                .toMap().value("folderPreviewState").toInt(), 2);
        }
        auto replacement = previewFolder(0, 4);
        auto descriptor = replacement["directorySource"].toMap();
        descriptor["sourceKey"] = "another-vfs-session/folder-0";
        replacement["directorySource"] = descriptor;
        QVERIFY(other->applyExternalCatalog({replacement}, 2));
        QVERIFY(!otherModel->directoryPreviewAvailable(0));
        model->requestDirectoryPreviews(rows);
        QTRY_COMPARE(provider->enumerations.load(), oldRequests + 2);
        QTest::qWait(60);
        QCOMPARE(provider->enumerations.load(), oldRequests + 2);
        session->shutdown();
        QTRY_COMPARE(provider->leases.load(), 0);
        QVERIFY(other->applyExternalCatalog(folders, 3));
        QVERIFY(otherModel->directoryPreviewAvailable(0));
        otherModel->clearDirectoryPreviews();
        QVERIFY(!otherModel->directoryPreviewAvailable(0));
    }

    void emptyFoldersDoNotEvictVisibleDirectoryArtwork() {
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.png"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("directory-mixed-preview");
        QVariantList folders;
        QList<int> rows;
        for (int i = 0; i < 40; ++i) {
            folders.append(previewFolder(i));
            rows.append(i);
        }
        QVERIFY(session->applyExternalCatalog(folders, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        model->requestDirectoryPreviews({0});
        QTRY_VERIFY(model->directoryPreviewAvailable(0));
        QPointer<QAbstractItemModel> withPhoto = model->directoryPreviewModel(0);
        QVERIFY(withPhoto);
        provider->names.clear();
        model->requestDirectoryPreviews(rows);
        const auto emptyCount = [&] {
            int count = 0;
            for (int row : rows) {
                const auto state = model->data(model->index(row), ZoinGallery::ExternalCatalogModel::VisualSnapshotRole)
                    .toMap().value("folderPreviewState").toInt();
                count += state == int(ZoinGallery::DirectoryPreviewState::Empty);
            }
            return count;
        };
        QTRY_COMPARE(emptyCount(), 39);
        QVERIFY(session->applyExternalCatalog({}, 2));
        QTRY_COMPARE(provider->leases.load(), 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(withPhoto);
        QVERIFY(session->applyExternalCatalog(folders, 3));
        QCOMPARE(model->directoryPreviewModel(0), withPhoto.data());
        int retained = 0;
        for (int row : rows) retained += model->directoryPreviewModel(row) != nullptr;
        QVERIFY(retained <= 32);
    }

    void directoryPreviewDemandFollowsFolderIdentityAcrossReorder() {
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.jpg"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession(
            QStringLiteral("directory-reorder-demand"));
        QVERIFY(session->applyExternalCatalog(
            {previewFolder(0), previewFolder(1)}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        // This is the no-snapshot configuration used by the fast path. A
        // row-only demand must still survive a catalog reorder without
        // retiring the folder model and its already decoded children.
        model->setDirectoryCacheMode(0);
        model->requestDirectoryPreviews({0});
        QTRY_VERIFY(model->directoryPreviewAvailable(0));
        QPointer<QAbstractItemModel> children =
            model->directoryPreviewModel(0);
        QVERIFY(children);
        const int enumerations = provider->enumerations.load();

        auto movedFirst = previewFolder(1);
        movedFirst[QStringLiteral("index")] = 0;
        auto movedSecond = previewFolder(0);
        movedSecond[QStringLiteral("index")] = 1;
        QVERIFY(session->applyExternalCatalog(
            {movedFirst, movedSecond}, 2));
        QTest::qWait(20);
        model->requestDirectoryPreviews({1});

        QVERIFY(children);
        QCOMPARE(model->directoryPreviewModel(1), children.data());
        QVERIFY(model->directoryPreviewAvailable(1));
        QCOMPARE(provider->enumerations.load(), enumerations);
        session->shutdown();
    }

    void directorySnapshotRestoresGeometryAndPixelsAfterEviction() {
        QTemporaryDir directory;
        const QString path = directory.filePath("photo.png");
        QImage source(180, 120, QImage::Format_RGB32);
        source.fill(Qt::blue);
        QVERIFY(source.save(path));
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.png"};
        provider->imagePath = path;
        const auto unblock = qScopeGuard([&] { provider->block = false; });
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("directory-evicted-pixels");
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestDirectoryPreviews({0});
        QTRY_VERIFY(model->directoryPreviewAvailable(0));
        auto *children = qobject_cast<ZoinGallery::ExternalCatalogModel *>(model->directoryPreviewModel(0));
        children->requestImageMetadata({0}, true);
        QTRY_COMPARE(children->imageOriginalSizeAt(0), source.size());
        auto *first = children->data(children->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
        auto *decoder = runtime->findChild<DecodeManager *>();
        QSignalSpy decoded(decoder, &DecodeManager::imageReady);
        children->decodeImages({{.info = first->info(), .targetSize = QSize(90, 60)}});
        QTRY_VERIFY(!first->imageIdUrl().isEmpty());
        const auto url = first->imageIdUrl();
        const int decodedCount = decoded.size();
        QPointer<QAbstractItemModel> oldChildren = children;
        provider->block = true;
        QVariantList evictionCatalog;
        for (int i = 0; i < 40; ++i) {
            auto folder = previewFolder(i + 100);
            folder["index"] = i;
            evictionCatalog.append(folder);
        }
        QVERIFY(session->applyExternalCatalog(evictionCatalog, 2));
        for (int i = 0; i < 40; ++i) model->requestDirectoryPreviews({i});
        QVERIFY(session->applyExternalCatalog({}, 3));
        QTest::qWait(50);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!oldChildren);
        QTRY_COMPARE(provider->leases.load(), 0);
        QVERIFY(session->applyExternalCatalog({previewFolder(0, 4)}, 4));
        QVERIFY(model->directoryPreviewAvailable(0));
        model->requestDirectoryPreviews({0});
        children = qobject_cast<ZoinGallery::ExternalCatalogModel *>(model->directoryPreviewModel(0));
        QVERIFY(children);
        QCOMPARE(children->imageOriginalSizeAt(0), source.size());
        first = children->data(children->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(!first->info().source.isValid());
        children->decodeImages({{.info = first->info(), .targetSize = QSize(90, 60)}});
        QCOMPARE(first->imageIdUrl(), url);
        QTest::qWait(60);
        QCOMPARE(decoded.size(), decodedCount);
        // Revalidation replaces authority while preserving matching objects,
        // geometry and already displayed pixels.
        provider->block = false;
        QTRY_COMPARE(provider->leases.load(), 1);
        QCOMPARE(children->data(children->index(0), FileListModel::ImageFileRole).value<ImageFile *>(), first);
        QCOMPARE(first->fullSize(), source.size());
        QCOMPARE(first->imageIdUrl(), url);
        QCOMPARE(decoded.size(), decodedCount);
    }

    void directoryLateRepliesKeepSlotsAndCannotPopulateSnapshots() {
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.jpg"};
        provider->blockResolve = true;
        const auto unblock = qScopeGuard([&] { provider->blockResolve = false; });
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("directory-late-reply");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 1));
        model->requestDirectoryPreviews({0});
        QTRY_COMPARE(provider->resolutions.load(), 1);
        auto replacement = previewFolder(0, 2);
        auto descriptor = replacement["directorySource"].toMap();
        descriptor["sourceKey"] = "replacement-source";
        replacement["directorySource"] = descriptor;
        QVERIFY(session->applyExternalCatalog({replacement}, 2));
        model->requestDirectoryPreviews({0});
        QTRY_COMPARE(provider->resolutions.load(), 2);
        QVERIFY(session->applyExternalCatalog({}, 3));
        auto *other = runtime->createExternalSession("directory-after-late-reply");
        QVERIFY(other->applyExternalCatalog({previewFolder(1)}, 1));
        auto *otherModel = qobject_cast<ZoinGallery::ExternalCatalogModel *>(other->model());
        otherModel->requestDirectoryPreviews({0});
        QTest::qWait(60);
        QCOMPARE(provider->enumerations.load(), 2);
        QVERIFY(!otherModel->directoryPreviewAvailable(0));
        provider->blockResolve = false;
        QTRY_VERIFY(otherModel->directoryPreviewAvailable(0));
        QTRY_COMPARE(provider->leases.load(), 1);
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 4));
        QVERIFY(!model->directoryPreviewAvailable(0));
        QVERIFY(session->applyExternalCatalog({replacement}, 5));
        QVERIFY(!model->directoryPreviewAvailable(0));
        delete session;
        QVERIFY(otherModel->directoryPreviewAvailable(0));
        QCOMPARE(provider->leases.load(), 1);
        other->shutdown();
        QTRY_COMPARE(provider->leases.load(), 0);
    }

    void directoryPreviewSurvivesNavigationWithoutAuthority() {
        QTemporaryDir directory;
        QImage source(180, 120, QImage::Format_RGB32);
        source.fill(Qt::blue);
        QVERIFY(source.save(directory.filePath("one.png")));
        QVERIFY(source.save(directory.filePath("two.png")));
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"one.png", "two.png"};
        provider->imagePath = directory.path();
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("directory-history");
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestDirectoryPreviews({0});
        QTRY_VERIFY(model->directoryPreviewAvailable(0));
        QPointer<ZoinGallery::ExternalCatalogModel> children =
            qobject_cast<ZoinGallery::ExternalCatalogModel *>(model->directoryPreviewModel(0));
        QVERIFY(children);
        children->requestImageMetadata({0, 1}, true);
        QTRY_COMPARE(children->imageOriginalSizeAt(0), source.size());
        QTRY_COMPARE(children->imageOriginalSizeAt(1), source.size());
        auto *first = children->data(children->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
        auto *second = children->data(children->index(1), FileListModel::ImageFileRole).value<ImageFile *>();
        auto *decoder = runtime->findChild<DecodeManager *>();
        QSignalSpy decoded(decoder, &DecodeManager::imageReady);
        children->decodeImages({{.info = first->info(), .targetSize = QSize(90, 60)},
                                {.info = second->info(), .targetSize = QSize(90, 60)}});
        QTRY_COMPARE(decoded.size(), 2);
        QVERIFY(!first->imageIdUrl().isEmpty());
        QVERIFY(!second->imageIdUrl().isEmpty());
        const auto firstUrl = first->imageIdUrl();
        const auto secondUrl = second->imageIdUrl();
        QSignalSpy resized(first, &ImageFile::fullSizeChanged);
        QSignalSpy resumedReads(children, &QAbstractItemModel::dataChanged);
        QVERIFY(session->applyExternalCatalog({}, 2));
        QTRY_COMPARE(provider->leases.load(), 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(children);
        provider->block = true;
        QVERIFY(session->applyExternalCatalog({previewFolder(0, 3)}, 3));
        model->requestDirectoryPreviews({0});
        QCOMPARE(model->directoryPreviewModel(0), children.data());
        QVERIFY(model->directoryPreviewAvailable(0));
        // The folder frame must be recoverable before a new QML Image has
        // emitted Ready. Existing provider publications are sufficient.
        QVERIFY(children->property("hasPublishedThumbnails").toBool());
        QCOMPARE(first->imageIdUrl(), firstUrl);
        QCOMPARE(second->imageIdUrl(), secondUrl);
        QTRY_COMPARE(provider->enumerations.load(), 2);
        provider->block = false;
        QTRY_COMPARE(provider->leases.load(), 1);
        QTest::qWait(100);
        QCOMPARE(first->imageIdUrl(), firstUrl);
        QCOMPARE(second->imageIdUrl(), secondUrl);
        QCOMPARE(first->fullSize(), source.size());
        QCOMPARE(resized.size(), 0);
        QCOMPARE(decoded.size(), 2);
        bool requestedThumbnails = false;
        for (const auto &change : resumedReads) {
            const auto roles = change.at(2).value<QList<int>>();
            QVERIFY2(!roles.contains(FileListModel::ImageFullSizeRole),
                     "Resuming reads must not advertise unchanged image dimensions");
            requestedThumbnails |= roles.contains(FileListModel::ImageIdUrlRole);
        }
        QVERIFY(requestedThumbnails);
        model->shutdown();
    }

    void directorySparseRefreshAndCanceledDemand() {
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"image.jpg"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("sparse-directories");
        QVariantMap catalog{{"catalogRowsDeferred", true}, {"totalCount", 1000}, {"currentPath", "/root"}};
        QVERIFY(session->applyExternalCatalog({previewFolder(40)}, 1, catalog));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestDirectoryPreviews({40});
        QTRY_VERIFY(model->directoryPreviewAvailable(40));
        auto *children = model->directoryPreviewModel(40);
        catalog["catalogDelta"] = QVariantMap{{"baseCatalogRevision", 1}, {"oldTotalCount", 1000},
            {"ranges", QVariantList{QVariantMap{{"oldIndex",0},{"index",0},{"count",1000}}}}};
        QVERIFY(session->applyExternalCatalog({previewFolder(40, 2)}, 2, catalog));
        QTRY_COMPARE(provider->enumerations.load(), 2);
        QTRY_COMPARE(provider->leases.load(), 1);
        QCOMPARE(model->directoryPreviewModel(40), children);
        provider->block = true;
        model->requestDirectoryPreviews({});
        model->requestDirectoryPreviews({40});
        QTRY_COMPARE(provider->enumerations.load(), 3);
        model->requestDirectoryPreviews({});
        QVERIFY(session->applyExternalCatalog({}, 3, {{"currentPath", "/other"}}));
        QTRY_COMPARE(provider->leases.load(), 0);
        QVERIFY(!model->directoryPreviewModel(40));
    }

    void videoRowsStayInCatalogOrderAndRemainSeparateFromImages() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
        options.enableVideoPlayback = true;
#endif
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("video-viewer-catalog"));
        QVERIFY(session);
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
        auto *playbackController = session->videoPlaybackController();
        QVERIFY(playbackController);
        QTRY_VERIFY_WITH_TIMEOUT(
            session->videoPlaybackAvailable()
                || playbackController->property("state").toString()
                    == QStringLiteral("unavailable"),
            5000);
#endif

        auto still = entry(QStringLiteral("still"), 0,
                           QStringLiteral("still.png"), true);
        auto video = entry(QStringLiteral("video"), 1,
                           QStringLiteral("clip.mp4"));
        video.insert(QStringLiteral("thumbnailKind"),
                     QStringLiteral("video"));
        auto text = entry(QStringLiteral("text"), 2,
                          QStringLiteral("notes.txt"));
        auto finalStill = entry(QStringLiteral("final-still"), 3,
                                QStringLiteral("final.png"), true);
        QVERIFY(session->applyExternalCatalog(
            {still, video, text, finalStill}, 10));

        QVERIFY(session->isImageAt(0));
        QVERIFY(session->isVideoAt(1));
        QVERIFY(!session->isImageAt(1));
        QVERIFY(!session->isViewableAt(2));
        QCOMPARE(session->isViewableAt(1),
                 session->videoPlaybackAvailable());
        QCOMPARE(session->adjacentViewableIndex(0, 1),
                 session->videoPlaybackAvailable() ? 1 : 3);
        QCOMPARE(session->adjacentViewableIndex(1, 1), 3);
        QCOMPARE(session->adjacentViewableIndex(3, -1),
                 session->videoPlaybackAvailable() ? 1 : 0);

        if (session->videoPlaybackAvailable()) {
            const QVariantMap source = session->videoSourceAt(1);
            QVERIFY(!source.value(QStringLiteral("identity")).toString().isEmpty());
            QCOMPARE(source.value(QStringLiteral("entryId")).toString(),
                     QStringLiteral("video"));
            QCOMPARE(source.value(QStringLiteral("path")).toString(),
                     video.value(QStringLiteral("localPath")).toString());
            QVERIFY(session->applyExternalCatalog(
                {finalStill, video, still, text}, 11));
            QCOMPARE(session->videoSourceAt(1).value(
                         QStringLiteral("identity")),
                     source.value(QStringLiteral("identity")));
        }

        runtime->shutdown();
    }

#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    void ffmpegAudioBuffersContinueWhenPlayerIsReplaced() {
        const QString fixturePath = QStringLiteral(ZOIN_TEST_VIDEO_PATH);
        QVERIFY(QFileInfo::exists(fixturePath));

        QAudioBufferOutput decodedAudio;
        int decodedFrameCount = 0;
        connect(&decodedAudio, &QAudioBufferOutput::audioBufferReceived, this,
                [&decodedFrameCount](const QAudioBuffer &buffer) {
            if (buffer.isValid())
                decodedFrameCount += buffer.frameCount();
        });

        for (int sourceIndex = 0; sourceIndex < 3; ++sourceIndex) {
            const int baseline = decodedFrameCount;
            {
                QAudioOutput audioOutput;
                audioOutput.setVolume(0.0); // Decode without test sound.
                QMediaPlayer player;
                player.setAudioOutput(&audioOutput);
                player.setAudioBufferOutput(&decodedAudio);
                player.setSource(QUrl::fromLocalFile(fixturePath));
                player.play();
                QTRY_VERIFY_WITH_TIMEOUT(decodedFrameCount > baseline, 10000);
                player.stop();
            }
        }
    }

    void videoContactSheetCacheHitRestoresEvictedPoster() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.enableVideoPlayback = true;
        // Both images fit individually, but the contact sheet evicts the
        // first-frame poster when they share this small memory budget.
        options.thumbnailCacheByteBudget = 96 * 64 * 4;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("video-poster-eviction");
        QVERIFY(session);
        const QString path = QStringLiteral(ZOIN_TEST_VIDEO_PATH);
        auto video = entry("video", 0, "video.mp4");
        video["localPath"] = path;
        video["size"] = QFileInfo(path).size();
        video["thumbnailKind"] = "video";
        video["contentVersion"] = "poster-eviction-v1";
        video["versionStrength"] = "localStat";
        video["sourceKey"] = "poster-eviction-source";
        QVERIFY(session->applyExternalCatalog({video}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const int role = model->roleNames().key("imageFileRole", -1);
        auto *item = model->data(model->index(0, 0), role).value<ImageFile *>();
        QVERIFY(item);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        QSignalSpy ready(decoder, &DecodeManager::imageReady);
        ImageDecodeRequest request;
        request.info = item->info();
        request.targetSize = QSize(96, 54);
        model->decodeImages({request});
        QTRY_VERIFY_WITH_TIMEOUT(ready.size() >= 2, 10000);
        bool generatedPoster = false;
        for (const auto &delivery : ready) {
            const auto decoded = delivery.at(0).value<ImageDecodeRequest>();
            if (decoded.videoPosterRequest) {
                generatedPoster = true;
                const QByteArray cached = PersistentImageCache::createImageForCache(
                    decoded, delivery.at(1).value<QImage>());
                QVERIFY(!cached.isEmpty());
                PersistentImageCache::storeImage(decoded, cached);
            }
        }
        QVERIFY(generatedPoster);
        QVERIFY(!model->videoThumbnailUrlAt(0).isEmpty());
        QVERIFY(model->videoPosterUrlAt(0).isEmpty());
        QVERIFY(runtime->thumbnailCacheEvictionCount() > 0);
        const int deliveries = ready.size();
        decoder->setImageCacheMode(CacheUsageMode::On);
        model->decodeImages({request});
        QTRY_VERIFY_WITH_TIMEOUT(!model->videoPosterUrlAt(0).isEmpty(), 5000);
        QCOMPARE(ready.size(), deliveries + 1);
        QVERIFY(ready.last().at(0).value<ImageDecodeRequest>().videoPosterRequest);
        QVERIFY(ready.last().at(2).value<DecodedImageInfo>().isFromCache);
        runtime->shutdown();
    }

    void videoMuteSurvivesClosingAndOpeningFilesFromAnotherSession() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString firstFile = QStringLiteral(ZOIN_TEST_VIDEO_PATH);
        const QString secondFile = directory.filePath(QStringLiteral("second.mp4"));
        QVERIFY(QFile::copy(firstFile, secondFile));

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.enableVideoPlayback = true;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto playback = [&](const QString &name) {
            auto *session = runtime->createExternalSession(name);
            return qobject_cast<ZoinGallery::VideoPlaybackController *>(
                session ? session->videoPlaybackController() : nullptr);
        };
        auto *first = playback(QStringLiteral("video-mute-first-panel"));
        QVERIFY(first);
        QTRY_VERIFY_WITH_TIMEOUT(first->available(), 5000);
        ZoinGallery::ViewerVideoFrameSource frames;
        first->setFrameSource(&frames);
        const auto source = [](const QString &path) {
            return QVariantMap{{QStringLiteral("identity"), path},
                               {QStringLiteral("path"), path}};
        };
        first->openSource(source(firstFile), QStringLiteral("manual"));
        QTRY_COMPARE_WITH_TIMEOUT(first->state(), QStringLiteral("ready"), 10000);
        QVERIFY(first->muted());
        first->playPause();
        QTRY_VERIFY_WITH_TIMEOUT(frames.hasFrame(), 5000);
        QVERIFY(!frames.findChild<QVideoSink *>());
        first->toggleMute();
        QVERIFY(!first->muted());
        first->stop();
        QVERIFY(!frames.hasFrame());

        auto *second = playback(QStringLiteral("video-mute-second-panel"));
        QVERIFY(second);
        QTRY_VERIFY_WITH_TIMEOUT(second->available(), 5000);
        second->openSource(source(secondFile), QStringLiteral("manual"));
        QTRY_COMPARE_WITH_TIMEOUT(second->state(), QStringLiteral("ready"), 10000);
        QVERIFY(!second->muted());
        second->toggleMute();
        second->stop();
        first->openSource(source(firstFile), QStringLiteral("autoplay-sound"));
        QTRY_VERIFY_WITH_TIMEOUT(first->playing(), 5000);
        QVERIFY(first->muted());
    }

    void videoSubtitleFormatsDialogue_data() {
        QTest::addColumn<QString>("dialogue");
        QTest::addColumn<QString>("reference");
        QTest::addColumn<int>("alignment");
        QTest::addColumn<bool>("explicitWeight");

        QTest::newRow("two speakers") << QStringLiteral("- It's nine o'clock.\n- {\\i1}And?{\\i0}")
            << QStringLiteral("- It's nine o'clock.<br>- <i>And?</i>") << 2 << false;
        QTest::newRow("overlapping emphasis") << QStringLiteral(R"({\b1\i1}A{\i0\u1}B{\b0\s1}C{\r}D)")
            << QStringLiteral("<b><i>A</i><u>B</u></b><u><s>C</s></u>D") << 2 << true;
        QTest::newRow("weight and reset") << QStringLiteral(R"({\b700}A{\b400}B{\i1}C{\rDefault}D)")
            << QStringLiteral("<b>A</b>B<i>C</i>D") << 2 << true;
        QTest::newRow("primary color and alignment") << QStringLiteral(R"({\an8\1c&H0080FF&}A{\c\an2}B)")
            << QStringLiteral("<font color='#ff8000'>A</font>B") << 8 << false;
        QTest::newRow("breaks and literal text") << QStringLiteral("  <i>&</i>\\Nשלום\\h🙂\r\n\\{x\\} {aside}")
            << QStringLiteral("&#32;&#32;&lt;i&gt;&amp;&lt;/i&gt;<br>שלום&nbsp;🙂<br>{x} {aside}") << 2 << false;
        QTest::newRow("literal image markup") << QStringLiteral("<img src='still.png'>  2 < 3")
            << QStringLiteral("&lt;img src='still.png'&gt;&#32;&#32;2 &lt; 3") << 2 << false;
        QTest::newRow("effects and drawing") << QStringLiteral(R"({\an3\bord2\shad1\t(0,250,\clip(1,2,3,4)\i1)}A{\p1}m 0 0 l 2 2{\p0}B)")
            << QStringLiteral("AB") << 3 << false;
        QTest::newRow("empty cue") << QStringLiteral(R"({\i1\an8})") << QString() << 8 << false;
    }

    void videoSubtitleFormatsDialogue() {
        QFETCH(QString, dialogue);
        QFETCH(QString, reference);
        QFETCH(int, alignment);
        QFETCH(bool, explicitWeight);
        QQmlEngine engine;
        auto module = engine.importModule(QStringLiteral(":/ZoinGallery/qml/VideoSubtitle.mjs"));
        QVERIFY2(!module.isError(), qPrintable(module.toString()));
        auto cue = module.property("format").call({dialogue, engine.evaluate("(color) => color")});
        QVERIFY2(!cue.isError(), qPrintable(cue.toString()));
        QCOMPARE(cue.property("alignment").toInt(), alignment);
        QCOMPARE(cue.property("explicitWeight").toBool(), explicitWeight);

        QQmlComponent component(&engine);
        component.setData("import QtQuick\nText { textFormat: Text.StyledText }", {});
        QScopedPointer<QQuickText> label(qobject_cast<QQuickText *>(component.create()));
        QVERIFY2(label, qPrintable(component.errorString()));
        const auto layoutOf = [&](const QString &markup) {
            label->setText(markup);
            const auto &layout = QQuickTextPrivate::get(label.data())->layout;
            QList<QTextCharFormat> characters(layout.text().size());
            for (const auto &range : layout.formats())
                std::fill_n(characters.begin() + range.start, range.length, range.format);
            return std::pair{layout.text(), characters};
        };
        const auto actual = layoutOf(cue.property("text").toString());
        const auto expected = layoutOf(reference);
        QCOMPARE(actual.first, expected.first);
        for (qsizetype i = 0; i < actual.first.size(); ++i)
            QCOMPARE(actual.second[i].properties(), expected.second[i].properties());
    }

    void videoTracksSwitchOnTheCurrentSource() {
        const auto externalSample = qEnvironmentVariable("ZOIN_VIDEO_TRACK_TEST_FILE");
        const auto fixture = externalSample.isEmpty()
            ? QFINDTESTDATA("data/gallery-video-tracks.mkv") : externalSample;
        QVERIFY(QFileInfo::exists(fixture));
        const auto source = [](const QString &path) {
            return QVariantMap{{QStringLiteral("identity"), path},
                               {QStringLiteral("path"), path}};
        };
        ZoinGallery::VideoPlaybackController playback({});
        QTRY_VERIFY_WITH_TIMEOUT(playback.available(), 5000);
        playback.openSource(source(fixture), QStringLiteral("autoplay-muted"));
        QTRY_VERIFY_WITH_TIMEOUT(playback.playing(), 10000);
        QTRY_COMPARE(playback.audioTracks().size(), externalSample.isEmpty() ? 2 : 10);
        QTRY_COMPARE(playback.subtitleTracks().size(), externalSample.isEmpty() ? 2 : 7);
        const QString firstTitle = externalSample.isEmpty()
            ? QStringLiteral("Original") : QStringLiteral("HDrezka Studio");
        QVERIFY2(playback.audioTracks().first().toString().contains(firstTitle),
                 qPrintable(playback.audioTracks().first().toString()));
        const QString subtitleTitle = externalSample.isEmpty()
            ? QStringLiteral("SDH") : QStringLiteral("Forced");
        const auto subtitles = playback.subtitleTracks();
        QVERIFY(std::any_of(subtitles.cbegin(), subtitles.cend(),
            [&subtitleTitle](const QVariant &label) { return label.toString().contains(subtitleTitle); }));
        QTRY_VERIFY(playback.position() >= 250);
        playback.playPause();
        QTRY_VERIFY(!playback.playing());
        const auto position = playback.position();
        const int audio = playback.activeAudioTrack() == 0 ? 1 : 0;
        playback.selectAudioTrack(audio);
        playback.selectSubtitleTrack(1);
        QTRY_COMPARE(playback.activeAudioTrack(), audio);
        QTRY_COMPARE(playback.activeSubtitleTrack(), 1);
        if (externalSample.isEmpty()) {
            QCOMPARE(playback.property("audioLanguage").toString(), audio == 1 ? "FR" : "EN");
            QCOMPARE(playback.property("subtitleLanguage").toString(), "EN");
        }
        QVERIFY(!playback.playing());
        QVERIFY(playback.muted());
        QVERIFY(qAbs(playback.position() - position) <= 100);
        playback.playPause();
        QTRY_VERIFY(playback.playing());
        if (externalSample.isEmpty())
            QTRY_COMPARE(playback.subtitleText(), QStringLiteral("Second cue"));
        playback.selectSubtitleTrack(-1);
        QTRY_COMPARE(playback.activeSubtitleTrack(), -1);
        QVERIFY(playback.property("subtitleLanguage").toString().isEmpty());
        QVERIFY(playback.subtitleText().isEmpty());
        playback.openSource(source(QStringLiteral(ZOIN_TEST_VIDEO_PATH)), QStringLiteral("manual"));
        QVERIFY(playback.audioTracks().isEmpty());
        QVERIFY(playback.subtitleTracks().isEmpty());
        QTRY_COMPARE(playback.state(), QStringLiteral("ready"));
        QVERIFY(playback.audioTracks().size() <= 1);
        QVERIFY(playback.subtitleTracks().isEmpty());
        QVERIFY(playback.subtitleText().isEmpty());
    }

    void pausedLocalVideoAllowsReplacement() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("preview.mp4"));
        QVERIFY(QFile::copy(QStringLiteral(ZOIN_TEST_VIDEO_PATH), path));
        ZoinGallery::LocalImageSourceProvider original(QFileInfo(path).lastModified());
        ZoinGallery::ImageSourceDescriptor local;
        local.sourceKey = local.resourceId = path;
        local.size = QFileInfo(path).size();
        QVERIFY(original.readRange(local, 0, 16, {}).succeeded());
        auto provider = QSharedPointer<PlaybackTestProvider>::create(path);
        ZoinGallery::VideoPlaybackController playback(provider);
        QTRY_VERIFY(playback.available());
        const QVariantMap source{{"identity", "preview"}, {"sourceKind", "local"},
            {"path", path}, {"displayName", "preview.mp4"},
            {"sourceKey", "file"}, {"resourceId", "video"}, {"contentVersion", "v1"},
            {"size", QFileInfo(path).size()}, {"storageClass", "local"},
            {"accessProfile", "directLocal"}};
        playback.openSource(source, "manual");
        QTRY_COMPARE_WITH_TIMEOUT(playback.state(), QStringLiteral("ready"), 5000);
        QVERIFY(!playback.playing());
        QSaveFile edit(path);
        QVERIFY2(edit.open(QIODevice::WriteOnly), qPrintable(edit.errorString()));
        QCOMPARE(edit.write("replacement"), 11);
        QVERIFY2(edit.commit(), qPrintable(edit.errorString()));
        QCOMPARE(QFileInfo(path).size(), 11);
        QVERIFY(!original.readRange(local, 0, 16, {}).succeeded());
    }

    void videoSwitchWhileProviderIsBlocked() {
        const QString path = QStringLiteral(ZOIN_TEST_VIDEO_PATH);
        auto provider = QSharedPointer<PlaybackTestProvider>::create(path);
        provider->state->blockOpen = true;
        const auto unblock = qScopeGuard([&] { provider->state->unblock.release(); });
        ZoinGallery::VideoPlaybackController playback(provider);
        QTRY_VERIFY(playback.available());
        const QVariantMap slow{{"identity", "slow"}, {"sourceKind", "external"},
            {"resourceId", "remote-video"}, {"sourceKey", "remote-video"},
            {"contentVersion", "v1"}, {"storageClass", "remote"},
            {"accessProfile", "materialized"}, {"displayName", "slow.mp4"}};
        playback.openSource(slow, "manual");
        QTRY_COMPARE(provider->state->materializations.load(), 1);
        QVERIFY(!provider->state->openedOnGuiThread.load());
        for (int i = 0; i < 20; ++i) {
            auto next = slow;
            next["identity"] = QString::number(i);
            playback.openSource(next, "manual");
        }
        bool inputProcessed = false;
        QMetaObject::invokeMethod(&playback, [&] {
            playback.openSource({{"identity", "last"}, {"path", path}}, "manual");
            inputProcessed = true;
        }, Qt::QueuedConnection);
        QTRY_VERIFY_WITH_TIMEOUT(inputProcessed, 1000);
        QCOMPARE(playback.state(), QStringLiteral("loading"));
        provider->state->unblock.release();
        QTRY_COMPARE_WITH_TIMEOUT(playback.state(), QStringLiteral("ready"), 5000);
        QCOMPARE(provider->state->materializations.load(), 1);
    }

    void videoTracksPersistPerFileAcrossProcesses() {
        const QString directory = qEnvironmentVariable("ZOIN_TRACK_RESTORE_TEST_DIR");
        if (directory.isEmpty()) {
            QTemporaryDir temp;
            QVERIFY(temp.isValid());
            const auto fixture = QFINDTESTDATA("data/gallery-video-tracks.mkv");
            for (const auto &folder : {"a", "b"}) {
                QVERIFY(QDir(temp.path()).mkdir(folder));
                QVERIFY(QFile::copy(fixture, temp.filePath(QString(folder) + "/video.mkv")));
            }
            for (const auto &stage : {"save", "restore", "off"}) {
                QProcess child;
                auto environment = QProcessEnvironment::systemEnvironment();
                environment.insert("ZOIN_TRACK_RESTORE_TEST_DIR", temp.path());
                environment.insert("ZOIN_TRACK_RESTORE_TEST_STAGE", stage);
                child.setProcessEnvironment(environment);
                child.setProcessChannelMode(QProcess::MergedChannels);
                child.start(QCoreApplication::applicationFilePath(),
                            {"videoTracksPersistPerFileAcrossProcesses"});
                QVERIFY(child.waitForFinished(30000));
                QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
                         child.readAll().constData());
            }
            return;
        }

        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory);
        QCoreApplication::setOrganizationName("TrackRestoreTests");
        const auto stage = qEnvironmentVariable("ZOIN_TRACK_RESTORE_TEST_STAGE");
        ZoinGallery::VideoPlaybackController playback({});
        QTRY_VERIFY(playback.available());
        const auto open = [&](const QString &folder) {
            const QString path = QDir(directory).filePath(folder + "/video.mkv");
            playback.openSource({{"identity", path + stage}, {"path", path}}, "manual");
            // Opening only queues work. The previous file's state is cleared
            // immediately and the worker supplies the new settings before ready.
            QCOMPARE(playback.resumePosition(), 0);
            QCOMPARE(playback.subtitleOffsetPercent(), 0);
            QTRY_COMPARE(playback.state(), "ready");
            QTRY_COMPARE(playback.audioTracks().size(), 2);
            QTRY_COMPARE(playback.subtitleTracks().size(), 2);
        };
        open("a");
        if (stage == "save") {
            QCOMPARE(playback.resumePosition(), 0);
            QCOMPARE(playback.subtitleOffsetPercent(), 0);
            playback.setSubtitleOffsetPercent(-7);
            playback.seekTo(700);
            QTRY_COMPARE(playback.position(), 700);
            playback.selectAudioTrack(1);
            playback.selectSubtitleTrack(1);
            open("b");
            QCOMPARE(playback.resumePosition(), 0);
            QCOMPARE(playback.subtitleOffsetPercent(), 0);
            playback.setSubtitleOffsetPercent(4);
            QCOMPARE(playback.activeAudioTrack(), 0);
            playback.selectSubtitleTrack(0);
            open("a");
        }
        QTRY_COMPARE(playback.activeAudioTrack(), 1);
        QTRY_COMPARE(playback.activeSubtitleTrack(), stage == "off" ? -1 : 1);
        QCOMPARE(playback.subtitleOffsetPercent(), -7);
        QCOMPARE(playback.resumePosition(), stage == "off" ? 0 : 700);
        if (stage == "restore") {
            QCOMPARE(playback.position(), 0);
            playback.resume();
            QCOMPARE(playback.resumePosition(), 0);
            QTRY_VERIFY_WITH_TIMEOUT(playback.playing() && playback.position() >= 700, 500);
            playback.selectSubtitleTrack(-1);
            playback.seekTo(playback.duration() - 500);
            QTRY_COMPARE_WITH_TIMEOUT(playback.state(), "ended", 10000);
        }
        open("b");
        QCOMPARE(playback.subtitleOffsetPercent(), 4);
        QTRY_COMPARE(playback.activeAudioTrack(), 0);
        QTRY_COMPARE(playback.activeSubtitleTrack(), 0);
    }

    void videoLoopKeepsPlaybackAndFramesContinuous_data() {
        QTest::addColumn<bool>("enableDuringPlayback");
        QTest::newRow("enabled-before-open") << false;
        QTest::newRow("enabled-near-end-while-playing") << true;
    }

    void videoLoopKeepsPlaybackAndFramesContinuous() {
        QFETCH(bool, enableDuringPlayback);
        ZoinGallery::VideoPlaybackController playback({});
        QTRY_VERIFY_WITH_TIMEOUT(playback.available(), 5000);
        QVideoSink output;
        playback.setOutputSink(&output);
        QVERIFY(!playback.looping());
        if (!enableDuringPlayback) {
            playback.toggleLoop();
            QVERIFY(playback.looping());
        }
        playback.openSource({{QStringLiteral("identity"), QStringLiteral("loop-fixture")},
                             {QStringLiteral("path"), QStringLiteral(ZOIN_TEST_VIDEO_PATH)}},
                            QStringLiteral("manual"));
        QTRY_COMPARE_WITH_TIMEOUT(playback.state(), QStringLiteral("ready"), 10000);
        QTRY_VERIFY(playback.duration() >= 1500);

        QElapsedTimer clock;
        clock.start();
        qint64 lastFrameAt = -1;
        qint64 largestGap = 0;
        int frames = 0;
        int blankFrames = 0;
        int wraps = 0;
        bool interrupted = false;
        bool started = false;
        qint64 previousPosition = 0;
        connect(&output, &QVideoSink::videoFrameChanged, this,
                [&](const QVideoFrame &frame) {
            if (!frame.isValid()) {
                if (frames > 0)
                    ++blankFrames;
                return;
            }
            const qint64 now = clock.elapsed();
            if (lastFrameAt >= 0)
                largestGap = std::max(largestGap, now - lastFrameAt);
            lastFrameAt = now;
            ++frames;
        });
        connect(&playback, &ZoinGallery::VideoPlaybackController::changed, this, [&] {
            started |= playback.playing();
            if (started && (!playback.playing() || playback.state() == QStringLiteral("ended")))
                interrupted = true;
            if (previousPosition > playback.duration() * 3 / 4
                && playback.position() < playback.duration() / 4)
                ++wraps;
            previousPosition = playback.position();
        });
        const auto disconnectSignals = qScopeGuard([&] {
            disconnect(&playback, nullptr, this, nullptr);
            disconnect(&output, nullptr, this, nullptr);
        });
        playback.playPause();
        if (enableDuringPlayback) {
            QTRY_VERIFY_WITH_TIMEOUT(playback.position() >= playback.duration() - 350, 5000);
            QVERIFY(playback.playing());
            playback.toggleLoop();
            QVERIFY(playback.looping());
        }
        QTRY_VERIFY_WITH_TIMEOUT(wraps >= 3, 10000);
        QVERIFY(!interrupted);
        QCOMPARE(blankFrames, 0);
        QVERIFY(frames >= 48);
        // The fixture is 12 fps (83 ms/frame). A replay/reload stall or blank
        // output at a boundary must not hide behind a still-playing state.
        QVERIFY2(largestGap < 250, qPrintable(QStringLiteral("Frame gap: %1 ms").arg(largestGap)));
        qInfo() << "Loop boundaries:" << wraps << "frames:" << frames
                << "maximum frame gap (ms):" << largestGap;
        disconnect(&playback, nullptr, this, nullptr);
        disconnect(&output, nullptr, this, nullptr);
        playback.toggleLoop();
        QVERIFY(!playback.looping());
        QTRY_COMPARE_WITH_TIMEOUT(playback.state(), QStringLiteral("ended"), 5000);
        QVERIFY(!playback.playing());
    }

    void videoLoopToggleRespectsPausedPlaybackAndResumesEndedPlayback() {
        ZoinGallery::VideoPlaybackController playback({});
        QTRY_VERIFY_WITH_TIMEOUT(playback.available(), 5000);
        playback.openSource({{QStringLiteral("identity"), QStringLiteral("loop-toggle-fixture")},
                             {QStringLiteral("path"), QStringLiteral(ZOIN_TEST_VIDEO_PATH)}},
                            QStringLiteral("manual"));
        QTRY_COMPARE_WITH_TIMEOUT(playback.state(), QStringLiteral("ready"), 10000);
        QTRY_VERIFY(playback.duration() >= 1500);
        playback.playPause();
        QTRY_VERIFY(playback.playing());
        QTRY_VERIFY(playback.position() >= 250);
        playback.playPause();
        QTRY_VERIFY(!playback.playing());
        const qint64 pausedPosition = playback.position();
        playback.toggleLoop();
        QVERIFY(playback.looping());
        QTest::qWait(250);
        QVERIFY(!playback.playing());
        QVERIFY(qAbs(playback.position() - pausedPosition) <= 100);
        playback.toggleLoop();
        playback.playPause();
        QTRY_COMPARE_WITH_TIMEOUT(playback.state(), QStringLiteral("ended"), 5000);
        QVERIFY(!playback.playing());
        playback.toggleLoop();
        QTRY_VERIFY_WITH_TIMEOUT(playback.playing(), 5000);
        QCOMPARE(playback.state(), QStringLiteral("ready"));
        QTRY_VERIFY(playback.position() < playback.duration() / 2);
        // The same selected source continues past another complete duration.
        QTest::qWait(int(playback.duration()) + 250);
        QVERIFY(playback.playing());
        QCOMPARE(playback.state(), QStringLiteral("ready"));
    }

    void videoPlaybackUsesLocalRangeAndMaterializedSources() {
        const QString fixturePath = QStringLiteral(ZOIN_TEST_VIDEO_PATH);
        QVERIFY(QFileInfo::exists(fixturePath));
        const qint64 fixtureSize = QFileInfo(fixturePath).size();
        QVERIFY(fixtureSize > 0);

        QQmlEngine engine;
        auto provider = QSharedPointer<PlaybackTestProvider>::create(
            fixturePath);
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.enableVideoPlayback = true;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("video-playback-integration"));
        QVERIFY(session);
        QTRY_VERIFY_WITH_TIMEOUT(session->videoPlaybackAvailable(), 5000);
        QObject *playback = session->videoPlaybackController();
        QVERIFY(playback);

        QVideoSink output;
        int validFrames = 0;
        QVideoFrame lastFrame;
        connect(&output, &QVideoSink::videoFrameChanged, this,
                [&validFrames, &lastFrame](const QVideoFrame &frame) {
            if (frame.isValid()) {
                ++validFrames;
                lastFrame = frame;
            }
        });
        QVERIFY(QMetaObject::invokeMethod(
            playback, "setOutputSink", Qt::DirectConnection,
            Q_ARG(QObject *, static_cast<QObject *>(&output))));

        auto local = entry(QStringLiteral("local-video"), 0,
                           QStringLiteral("local.mp4"));
        local[QStringLiteral("localPath")] = fixturePath;
        local[QStringLiteral("size")] = fixtureSize;
        local[QStringLiteral("thumbnailKind")] = QStringLiteral("video");
        QVERIFY(session->applyExternalCatalog({local}, 1));
        QVERIFY(session->isVideoAt(0));
        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *videoItem = session->model()->data(
            session->model()->index(0, 0), imageFileRole)
                              .value<ImageFile *>();
        QVERIFY(videoItem);
        // The gallery tile and the viewer must use the same published
        // thumbnail identity for this video row.
        videoItem->setImageId(QStringLiteral("generated-video-thumbnail"));
        QVariantMap source = session->videoSourceAt(0);
        QVERIFY(!source.value(QStringLiteral("identity")).toString().isEmpty());
        QCOMPARE(source.value(QStringLiteral("thumbnailSource")).toUrl().toString(),
                 videoItem->imageIdUrl());
        QVERIFY(QMetaObject::invokeMethod(
            playback, "openSource", Qt::DirectConnection,
            Q_ARG(QVariantMap, source),
            Q_ARG(QString, QStringLiteral("manual"))));
        QTRY_COMPARE_WITH_TIMEOUT(
            playback->property("state").toString(), QStringLiteral("ready"),
            10000);
        const qint64 duration =
            playback->property("duration").toLongLong();
        QVERIFY(duration >= 1500);
        QVERIFY(playback->property("muted").toBool());

        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("playing").toBool(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(validFrames > 0, 5000);
        QVERIFY(lastFrame.isValid());

        const qint64 seekTarget = duration / 2;
        QVERIFY(QMetaObject::invokeMethod(
            playback, "seekTo", Qt::DirectConnection,
            Q_ARG(qint64, seekTarget)));
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("position").toLongLong() >= seekTarget - 150,
            3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            !playback->property("playing").toBool(), 3000);
        const qint64 pausedPosition =
            playback->property("position").toLongLong();
        QTest::qWait(150);
        QVERIFY(qAbs(playback->property("position").toLongLong()
                     - pausedPosition) < 50);

        QVERIFY(QMetaObject::invokeMethod(
            playback, "toggleMute", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            !playback->property("muted").toBool(), 3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "adjustVolume", Qt::DirectConnection,
            Q_ARG(qreal, -0.25)));
        QTRY_VERIFY_WITH_TIMEOUT(
            qAbs(playback->property("volume").toReal() - 0.75) < 0.01,
            3000);

        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("playing").toBool(), 3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "setPresentationVisible", Qt::DirectConnection,
            Q_ARG(bool, false)));
        QTRY_VERIFY_WITH_TIMEOUT(
            !playback->property("playing").toBool(), 3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "setPresentationVisible", Qt::DirectConnection,
            Q_ARG(bool, true)));
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("playing").toBool(), 3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            !playback->property("playing").toBool(), 3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "setPresentationVisible", Qt::DirectConnection,
            Q_ARG(bool, false)));
        QVERIFY(QMetaObject::invokeMethod(
            playback, "setPresentationVisible", Qt::DirectConnection,
            Q_ARG(bool, true)));
        QTest::qWait(150);
        QVERIFY(!playback->property("playing").toBool());

        QVERIFY(QMetaObject::invokeMethod(
            playback, "seekTo", Qt::DirectConnection,
            Q_ARG(qint64, duration - 150)));
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("position").toLongLong() >= duration - 500,
            3000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_COMPARE_WITH_TIMEOUT(
            playback->property("state").toString(), QStringLiteral("ended"),
            5000);
        QVERIFY(lastFrame.isValid());
        const int framesBeforeReplay = validFrames;
        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("playing").toBool(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(
            playback->property("position").toLongLong() < duration / 2,
            3000);
        QTRY_VERIFY_WITH_TIMEOUT(validFrames > framesBeforeReplay, 3000);

        auto externalVideo = [&](const QString &id,
                                 const QString &name,
                                 const QString &accessProfile) {
            auto video = entry(id, 0, name);
            video[QStringLiteral("localPath")] = fixturePath;
            video[QStringLiteral("size")] = fixtureSize;
            video[QStringLiteral("thumbnailKind")] =
                QStringLiteral("video");
            video[QStringLiteral("resourceId")] =
                QStringLiteral("resource:") + id;
            video[QStringLiteral("sourceKey")] =
                QStringLiteral("media:") + id;
            video[QStringLiteral("contentVersion")] = QStringLiteral("v1");
            video[QStringLiteral("versionStrength")] =
                QStringLiteral("strong");
            video[QStringLiteral("storageClass")] = QStringLiteral("remote");
            video[QStringLiteral("accessProfile")] = accessProfile;
            video[QStringLiteral("mimeType")] = QStringLiteral("video/mp4");
            return video;
        };

        auto rangeVideo = externalVideo(
            QStringLiteral("range-video"), QStringLiteral("range.mp4"),
            QStringLiteral("nativeRange"));
        QVERIFY(session->applyExternalCatalog({rangeVideo}, 2));
        source = session->videoSourceAt(0);
        QCOMPARE(source.value(QStringLiteral("sourceKind")).toString(),
                 QStringLiteral("external"));
        QVERIFY(QMetaObject::invokeMethod(
            playback, "openSource", Qt::DirectConnection,
            Q_ARG(QVariantMap, source),
            Q_ARG(QString, QStringLiteral("manual"))));
        QTRY_COMPARE_WITH_TIMEOUT(
            playback->property("state").toString(), QStringLiteral("ready"),
            10000);
        QVERIFY(!playback->property("muted").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(provider->state->rangeReads.load() > 0,
                                 5000);
        const int rangeFrameBaseline = validFrames;
        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            validFrames > rangeFrameBaseline, 5000);

        auto materializedVideo = externalVideo(
            QStringLiteral("materialized-video"),
            QStringLiteral("materialized.mp4"),
            QStringLiteral("materialized"));
        QVERIFY(session->applyExternalCatalog({materializedVideo}, 3));
        source = session->videoSourceAt(0);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "openSource", Qt::DirectConnection,
            Q_ARG(QVariantMap, source),
            Q_ARG(QString, QStringLiteral("manual"))));
        QTRY_COMPARE_WITH_TIMEOUT(
            playback->property("state").toString(), QStringLiteral("ready"),
            10000);
        QVERIFY(!playback->property("muted").toBool());
        QCOMPARE(provider->state->materializations.load(), 1);
        const int materializedFrameBaseline = validFrames;
        QVERIFY(QMetaObject::invokeMethod(
            playback, "playPause", Qt::DirectConnection));
        QTRY_VERIFY_WITH_TIMEOUT(
            validFrames > materializedFrameBaseline, 5000);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "stop", Qt::DirectConnection));
        QTRY_COMPARE_WITH_TIMEOUT(provider->state->releasedLeases.load(), 1,
                                  5000);

        QTemporaryDir invalidDirectory;
        QVERIFY(invalidDirectory.isValid());
        const QString invalidPath = invalidDirectory.filePath(
            QStringLiteral("unsupported.mp4"));
        QFile invalidFile(invalidPath);
        QVERIFY(invalidFile.open(QIODevice::WriteOnly));
        QCOMPARE(invalidFile.write(QByteArrayLiteral("not a video")),
                 qint64(11));
        invalidFile.close();
        auto invalidVideo = entry(QStringLiteral("invalid-video"), 0,
                                  QStringLiteral("unsupported.mp4"));
        invalidVideo[QStringLiteral("localPath")] = invalidPath;
        invalidVideo[QStringLiteral("thumbnailKind")] =
            QStringLiteral("video");
        QVERIFY(session->applyExternalCatalog({invalidVideo}, 4));
        source = session->videoSourceAt(0);
        QVERIFY(QMetaObject::invokeMethod(
            playback, "openSource", Qt::DirectConnection,
            Q_ARG(QVariantMap, source),
            Q_ARG(QString, QStringLiteral("autoplay-muted"))));
        QTRY_COMPARE_WITH_TIMEOUT(
            playback->property("state").toString(), QStringLiteral("failed"),
            10000);
        // The explicit unmute still applies after stop and a change of mode.
        QVERIFY(!playback->property("muted").toBool());
        QVERIFY(!playback->property("error").toString().isEmpty());

        QVERIFY(QMetaObject::invokeMethod(
            playback, "setOutputSink", Qt::DirectConnection,
            Q_ARG(QObject *, static_cast<QObject *>(nullptr))));
        runtime->shutdown();
    }
#endif

#if defined(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    void videoRangeDeviceSeeksAndHonorsCancellation() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("range.bin"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        constexpr qint64 RangeChunkSize = 1024 * 1024;
        QByteArray payload(RangeChunkSize + 32, 'x');
        payload.replace(0, 5, QByteArrayLiteral("01234"));
        payload.replace(RangeChunkSize + 7, 4, QByteArrayLiteral("789A"));
        QCOMPARE(file.write(payload), payload.size());
        file.close();

        auto provider = QSharedPointer<MaterializingTestProvider>::create(path);
        ZoinGallery::ImageSourceDescriptor source;
        source.resourceId = QStringLiteral("range-resource");
        source.sourceKey = QStringLiteral("range-source");
        source.contentVersion = QStringLiteral("version-1");
        source.versionStrength = QStringLiteral("strong");
        source.storageClass = QStringLiteral("remote");
        source.accessProfile = QStringLiteral("nativeRange");
        source.displayName = QStringLiteral("clip.mp4");
        source.size = payload.size();
        auto cancellation =
            QSharedPointer<ZoinGallery::ImageSourceCancellation>::create();
        ZoinGallery::ImageSourceRangeDevice device(provider, source,
                                                   cancellation);

        QCOMPARE(device.read(5), QByteArray("01234"));
        QVERIFY(!device.readFailed());
        QVERIFY(device.seek(RangeChunkSize + 7));
        QCOMPARE(device.read(4), QByteArray("789A"));
        QVERIFY(provider->rangeReads.load() >= 2);
        cancellation->cancel();
        QVERIFY(device.seek(0));
        QVERIFY(device.read(1).isEmpty());
        QCOMPARE(device.errorString(),
                 QStringLiteral("video source read canceled"));
        QVERIFY(!device.readFailed());
        auto unavailable = QSharedPointer<MaterializingTestProvider>::create(
            directory.filePath("unavailable.bin"));
        ZoinGallery::ImageSourceRangeDevice failedDevice(unavailable, source, {});
        QVERIFY(failedDevice.read(1).isEmpty());
        QVERIFY(failedDevice.readFailed());
    }
#endif

#if defined(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    void emptyVideoRunnerUsesFileFallback_data() {
        QTest::addColumn<QString>("accessProfile");
        QTest::addColumn<QByteArray>("payload");
        QTest::newRow("materialized-empty") << QString("materialize") << QByteArray();
        QTest::newRow("materialized-invalid") << QString("materialize") << QByteArray("not a video");
        QTest::newRow("range-invalid") << QString("nativeRange") << QByteArray("not a video");
    }

    void emptyVideoRunnerUsesFileFallback() {
        QFETCH(QString, accessProfile);
        QFETCH(QByteArray, payload);
        QTemporaryDir directory;
        QFile file(directory.filePath("empty.mp4"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(payload), payload.size());
        file.close();
        auto provider = QSharedPointer<MaterializingTestProvider>::create(file.fileName());
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("actual-empty-video");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        auto video = entry("video", 0, "empty.mp4");
        video["thumbnailKind"] = "video";
        video["localPath"] = file.fileName();
        video["resourceId"] = "empty-resource";
        video["sourceKey"] = "empty-video";
        video["contentVersion"] = "empty-v1";
        video["size"] = payload.size();
        video["storageClass"] = "remote";
        video["accessProfile"] = accessProfile;
        QVERIFY(session->applyExternalCatalog({video}, 1));
        auto *item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        ImageDecodeRequest request{.info = item->info(), .targetSize = QSize(160,90),
            .requestNamespace = session->sessionId()};
        request.panelThumbnailRequest = true;
        request.checkCache = false;
        VideoThumbnailRunner runner(request, provider);
        QSignalSpy failures(&runner, &VideoThumbnailRunner::imageReadFailed);
        auto *decoder = runtime->findChild<DecodeManager *>();
        connect(&runner, &VideoThumbnailRunner::imageReadFailed,
                decoder, &DecodeManager::imageReadFailed);
        runner.run();
        QCOMPARE(failures.size(), 1);
        QVERIFY(!failures.at(0).at(0).value<ImageDecodeRequest>().sourceAccessFailed);
        QVERIFY(!item->isImage());
        QVERIFY(!item->fullSize().isValid());
        QVERIFY(model->isVideoAt(0));
        runtime->shutdown();
    }

    void loadedVideoThumbnailsRemainStable() {
        QTemporaryDir directory;
        const QString sourceDirectory = qEnvironmentVariable("F4_THUMBNAIL_REPRO_DIR");
        const QStringList names = sourceDirectory.isEmpty()
            ? QStringList{"one.mp4", "two.mp4", "three.mp4"}
            : QStringList{"IMG_20260529_175012.mp4", "IMG_20260529_175416.mp4", "IMG_20260529_180447.mp4"};
        QVariantList catalog;
        for (const QString &name : names) {
            const QString path = QDir(sourceDirectory.isEmpty() ? directory.path() : sourceDirectory).filePath(name);
            if (sourceDirectory.isEmpty()) {
                QVERIFY(QFile::copy(QFINDTESTDATA("data/gallery-video-playback.mp4"), path));
            }
            const QFileInfo file(path);
            QVERIFY(file.isFile());
            auto value = entry(name, catalog.size(), name);
            value["localPath"] = path;
            value["size"] = file.size();
            value["mtimeNs"] = file.lastModified().toMSecsSinceEpoch()*1000000;
            value["thumbnailKind"] = "video";
            catalog.append(value);
        }
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("stable-loaded-videos");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        engine.rootContext()->setContextProperty("stableVideoSession", session);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryPanel {
                width: 900
                height: 600
                session: stableVideoSession
            }
        )QML", QUrl("inline:StableLoadedVideoPanel.qml"));
        QTRY_VERIFY_WITH_TIMEOUT(component.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> panel(component.create());
        QVERIFY2(panel, qPrintable(component.errorString()));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QList<ImageFile *> items;
        for (int row=0; row<catalog.size(); ++row) {
            auto *item = model->index(row,0).data(FileListModel::ImageFileRole).value<ImageFile *>();
            QVERIFY(item);
            QTRY_VERIFY_WITH_TIMEOUT(!item->imageIdUrl().isEmpty() && item->info().fileFieldsRead, 60000);
            items.append(item);
        }
        QTest::qWait(1000);
        QStringList urls;
        for (auto *item : items) urls.append(item->imageIdUrl());
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        for (int tick=0; tick<30; ++tick) {
            QTest::qWait(100);
            for (int row=0; row<items.size(); ++row) {
                QCOMPARE(items[row]->imageIdUrl(), urls[row]);
                QVERIFY(items[row]->info().fileFieldsRead);
            }
        }
        for (const auto &change : changes) {
            const auto roles = change.at(2).value<QList<int>>();
            QVERIFY(!roles.contains(FileListModel::ImageFullSizeRole));
            QVERIFY(!roles.contains(FileListModel::ImageIdUrlRole));
        }
    }

    void lateVideoThumbnailDoesNotFlushCachedMetadata_data() {
        QTest::addColumn<bool>("cached");
        QTest::newRow("decoded") << false;
        QTest::newRow("cached-pixels") << true;
    }

    void lateVideoThumbnailDoesNotFlushCachedMetadata() {
        QFETCH(bool, cached);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("late-video-dimensions");
        auto video = entry("video", 0, "portrait.mp4");
        video["thumbnailKind"] = "video";
        video["contentVersion"] = "video-v1";
        video["versionStrength"] = "strong";
        video["sourceKey"] = "late-video-source";
        QVERIFY(session->applyExternalCatalog({video}, 1));
        auto *model = session->model();
        auto *item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(item);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        ImageDecodeRequest request{
            .info = item->info(), .targetSize = QSize(90, 160),
            .requestNamespace = session->sessionId()};
        request.info.isCached = cached;
        request.info.imageSize = QSize(1080, 1920);
        request.thumbnailTransformKey = "video-contact-sheet-2x2-display-v6";
        QImage sheet(QSize(90, 160), QImage::Format_ARGB32_Premultiplied);
        sheet.fill(Qt::red);
        MasonryLayout layout;
        QQmlEngine::setContextForObject(&layout, engine.rootContext());
        layout.setSize(QSizeF(600, 400));
        layout.setModel(model);
        layout.componentComplete();
        const quint64 revision = layout.layoutRevision();
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        decoder->imageReady(request, sheet, {});
        QCOMPARE(layout.layoutRevision(), revision);
        QCOMPARE(item->fullSize(), request.info.imageSize);
        QCOMPARE(item->info().isCached, cached);
        int geometryChanges = 0;
        for (const auto &change : changes) {
            const auto roles = change.at(2).value<QList<int>>();
            if (!roles.contains(FileListModel::ImageFullSizeRole)) continue;
            ++geometryChanges;
            QVERIFY(!roles.contains(FileListModel::CachedMetadataBatchRole));
        }
        QCOMPARE(geometryChanges, 1);
        QTRY_VERIFY(layout.layoutRevision() > revision);
        const auto preview = layout.indexPreviewGeometry(0);
        QVERIFY(preview.isValid());
        QVERIFY(qAbs(preview.width() / preview.height() - 1080.0 / 1920) < .02);
        runtime->shutdown();
    }

    void cachedVideoThumbnailKeepsCompletedMetadataAndGeometry() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("stable-video-thumbnail");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        auto video = entry("video", 0, "portrait.mp4");
        video["thumbnailKind"] = "video";
        video["contentVersion"] = "video-v1";
        video["versionStrength"] = "strong";
        video["sourceKey"] = "stable-video";
        QVERIFY(session->applyExternalCatalog({video}, 1));
        auto *item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(item);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        ImageDecodeRequest stale{.info = item->info(), .targetSize = QSize(90,160),
            .requestNamespace = session->sessionId()};
        stale.thumbnailTransformKey = "video-contact-sheet-2x2-display-v6";
        ImageInfo complete = stale.info;
        stale.info.imageSize = QSize(90,160);
        complete.imageSize = QSize(1080,1920);
        complete.fileFieldsRead = true;
        complete.typedFileFields = {{"media.duration", 8.0}};
        decoder->imageInfoReady(complete);
        QVERIFY(item->info().fileFieldsRead);
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        QImage sheet(QSize(90,160), QImage::Format_ARGB32_Premultiplied);
        sheet.fill(Qt::red);
        decoder->imageReady(stale, sheet, {});
        QVERIFY(item->info().fileFieldsRead);
        QCOMPARE(item->info().typedFileFields, complete.typedFileFields);
        QCOMPARE(item->fullSize(), complete.imageSize);
        for (const auto &change : changes) {
            const auto roles = change.at(2).value<QList<int>>();
            QVERIFY(!roles.contains(FileListModel::ImageFullSizeRole));
        }
        // A delayed placeholder from the metadata worker must also leave the
        // completed video fields and settled geometry intact.
        changes.clear();
        decoder->imageInfoReady(stale.info);
        QVERIFY(item->info().fileFieldsRead);
        QCOMPARE(item->info().typedFileFields, complete.typedFileFields);
        QCOMPARE(changes.size(), 0);
        runtime->shutdown();
    }

    void portraitVideoPosterGeometrySurvivesMetadataAndCatalogReset() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("portrait-video-geometry");
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        auto video = entry("video", 0, "portrait.mp4");
        video["thumbnailKind"] = "video";
        video["contentVersion"] = "portrait-v1";
        video["versionStrength"] = "strong";
        video["sourceKey"] = "portrait-source";
        QVERIFY(session->applyExternalCatalog({video}, 1));
        auto *item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(item);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        ImageDecodeRequest request{
            .info = item->info(),
            .targetSize = QSize(1024, 1024),
            .requestNamespace = session->sessionId(),
        };
        request.videoPosterRequest = true;
        const QSize portraitSize(90, 160);
        QImage poster(portraitSize, QImage::Format_ARGB32_Premultiplied);
        poster.fill(Qt::red);
        decoder->imageReady(request, poster, {});
        QCOMPARE(model->imageOriginalSizeAt(0), portraitSize);
        QCOMPARE(item->fullSize(), portraitSize);
        QCOMPARE(model->index(0, 0).data(FileListModel::ImageFullSizeRole).toSize(),
                 portraitSize);

        QVERIFY(model->applyMetadata({video}));
        QCOMPARE(model->imageOriginalSizeAt(0), portraitSize);
        QCOMPARE(item->fullSize(), portraitSize);

        QVERIFY(session->applyExternalCatalog({video}, 2));
        item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(item);
        QCOMPARE(model->imageOriginalSizeAt(0), portraitSize);
        QCOMPARE(item->fullSize(), portraitSize);
        runtime->shutdown();
    }
#endif

    void failedVideoThumbnailRestoresFilePresentation_data() {
        QTest::addColumn<bool>("readFailure");
        QTest::newRow("null-pixels") << false;
        QTest::newRow("unreadable-video") << true;
    }

    void failedVideoThumbnailRestoresFilePresentation() {
        QFETCH(bool, readFailure);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("failed-video-thumbnail");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        auto video = entry("video", 0, "empty.mp4");
        video["thumbnailKind"] = "video";
        video["contentVersion"] = "empty-v1";
        video["sourceKey"] = "failed-video-source";
        const auto ordinary = entry("ordinary", 1, "notes.txt");
        QVERIFY(session->applyExternalCatalog({video, ordinary}, 1));
        auto *item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(item);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        ImageDecodeRequest request{.info = item->info(), .targetSize = QSize(160,90),
            .requestNamespace = session->sessionId()};
        request.panelThumbnailRequest = true;
        if (readFailure) decoder->imageReadFailed(request);
        else decoder->imageReady(request, {}, {});
        QVERIFY(!item->isImage());
        QVERIFY(!item->fullSize().isValid());
        QVERIFY(!model->index(0, 0).data(FileListModel::IsImageRole).toBool());
        QVERIFY(!model->index(0, 0).data(FileListModel::ImageFullSizeRole).toSize().isValid());
        QVERIFY(model->isVideoAt(0));
        MasonryLayout layout;
        QQmlEngine::setContextForObject(&layout, engine.rootContext());
        layout.setSize(QSizeF(600, 400));
        layout.setModel(model);
        layout.componentComplete();
        QTRY_VERIFY(layout.indexPreviewGeometry(0).isValid());
        QTRY_COMPARE(layout.indexPreviewGeometry(0).size(),
                     layout.indexPreviewGeometry(1).size());
        QVERIFY(model->applyMetadata({video}));
        QVERIFY(!item->isImage());
        QVERIFY(session->applyExternalCatalog({video, ordinary}, 2));
        QVERIFY(!model->index(0, 0).data(FileListModel::IsImageRole).toBool());
        // Another in-flight decode can succeed after the failed request.
        QImage decoded(160, 90, QImage::Format_RGB32);
        decoded.fill(Qt::blue);
        decoder->imageReady(request, decoded, {});
        QVERIFY(item->isImage());
        QVERIFY(item->fullSize().isValid());
        video["contentVersion"] = "repaired-v2";
        QVERIFY(session->applyExternalCatalog({video, ordinary}, 3));
        QVERIFY(model->index(0, 0).data(FileListModel::IsImageRole).toBool()
                == zoinVideoThumbnailsEnabled());
        runtime->shutdown();
    }

    void externalVideoGeometryRequiresDecoder() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("video-capability");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        auto video = entry("video", 0, "clip.mp4", true);
        video["thumbnailKind"] = "video";
        for (bool sparse : {false, true}) {
            QVERIFY(model->applyCatalog(sparse ? QVariantList{} : QVariantList{video},
                                        false, false, sparse ? 10 : -1));
            if (sparse) QVERIFY(model->applyCatalogRows({video}));
            auto *item = model->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
            QVERIFY(item);
            QCOMPARE(item->isImage(), zoinVideoThumbnailsEnabled());
            QVERIFY(!model->isImageAt(0)); // Videos are never still-image viewer targets.
            QVERIFY(model->isVideoAt(0));
            QCOMPARE(model->imageOriginalSizeAt(0).isValid(), zoinVideoThumbnailsEnabled());
            QVERIFY(model->applyMetadata({video}));
            QCOMPARE(item->isImage(), zoinVideoThumbnailsEnabled());
            QVERIFY(!model->isImageAt(0));
            QCOMPARE(model->imageOriginalSizeAt(0).isValid(), zoinVideoThumbnailsEnabled());
        }
        runtime->shutdown();
    }

    void directorySelectionAndLifecycle() {
        QCOMPARE(selectFolderPreviewNames({"img10.JPG", "img2.jpg", "note.txt", "img1.png"}),
                 QStringList({"img1.png", "img2.jpg", "img10.JPG"}));
        const QList<FileInfo> mixedEntries{
            FileInfo{.name = QStringLiteral("clip.MP4")},
            FileInfo{.name = QStringLiteral("still.jpg")},
            FileInfo{.name = QStringLiteral("readme.txt")},
        };
        const QList<FileInfo> mixedSelection =
            selectFolderPreviewImages(mixedEntries);
#if defined(ZOIN_ENABLE_VIDEO_THUMBNAILS)
        QCOMPARE(mixedSelection.size(), 2);
        QCOMPARE(mixedSelection.at(0).name, QStringLiteral("clip.MP4"));
        QCOMPARE(mixedSelection.at(0).thumbnailKind,
                 QStringLiteral("video"));
#else
        QCOMPARE(mixedSelection.size(), 1);
        QCOMPARE(mixedSelection.at(0).name, QStringLiteral("still.jpg"));
#endif
        QStringList many;
        for (int i = 0; i < 32; ++i) many.prepend(QStringLiteral("фото%1.png").arg(i));
        const auto selected = selectFolderPreviewNames(many);
        QCOMPARE(selected.size(), 16);
        for (int i = 0; i < 16; ++i) QCOMPARE(selected[i], QStringLiteral("фото%1.png").arg(i * 2));
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"one.jpg", "two.jpg"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("directory-preview");
        QVERIFY(session->applyExternalCatalog({previewFolder(0)}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QCOMPARE(provider->enumerations.load(), 0);
        model->requestDirectoryPreviews({0});
        QTRY_VERIFY(model->directoryPreviewAvailable(0));
        QPointer<QAbstractItemModel> children = model->directoryPreviewModel(0);
        QCOMPARE(children->rowCount(), 2);
        QCOMPARE(provider->leases.load(), 1);
        const auto facade = model->data(model->index(0), FileListModel::ImageFileRole);
        QVERIFY(facade.value<ImageFile *>()->folderView());
        provider->fail = true;
        QVERIFY(session->applyExternalCatalog({previewFolder(0, 2)}, 2));
        QTRY_COMPARE(provider->enumerations.load(), 2);
        QTest::qWait(40);
        QVERIFY(model->directoryPreviewAvailable(0));
        QCOMPARE(model->directoryPreviewModel(0), children.data());
        provider->fail = false;
        provider->names.clear();
        QVERIFY(session->applyExternalCatalog({previewFolder(0, 3)}, 3));
        QTRY_VERIFY(!model->directoryPreviewAvailable(0));
        QCOMPARE(children->rowCount(), 0);
        QCOMPARE(provider->leases.load(), 0);
        QVariantList folders;
        for (int i = 0; i < 40; ++i) folders.append(previewFolder(i));
        QVERIFY(session->applyExternalCatalog(folders, 4));
        for (int i = 0; i < 40; ++i) model->requestDirectoryPreviews({i});
        model->requestDirectoryPreviews({});
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!children);
        int retained = 0;
        for (int i = 0; i < 40; ++i) retained += model->directoryPreviewModel(i) != nullptr;
        QCOMPARE(retained, 32);
        model->shutdown();
        QTRY_COMPARE(provider->leases.load(), 0);
    }

    void sameRevisionPagePreservesCompleteCatalog() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession(QStringLiteral("complete-catalog"));
        const QVariantMap options{{"currentPath", "/same"}};
        QVERIFY(session->applyExternalCatalog(
            {entry("a", 0, "a.txt"), entry("b", 1, "b.txt"), entry("c", 2, "c.txt")},
            7, options));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        session->setCurrentIndex(2);
        const QPersistentModelIndex lastRow(model->index(2, 0));
        QSignalSpy reset(model, &QAbstractItemModel::modelReset);

        QVERIFY(session->applyExternalCatalog(
            {entry("a", 0, "a.txt")}, 7,
            {{"currentPath", "/same"}, {"catalogRowsDeferred", true}, {"totalCount", 3}}));

        QCOMPARE(reset.size(), 0);
        QVERIFY(!model->sparseCatalog());
        QVERIFY(lastRow.isValid());
        QCOMPARE(model->entryIdAt(lastRow.row()), QStringLiteral("c"));
        QCOMPARE(session->currentIndex(), 2);
    }

    void sparseRefreshRetainsMaterializedRowsAndRejectsInvalidRanges() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession(QStringLiteral("sparse-refresh"));
        QVariantMap options{{"catalogRowsDeferred", true}, {"totalCount", 100000}, {"currentPath", "/same"}};
        QVERIFY(session->applyExternalCatalog({entry("a", 40, "a.txt"), entry("b", 41, "b.txt")}, 1, options));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const int role = model->roleNames().key("imageFileRole", -1);
        QAbstractItemModelTester tester(model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        const QVariant before = model->data(model->index(40, 0), role);
        QPersistentModelIndex persistent(model->index(40,0));
        QSignalSpy reset(model, &QAbstractItemModel::modelReset);
        const QVariantMap delta{{"baseCatalogRevision", 1}, {"oldTotalCount", 100000},
            {"ranges", QVariantList{QVariantMap{{"oldIndex",0},{"index",1},{"count",100000}}}}};
        options["totalCount"] = 100001;
        options["catalogDelta"] = delta;
        QVERIFY(session->applyExternalCatalog({entry("new", 0, "new.txt")}, 2, options));
        QCOMPARE(reset.size(), 0);
        QCOMPARE(model->rowCount(), 100001);
        QCOMPARE(model->materializedRows().size(), 3);
        QCOMPARE(persistent.row(), 41);
        QCOMPARE(model->data(model->index(41,0), role), before);
        QCOMPARE(model->entryIdAt(42), QStringLiteral("b"));
        QVariantMap bad{{"oldTotalCount",100001},{"ranges",QVariantList{
            QVariantMap{{"oldIndex",0},{"index",0},{"count",100002}}}}};
        QVERIFY(!model->reconcileCatalog({}, false, 100001, bad));
        QCOMPARE(reset.size(), 0);
        QCOMPARE(model->data(model->index(41,0), role), before);
        QVariantMap remove{{"baseCatalogRevision",2},{"oldTotalCount",100001},{"ranges",QVariantList{
            QVariantMap{{"oldIndex",1},{"index",0},{"count",100000}}}}};
        options["totalCount"] = 100000; options["catalogDelta"] = remove;
        QVERIFY(session->applyExternalCatalog({entry("a",40,"a.txt")},3,options));
        QCOMPARE(reset.size(),0);
        QCOMPARE(persistent.row(),40);
        QCOMPARE(model->materializedRows().size(),2);
        QCOMPARE(model->data(model->index(40,0),role),before);
    }

    void sparseToDenseDeltaRetainsFacadesWithoutReset_data() {
        QTest::addColumn<bool>("rowsDeferredAtPromotion");
        QTest::newRow("completed") << false;
        QTest::newRow("fully-materialized-deferred") << true;
    }

    void sparseToDenseDeltaRetainsFacadesWithoutReset() {
        QFETCH(bool, rowsDeferredAtPromotion);
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession(QStringLiteral("paging-threshold"));
        const QVariantList catalog{entry("a", 0, "a.txt"), entry("b", 1, "b.txt"), entry("c", 2, "c.txt")};
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QAbstractItemModelTester tester(model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        const QVariant survivor = model->data(model->index(2), FileListModel::ImageFileRole);
        QPersistentModelIndex persistent(model->index(2));
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        QSignalSpy ready(session, &ZoinGallery::GallerySession::catalogReadyChanged);
        QVariantMap state{{"catalogRowsDeferred", true}, {"totalCount", 100000},
            {"catalogDelta", QVariantMap{{"baseCatalogRevision", 1}, {"oldTotalCount", 3},
                {"ranges", QVariantList{QVariantMap{{"oldIndex", 0}, {"index", 1}, {"count", 3}}}}}}};
        QVERIFY(session->applyExternalCatalog({entry("new", 0, "new.txt")}, 2, state));
        QCOMPARE(resets.size(), 0);
        QCOMPARE(persistent.row(), 3);
        QCOMPARE(model->data(model->index(3), FileListModel::ImageFileRole), survivor);
        state["catalogRowsDeferred"] = rowsDeferredAtPromotion;
        state["totalCount"] = catalog.size();
        state["catalogDelta"] = QVariantMap{{"baseCatalogRevision", 2}, {"oldTotalCount", 100000},
            {"ranges", QVariantList{QVariantMap{{"oldIndex", 1}, {"index", 0}, {"count", 3}}}}};
        QVERIFY(session->applyExternalCatalog(catalog, 3, state));
        QCOMPARE(resets.size(), 0);
        QCOMPARE(ready.size(), 0);
        QVERIFY(!model->sparseCatalog());
        QCOMPARE(model->rowCount(), 3);
        QCOMPARE(persistent.row(), 2);
        QCOMPARE(model->data(model->index(2), FileListModel::ImageFileRole), survivor);
    }

    void refreshKeepsUnchangedThumbnail_data() {
        QTest::addColumn<bool>("sparse");
        QTest::newRow("dense") << false;
        QTest::newRow("sparse") << true;
    }

    void refreshKeepsUnchangedThumbnail() {
        QFETCH(bool, sparse);
        QTemporaryDir directory;
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("refresh-thumbnail");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const auto photo = [&](int row, int revision, QSize size) {
            const auto name = QString("photo-%1.png").arg(row);
            const auto path = directory.filePath(name);
            QImage source(size, QImage::Format_RGB32);
            source.fill(revision == 1 ? Qt::blue : Qt::red);
            if (!source.save(path)) return QVariantMap{};
            auto value = entry(name, row, name, true, false, revision * 1000000);
            value["localPath"] = path;
            value["size"] = QFileInfo(path).size();
            return value;
        };
        const int count = sparse ? 30000 : 2;
        QVariantMap catalog{{"currentPath", directory.path()}, {"totalCount", count},
                            {"catalogRowsDeferred", sparse}};
        const auto keep = photo(0, 1, {180, 120});
        QVERIFY(session->applyExternalCatalog({keep, photo(1, 1, {120, 180})}, 1, catalog));
        model->requestImageMetadata({0, 1}, true);
        QTRY_COMPARE(model->imageOriginalSizeAt(0), QSize(180, 120));
        QTRY_COMPARE(model->imageOriginalSizeAt(1), QSize(120, 180));
        const auto itemAt = [model](int row) {
            return model->data(model->index(row), FileListModel::ImageFileRole).value<ImageFile *>();
        };
        auto *first = itemAt(0);
        QVERIFY(first && itemAt(1));
        model->decodeImages({{.info = first->info(), .targetSize = QSize(90, 60)},
                             {.info = itemAt(1)->info(), .targetSize = QSize(60, 90)}});
        QTRY_VERIFY(!first->imageIdUrl().isEmpty() && !itemAt(1)->imageIdUrl().isEmpty());
        const auto url = first->imageIdUrl();
        const auto previous = itemAt(1)->imageIdUrl();
        QSignalSpy change(first, &ImageFile::imageIdUrlChanged);
        QSignalSpy layout(model, &QAbstractItemModel::layoutChanged);
        catalog["catalogDelta"] = QVariantMap{{"baseCatalogRevision", 1}, {"oldTotalCount", count},
            {"ranges", QVariantList{QVariantMap{{"oldIndex", 0}, {"index", 0}, {"count", 1}}}}};
        QVERIFY(session->applyExternalCatalog({keep, photo(1, 2, {100, 100})}, 2, catalog));
        QVERIFY(session->catalogUpdatedInPlace());
        QCOMPARE(layout.size(), 0);
        model->requestImageMetadata({0, 1}, true);
        QTRY_COMPARE(model->imageOriginalSizeAt(1), QSize(100, 100));
        model->decodeImages({{.info = itemAt(1)->info(), .targetSize = QSize(50, 50)}});
        QTRY_VERIFY(!itemAt(1)->imageIdUrl().isEmpty() && itemAt(1)->imageIdUrl() != previous);
        QCOMPARE(itemAt(0), first);
        QCOMPARE(first->imageIdUrl(), url);
        QCOMPARE(change.size(), 0);
    }

    void sameFolderCatalogReconcilesRowsWithoutReset() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession(QStringLiteral("refresh-delta"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog({entry("a", 0, "a.txt"), entry("b", 1, "b.txt")}, 1));
        auto *model = session->model();
        const int itemRole = model->roleNames().key("imageFileRole", -1);
        QAbstractItemModelTester tester(model, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QVERIFY(itemRole >= 0);
        const QVariant oldItem = model->data(model->index(1, 0), itemRole);
        QSignalSpy reset(model, &QAbstractItemModel::modelReset);
        QSignalSpy added(model, &QAbstractItemModel::rowsInserted);
        QSignalSpy removed(model, &QAbstractItemModel::rowsRemoved);
        QSignalSpy moved(model, &QAbstractItemModel::rowsMoved);
        QVERIFY(session->applyExternalCatalog({entry("b", 0, "b.txt"), entry("c", 1, "c.txt"), entry("a", 2, "a.txt")}, 2));
        QCOMPARE(reset.size(), 0);
        QCOMPARE(added.size(), 1);
        QVERIFY(moved.size() > 0);
        QCOMPARE(model->data(model->index(0, 0), itemRole), oldItem);
        QVERIFY(session->applyExternalCatalog({entry("b", 0, "b.txt"), entry("a", 1, "a.txt")}, 3));
        QCOMPARE(removed.size(), 1);
        QCOMPARE(reset.size(), 0);
    }

    void deferredRefreshKeepsMissingLabelsAndReplacesSuppliedOnes() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession(QStringLiteral("refresh-labels"));
        QVERIFY(session);
        const QVariantMap options{{"metadataDeferred", true}, {"currentPath", "/dir"}};
        QVariantMap row{{"entryId", "a"}, {"name", "a.txt"}, {"index", 0},
            {"displayFields", QVariantMap{{"mtimeText", "12:00"}, {"sizeText", "15"}}}};
        QVERIFY(session->applyExternalCatalog({row}, 1, options));
        auto *model = session->model();
        const int role = model->roleNames().key("visualSnapshot", -1);
        QVERIFY(role >= 0);
        QSignalSpy changed(model, &QAbstractItemModel::dataChanged);
        row.insert("displayFields", QVariantMap{{"mtimeText", "12:01"}});
        QVERIFY(session->applyExternalCatalog({row}, 2, options));
        const auto fields = model->data(model->index(0, 0), role).toMap().value("displayFields").toMap();
        QCOMPARE(fields.value("mtimeText").toString(), QStringLiteral("12:01"));
        QCOMPARE(fields.value("sizeText").toString(), QStringLiteral("15"));
        QVERIFY(!changed.isEmpty());
    }

    void incrementalCatalogRetainsFacadesCreatedByLaterRowObservers() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession(
            QStringLiteral("incremental-facade-retention"));
        QVERIFY(session);
        QVariantList catalog;
        for (int row = 0; row < 8; ++row) {
            catalog.append(entry(QString::number(row), row,
                                 QStringLiteral("image-%1.png").arg(row), true));
        }
        QVERIFY(session->applyExternalCatalog({catalog.first()}, 1));
        auto *model = session->model();
        QList<ImageFile *> observedFacades;
        const auto connection = connect(
            model, &QAbstractItemModel::rowsInserted, this,
            [&](const QModelIndex &, int first, int) {
                if (first != 4) {
                    return;
                }
                // A rewrap can bring previously reconciled rows into view
                // while a later row is being inserted. Their facades are
                // created in the live model, after the staged row was copied.
                for (int row = 0; row < 4; ++row) {
                    observedFacades.append(model->index(row, 0)
                        .data(FileListModel::ImageFileRole).value<ImageFile *>());
                }
            });
        QVERIFY(session->applyExternalCatalog(catalog, 2));
        disconnect(connection);
        QCOMPARE(observedFacades.size(), 4);
        QList<ImageInfo> infos;
        for (int row = 0; row < observedFacades.size(); ++row) {
            QVERIFY(observedFacades.at(row));
            QCOMPARE(model->index(row, 0).data(FileListModel::ImageFileRole)
                         .value<ImageFile *>(), observedFacades.at(row));
            ImageInfo info = observedFacades.at(row)->info();
            info.imageSize = QSize(800 + row, 600);
            info.isCached = true;
            infos.append(info);
        }
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        decoder->imagesInfoReady(infos);
        for (int row = 0; row < observedFacades.size(); ++row) {
            QCOMPARE(observedFacades.at(row)->fullSize(), QSize(800 + row, 600));
        }
        // No orphan ImageFiles remain owned by the model after reconciliation.
        QCOMPARE(model->findChildren<ImageFile *>(
                     QString(), Qt::FindDirectChildrenOnly).size(), 4);
    }

    void duplicateSourceFansOutMetadataAndViewerTier() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(
            QStringLiteral("shared-source.png"));
        QImage source(320, 180, QImage::Format_RGBA8888);
        source.fill(Qt::darkCyan);
        QVERIFY(source.save(path, "PNG"));
        const QFileInfo file(path);
        const qint64 version =
            file.lastModified().toMSecsSinceEpoch() * 1'000'000;

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 2;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("duplicate-source-fanout"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        QVariantList catalog;
        for (int row = 0; row < 3; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("duplicate-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("shared-source-%1.png").arg(row)},
                {QStringLiteral("localPath"), path},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("mtimeNs"), version},
                {QStringLiteral("size"), file.size()},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        model->requestImageMetadata({0, 1, 2}, true);
        for (int row = 0; row < 3; ++row) {
            QTRY_COMPARE_WITH_TIMEOUT(
                session->imageOriginalSizeAt(row), source.size(), 5000);
        }

        QSignalSpy sourceChangedSpy(
            session, &ZoinGallery::GallerySession::viewerSourceAtChanged);
        session->activateIndex(0);
        session->setViewerOpen(true);
        session->requestViewer(640, 360);
        for (int row = 0; row < 3; ++row) {
            QTRY_VERIFY_WITH_TIMEOUT(
                !session->viewerSourcesAt(row).isEmpty(), 5000);
        }

        QSet<int> notifiedRows;
        for (const QList<QVariant> &arguments : sourceChangedSpy) {
            notifiedRows.insert(arguments.constFirst().toInt());
        }
        QCOMPARE(notifiedRows, QSet<int>({0, 1, 2}));
        QVERIFY(!session->viewerSource().isEmpty());

        runtime->shutdown();
    }

    void relayoutKeepsRunningThumbnailOwnerAdmission_data() {
        QTest::addColumn<QString>("storageClass");
        QTest::addColumn<QString>("accessProfile");
        QTest::newRow("network") << QString("network") << QString("materializeOnce");
        QTest::newRow("local") << QString("local") << QString("directLocal");
    }

    void relayoutKeepsRunningThumbnailOwnerAdmission() {
        QFETCH(QString, storageClass);
        QFETCH(QString, accessProfile);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("blocked-thumbnail.png"));
        QImage source(640, 480, QImage::Format_RGBA8888);
        source.fill(Qt::darkMagenta);
        QVERIFY(source.save(backing, "PNG"));

        auto provider =
            QSharedPointer<BlockingThumbnailMaterializeProvider>::create(
                backing);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("thumbnail-relayout-single-flight"));
        QVERIFY(session);

        const QFileInfo backingInfo(backing);
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("remote")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("remote.png")},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("resourceId"), QStringLiteral("resource:remote")},
            {QStringLiteral("sourceKey"), QStringLiteral("network/remote")},
            {QStringLiteral("contentVersion"), QStringLiteral("strong-v1")},
            {QStringLiteral("versionStrength"), QStringLiteral("strong")},
            {QStringLiteral("storageClass"), storageClass},
            {QStringLiteral("accessProfile"), accessProfile},
            {QStringLiteral("mimeType"), QStringLiteral("image/png")},
            {QStringLiteral("size"), backingInfo.size()},
        }}, 1));

        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);
        ImageDecodeRequest request{
            .info = imageFile->info(),
            .targetSize = QSize(257, 193),
            .highPriority = true,
        };
        model->decodeImages({request});
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->entered.load(std::memory_order_acquire), 5000);

        // Masonry revokes its geometry lease before immediately asking for
        // the same stable tier again. The live decode remains the
        // shared owner and the second request must coalesce behind it.
        model->cancelAllDecodeRunners();
        model->decodeImages({request});
        provider->release.store(true, std::memory_order_release);

        QTRY_COMPARE_WITH_TIMEOUT(readySpy.size(), 1, 10000);
        QTest::qWait(250);
        QCOMPARE(readySpy.size(), 1);
        QCOMPARE(provider->materializations.load(), 1);

        runtime->shutdown();
    }

    void relayoutDropsQueuedPanelWorkWithoutCancelingWorkersOrViewer() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("queued.png");
        QImage image(48, 32, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<BlockingThumbnailMaterializeProvider>::create(path);
        DecodeManager manager(nullptr, 3, provider);
        manager.setImageCacheMode(CacheUsageMode::Off);
        QSignalSpy ready(&manager, &DecodeManager::imageReady);
        const auto requestFor = [&path](const QString &identity, const QString &owner) {
            ImageDecodeRequest request;
            request.info.path = identity;
            request.info.fileSize = QFileInfo(path).size();
            request.info.sourceVersionToken = "v1";
            request.info.source = {
                .resourceId = identity,
                .sourceKey = identity,
                .contentVersion = "v1",
                .versionStrength = "strong",
                .storageClass = "local",
                .accessProfile = "directLocal",
                .mimeType = "image/png",
                .size = QFileInfo(path).size(),
            };
            request.targetSize = QSize(24, 16);
            request.requestNamespace = owner;
            request.panelThumbnailRequest = true;
            request.checkCache = false;
            request.storeInPersistentCache = false;
            request.expandToCacheResolution = false;
            request.thumbnailTransformKey = "thumbnail-aspect-v1";
            return request;
        };
        manager.decodeImages({requestFor("running-0", "left"),
                              requestFor("running-1", "left"),
                              requestFor("running-2", "left")});
        QTRY_COMPARE_WITH_TIMEOUT(provider->materializations.load(), 3, 5000);
        auto viewer = requestFor("viewer", "left");
        viewer.panelThumbnailRequest = false;
        viewer.viewerRequest = true;
        manager.decodeImages({requestFor("obsolete", "left"),
                              requestFor("other-panel", "right"), viewer});
        QVERIFY(manager.cancelQueuedPanelThumbnailRequests({}).isEmpty());
        const auto canceled = manager.cancelQueuedPanelThumbnailRequests("left");
        QCOMPARE(canceled.size(), 1);
        QCOMPARE(canceled.first().info.sourceIdentity(), QString("obsolete"));
        QCOMPARE(canceled.first().targetSize, QSize(24, 16));
        QCOMPARE(canceled.first().thumbnailTransformKey, QString("thumbnail-aspect-v1"));
        QVERIFY(manager.cancelQueuedPanelThumbnailRequests("left").isEmpty());
        QCOMPARE(provider->materializations.load(), 3);
        provider->release.store(true, std::memory_order_release);
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 5, 10000);
        QSet<QString> completed;
        for (const auto &result : ready) {
            completed.insert(qvariant_cast<ImageDecodeRequest>(result.first()).info.sourceIdentity());
        }
        QCOMPARE(completed, QSet<QString>({"running-0", "running-1", "running-2", "viewer", "other-panel"}));
        manager.prepareToClose();
    }

    void openingImagePromotesOnePendingCatalogFitDecode() {
        QTemporaryDir directory;
        const QString path = directory.filePath("fit.png");
        QImage image(800, 600, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        provider->blockViewerFit = true;
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("priority-fit-single-flight");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 1), 1));
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        QSignalSpy decoded(decoder, &DecodeManager::imageReady);
        session->ensurePreviews();
        QTRY_VERIFY_WITH_TIMEOUT(provider->fitEntered.load(), 3000);
        session->setViewerOpen(true);
        for (int repeat = 0; repeat < 10; ++repeat) session->requestViewer(1920, 1080);
        provider->releaseFit.store(true);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerRequestStateAt(0), QString("ready"), 3000);
        QTest::qWait(250);
        int viewerDecodes = 0;
        for (const auto &result : decoded) {
            const auto request = qvariant_cast<ImageDecodeRequest>(result.at(0));
            if (request.viewerRequest && !qvariant_cast<QImage>(result.at(1)).isNull())
                ++viewerDecodes;
        }
        QCOMPARE(viewerDecodes, 1);
        runtime->shutdown();
    }

    void viewerFitPlanPrefersNextThenPreviousForSixteenImages() {
        QList<ImageFile *> items;
        QList<std::shared_ptr<ImageFile>> owned;
        for (int row = 0; row < 25; ++row) {
            auto item = std::make_shared<ImageFile>();
            item->setFolderPath("/virtual");
            item->setFileName(QString("fit-%1.png").arg(row));
            item->setIsImage(true);
            item->setFullSize(QSize(800, 600));
            ImageInfo info;
            info.path = item->fullPath();
            info.imageSize = QSize(800, 600);
            item->setInfo(info);
            owned.append(item);
            items.append(item.get());
        }
        ViewerImageCache cache("fit-order", QSharedPointer<ProviderImageStore>::create(),
                               "thumb", "async", -1);
        const auto plan = cache.planRequest(items, 12, QSize(160, 120), 16);
        QCOMPARE(plan.decodeRequests.size(), 16);
        for (int ordinal = 0; ordinal < 16; ++ordinal) {
            const int row = ordinal % 2 ? 12 + (ordinal + 1) / 2 : 12 - ordinal / 2;
            QCOMPARE(plan.decodeRequests[ordinal].info.path, items[row]->fullPath());
            QVERIFY(plan.decodeRequests[ordinal].fitToViewerRequest);
            QCOMPARE(plan.decodeRequests[ordinal].targetSize, QSize(160, 120));
        }
        // A non-image between neighbors must not put previous ahead of next.
        items[13] = nullptr;
        const auto gapPlan = cache.planRequest(items, 12, QSize(160, 120), 16);
        QCOMPARE(gapPlan.decodeRequests.size(), 16);
        QCOMPARE(gapPlan.decodeRequests[1].info.path, items[14]->fullPath());
        QCOMPARE(gapPlan.decodeRequests[2].info.path, items[11]->fullPath());
    }

    void viewerFitDemandReordersPendingOwnersAheadOfPanelThumbnails() {
        DecodeManager manager(nullptr, 4);
        manager.setImageCacheMode(CacheUsageMode::Off);
        manager.setInteractiveSource("fit-order", "hold-admission");
        QStringList ordered;
        QList<ImageDecodeRequest> requests;
        for (int ordinal = 15; ordinal >= 0; --ordinal) {
            ImageDecodeRequest request;
            request.requestNamespace = "fit-order";
            request.info.path = QString("/missing-fit-demand-%1.png").arg(ordinal);
            request.viewerRequest = true;
            request.fitToViewerRequest = true;
            request.targetSize = QSize(160, 120);
            requests.append(request);
            ordered.prepend(request.info.sourceIdentity());
        }
        ImageDecodeRequest panel = requests.last();
        panel.info.path = "/missing-panel-demand.png";
        panel.viewerRequest = false;
        panel.fitToViewerRequest = false;
        panel.panelThumbnailRequest = true;
        manager.setViewportDemand("fit-order", {panel.info.sourceIdentity()});
        requests.prepend(panel);
        QSignalSpy failed(&manager, &DecodeManager::imageReadFailed);
        manager.decodeImages(requests);
        // Pending owners must follow live ranks rather than old batch order.
        manager.setViewerDemand("fit-order", ordered);
        manager.setInteractiveSource("fit-order", {});
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 17, 3000);
        for (int ordinal = 0; ordinal < 16; ++ordinal)
            QCOMPARE(qvariant_cast<ImageDecodeRequest>(failed[ordinal][0]).info.path,
                     ordered[ordinal]);
        QCOMPARE(qvariant_cast<ImageDecodeRequest>(failed[16][0]).info.path, panel.info.path);
        manager.prepareToClose();
    }

    void fastViewerNavigationDropsObsoleteDemandWithoutLosingOtherOwners() {
        DecodeManager manager(nullptr, 4);
        manager.setImageCacheMode(CacheUsageMode::Off);
        manager.setInteractiveSource("left", "hold-admission");
        const auto requestFor = [](int row, const QString &owner) {
            ImageDecodeRequest request;
            request.requestNamespace = owner;
            request.info.path = QString("/missing-navigation-%1.png").arg(row);
            request.targetSize = QSize(160, 120);
            request.viewerRequest = true;
            request.fitToViewerRequest = true;
            return request;
        };
        QSignalSpy canceled(&manager, &DecodeManager::viewerDemandRequestCanceled);
        QSignalSpy failed(&manager, &DecodeManager::imageReadFailed);
        const auto other = requestFor(0, "right");
        manager.decodeImages({other});
        for (int row = 0; row < 500; ++row) {
            const auto current = requestFor(row, "left");
            const auto previous = requestFor(qMax(0, row - 1), "left");
            manager.setViewerDemand("left", {current.info.path, previous.info.path,
                                             current.info.path});
            manager.decodeImages({current});
        }
        QCOMPARE(canceled.size(), 498);
        QCOMPARE(failed.size(), 0);
        manager.setInteractiveSource("left", {});
        QTRY_COMPARE_WITH_TIMEOUT(failed.size(), 3, 3000);
        const auto current = qvariant_cast<ImageDecodeRequest>(failed[0][0]);
        QCOMPARE(current.info.path, requestFor(499, "left").info.path);
        QCOMPARE(current.requestNamespace, QString("left"));
        const auto previous = qvariant_cast<ImageDecodeRequest>(failed[1][0]);
        QCOMPARE(previous.info.path, requestFor(498, "left").info.path);
        QCOMPARE(qvariant_cast<ImageDecodeRequest>(failed[2][0]).requestNamespace,
                 QString("right"));
        manager.prepareToClose();
    }

    void viewerRestoresPanelThumbnailFromDiskWithoutOpeningTheSource_data() {
        QTest::addColumn<QString>("transform");
        QTest::newRow("legacy") << QStringLiteral("thumbnail-aspect-v1");
        QTest::newRow("current") << QString::fromLatin1(ZoinGallery::PanelThumbnailTransformKey);
    }

    void viewerRestoresPanelThumbnailFromDiskWithoutOpeningTheSource() {
        QFETCH(QString, transform);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString key = QUuid::createUuid().toString();
        const QString path = directory.filePath("missing.png");
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        decoder->setImageCacheMode(CacheUsageMode::OnlyCache);
        auto *session = runtime->createExternalSession("viewer-disk-thumbnail");
        ImageDecodeRequest cached;
        cached.info.path = key;
        cached.info.fileSize = 42;
        cached.info.sourceVersionToken = "v1";
        cached.info.imageSize = QSize(640, 480);
        cached.info.source = {
            .resourceId = key, .sourceKey = key, .contentVersion = "v1",
            .versionStrength = "strong", .storageClass = "network",
            .accessProfile = "materializeOnce", .mimeType = "image/png",
            .size = 42,
        };
        PersistentDerivedImageCache::storeMetadata(cached.info);
        cached.targetSize = QSize(80, 60);
        cached.thumbnailTransformKey = transform;
        QImage thumbnail(cached.targetSize, QImage::Format_RGB32);
        thumbnail.fill(Qt::red);
        const auto bytes = PersistentImageCache::createImageForCache(cached, thumbnail);
        QVERIFY(!bytes.isEmpty());
        PersistentImageCache::storeImage(cached, bytes);
        const QVariantMap row{{"entryId", key}, {"index", 1}, {"name", "missing.png"},
            {"isImage", true}, {"resourceId", key}, {"sourceKey", key},
            {"contentVersion", "v1"}, {"versionStrength", "strong"},
            {"storageClass", "network"}, {"accessProfile", "materializeOnce"},
            {"mimeType", "image/png"}, {"size", qint64(42)}, {"sizeKnown", true}};
        const QVariantMap first{{"entryId", "first"}, {"index", 0},
                                {"name", "first.txt"}, {"isImage", false}};
        QVERIFY(session->applyExternalCatalog({first, row}, 1));
        QCOMPARE(session->currentIndex(), 0);
        QVERIFY(session->viewerSourcesAt(1).isEmpty());
        session->setViewerOpen(true);
        session->requestPresentedViewerAt(1, 320, 240);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerSourcesAt(1).size(), 1, 3000);
        const QVariantMap restored = session->viewerSourcesAt(1).constFirst().toMap();
        QCOMPARE(restored.value("level").toInt(), 0);
        QVERIFY(!restored.value("source").toUrl().isEmpty());
        QCOMPARE(session->currentIndex(), 0);
        QCOMPARE(provider->materializations.load(), 0);
        runtime->shutdown();
    }

    void videoViewerPrefetchesSixteenFitImages_data() {
        QTest::addColumn<int>("entryMode");
        QTest::newRow("current-video") << 0;
        QTest::newRow("presented-video-before-panel-cursor") << 1;
        QTest::newRow("video-after-native-photo") << 2;
    }

    void videoViewerPrefetchesSixteenFitImages() {
        QFETCH(int, entryMode);
        QTemporaryDir directory;
        const QString path = directory.filePath("fit.png");
        QImage image(800, 600, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.enableVideoPlayback = true;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("video-fit-sixteen");
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
        QTRY_VERIFY_WITH_TIMEOUT(session->videoPlaybackAvailable(), 5000);
#else
        QSKIP("Video playback is disabled in this build");
#endif
        auto catalog = priorityCatalog(path, 25);
        for (int row : {10, 12, 14}) {
            auto video = catalog[row].toMap();
            video["isImage"] = false;
            video["name"] = QStringLiteral("video-%1.mp4").arg(row);
            video["thumbnailKind"] = QStringLiteral("video");
            video["mimeType"] = QStringLiteral("video/mp4");
            catalog[row] = video;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const int authorityRow = entryMode ? 0 : 12;
        QVERIFY(session->applyExternalState(QStringLiteral("priority-%1").arg(authorityRow), authorityRow, {}, 1));
        session->setViewerOpen(true);
        if (entryMode == 2) {
            session->requestViewer(160, 120);
            session->requestViewer(0, 0);
            QTRY_COMPARE_WITH_TIMEOUT(session->viewerRequestStateAt(0), QString("ready"), 5000);
            QTRY_COMPARE_WITH_TIMEOUT(model->viewerNativeFrameCount(), qsizetype(1), 5000);
        }
        const auto nativeFramesBeforeVideo = model->viewerNativeFrameCount();
        if (entryMode) session->requestPresentedViewerAt(12, 160, 120);
        else session->requestViewer(160, 120);
        const QList<int> videoFitRows{12, 13, 11, 15, 9, 16, 8, 17, 7, 18, 6, 19, 5, 20, 4, 21, 3};
        QCOMPARE(session->viewerFitPrefetchRows(), videoFitRows);
        QTRY_COMPARE_WITH_TIMEOUT(model->viewerFitFrameCount(), qsizetype(16), 5000);
        QCOMPARE(model->viewerNativeFrameCount(), nativeFramesBeforeVideo);
        QCOMPARE(session->currentIndex(), authorityRow);
        QVERIFY(session->viewerSourcesAt(12).isEmpty());
        QVERIFY(!provider->materializedRows().contains(12));
        for (int row : {11, 13}) {
            const auto sources = session->viewerSourcesAt(row);
            QVERIFY(std::any_of(sources.cbegin(), sources.cend(), [](const QVariant &source) {
                return source.toMap().value("level").toInt() == 1;
            }));
        }
        session->setViewerOpen(false);
        runtime->shutdown();
    }

    void remoteViewerPrefetchesSixteenFitImages() {
        QTemporaryDir directory;
        const QString path = directory.filePath("fit.png");
        QImage image(800, 600, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("fit-sixteen");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 25), 1));
        QVERIFY(session->applyExternalState("priority-12", 12, {}, 1));
        QCOMPARE(session->viewerFitByteBudget(), options.viewerFitCacheByteBudget);
        QCOMPARE(session->imageSourceRevisionAt(12), QString("v1"));
        session->setViewerOpen(true);
        session->requestViewerAt(5, 160, 120);
        QVERIFY(session->viewerFitPrefetchRows().isEmpty());
        QSignalSpy planChanged(session, &ZoinGallery::GallerySession::viewerFitPrefetchRowsChanged);
        session->requestViewer(160, 120);
        QCOMPARE(session->viewerFitPrefetchRows(), QList<int>{12});
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const QList<int> fitRows{12, 13, 11, 14, 10, 15, 9, 16, 8, 17, 7, 18, 6, 19, 5, 20};
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerFitPrefetchRows(), fitRows, 3000);
        QVERIFY(planChanged.size() >= 2);
        QTRY_COMPARE_WITH_TIMEOUT(model->viewerFitFrameCount(), qsizetype(16), 3000);
        session->requestViewerAt(24, 160, 120);
        QCOMPARE(session->viewerFitPrefetchRows(), fitRows);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        decoder->setImageCacheMode(CacheUsageMode::OnlyCache);
        QCOMPARE(session->viewerFitPrefetchRows(), QList<int>{12});
        decoder->setImageCacheMode(CacheUsageMode::Off);
        QCOMPARE(session->viewerFitPrefetchRows(), fitRows);
        session->requestPresentedViewerAt(23, 160, 120);
        QCOMPARE(session->currentIndex(), 12);
        QCOMPARE(session->viewerFitPrefetchRows().value(0), 23);
        session->setViewerOpen(false);
        QVERIFY(session->viewerFitPrefetchRows().isEmpty());
        runtime->shutdown();
    }

    void zeroFitBudgetPublishesOnlyTheSelectedRow() {
        QTemporaryDir directory;
        const QString path = directory.filePath("image.png");
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path));
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.viewerFitCacheByteBudget = 0;
        options.imageSourceProvider = QSharedPointer<PriorityTestProvider>::create(path, false);
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("fit-zero-budget");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 5), 1));
        QVERIFY(session->applyExternalState("priority-2", 2, {}, 1));
        session->setViewerOpen(true);
        session->requestViewer(16, 16);
        QTRY_COMPARE(session->viewerRequestStateAt(2), QString("ready"));
        QCOMPARE(session->viewerFitByteBudget(), qint64(0));
        QCOMPARE(session->viewerFitPrefetchRows(), QList<int>{2});
        runtime->shutdown();
    }

    void viewerPrefetchRefillsFailedCandidates_data() {
        QTest::addColumn<bool>("validMetadata");
        QTest::addColumn<bool>("videoAnchor");
        QTest::newRow("metadata-failure") << false << false;
        QTest::newRow("pixel-failure") << true << false;
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
        QTest::newRow("video-metadata-failure") << false << true;
        QTest::newRow("video-pixel-failure") << true << true;
#endif
    }

    void viewerPrefetchRefillsFailedCandidates() {
        QFETCH(bool, validMetadata);
        QFETCH(bool, videoAnchor);
        QTemporaryDir directory;
        const QString path = directory.filePath("good.png");
        QImage image(800, 600, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        const QString broken = directory.filePath("no-preview.dng");
        QFile file(broken);
        QVERIFY(file.open(QIODevice::WriteOnly));
        if (validMetadata) {
            QFile good(path);
            QVERIFY(good.open(QIODevice::ReadOnly));
            QByteArray encoded = good.readAll();
            const int pixels = encoded.indexOf("IDAT") + 4;
            QVERIFY(pixels >= 4);
            encoded[pixels] = char(encoded[pixels] ^ 0xff);
            file.write(encoded); // Valid dimensions, corrupt compressed pixels.
        } else {
            file.write("unsupported raw image without embedded preview");
        }
        file.close();
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        provider->failurePath = broken;
        provider->failedRows = {11, 13, 14, 15, 16, 17};
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.enableVideoPlayback = true;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("fit-failure-refill");
        auto catalog = priorityCatalog(path, 35);
        if (videoAnchor) {
            QTRY_VERIFY_WITH_TIMEOUT(session->videoPlaybackAvailable(), 5000);
            auto video = catalog[12].toMap();
            video["isImage"] = false;
            video["name"] = QStringLiteral("video.mp4");
            video["thumbnailKind"] = QStringLiteral("video");
            catalog[12] = video;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState("priority-12", 12, {}, 1));
        session->setViewerOpen(true);
        session->requestViewer(160, 120);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QTRY_COMPARE_WITH_TIMEOUT(model->viewerFitFrameCount(), qsizetype(16), 5000);
        for (const int row : provider->failedRows) {
            QVERIFY(model->viewerDecodeFailedAt(row));
            QCOMPARE(model->imageOriginalSizeAt(row).isValid(), validMetadata);
        }
        QVERIFY(!model->viewerDecodeFailedAt(12));
        QCOMPARE(session->adjacentImageIndex(12, 1), 18);
        QCOMPARE(session->adjacentImageIndex(12, -1), 10);
        QCOMPARE(session->adjacentViewableIndex(12, 1), 18);
        QCOMPARE(session->adjacentViewableIndex(12, -1), 10);
        model->clearViewer();
        QVERIFY(model->viewerDecodeFailedAt(13));
        QVariantList revised = priorityCatalog(path, 35);
        QVariantMap changed = revised[13].toMap();
        changed.insert("contentVersion", "v2");
        revised[13] = changed;
        QVERIFY(session->applyExternalCatalog(revised, 2));
        QVERIFY(!model->viewerDecodeFailedAt(13));
        QVERIFY(model->viewerDecodeFailedAt(11));
        QVERIFY(QFile::remove(broken));
        QVERIFY(QFile::copy(path, broken));
        QVERIFY(session->applyExternalState("priority-13", 13, {}, 2));
        session->requestViewer(160, 120);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerRequestStateAt(13), QString("ready"), 5000);
        QVERIFY(!session->viewerDecodeFailedAt(13));
        runtime->shutdown();
    }

    void viewerNavigationPreemptsOlderViewerAndOtherPanelReads() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        provider->blockBackgroundMaterializations = true;
        DecodeManager manager(nullptr, 4, provider);
        manager.setImageCacheMode(CacheUsageMode::Off);
        QList<ImageDecodeRequest> requests;
        for (int row = 0; row < 3; ++row) {
            ImageDecodeRequest request;
            request.requestNamespace = row == 1 ? "other-panel" : "viewer";
            request.viewerRequest = row != 1;
            request.panelThumbnailRequest = row == 1;
            request.info.path = QString("image-%1.png").arg(row);
            request.info.source = {
                .resourceId = QString("resource-%1").arg(row),
                .sourceKey = QString("viewer-priority-%1").arg(row),
                .contentVersion = "v1",
                .storageClass = "network",
                .accessProfile = "materializeOnce",
            };
            request.targetSize = QSize(96, 64);
            requests.append(request);
        }
        manager.setViewportDemand("other-panel", {requests[1].info.sourceIdentity()});
        QSignalSpy ready(&manager, &DecodeManager::imageReady);
        QSignalSpy failed(&manager, &DecodeManager::imageReadFailed);
        manager.decodeImages({requests[0], requests[1]});
        QTRY_COMPARE_WITH_TIMEOUT(provider->blockedMaterializations.load(), 2, 2000);
        manager.setInteractiveSource("viewer", requests[2].info.sourceIdentity(), "resource-2");
        manager.decodeImages({requests[2]});
        QTRY_COMPARE_WITH_TIMEOUT(provider->canceledMaterializations.load(), 2, 2000);
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 1, 2000);
        QCOMPARE(qvariant_cast<ImageDecodeRequest>(ready[0][0]).info.source.resourceId,
                 QString("resource-2"));
        QCOMPARE(failed.size(), 0);
        // Retained owners resume when the viewer stops waiting for its image.
        provider->releaseBackgroundMaterializations.store(true);
        manager.setInteractiveSource("viewer", {});
        QTRY_COMPARE_WITH_TIMEOUT(ready.size(), 3, 2000);
        QCOMPARE(failed.size(), 0);
        manager.prepareToClose();
    }

    void openingImageBypassesOccupiedBackgroundProbeLanes() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, true);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 4;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("priority-open");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 5), 1));
        session->ensurePreviews();
        QTRY_COMPARE_WITH_TIMEOUT(provider->blocked.load(), 2, 2000);
        QVERIFY(session->applyExternalState("priority-2", 2, {}, 1));
        session->setViewerOpen(true);
        session->requestViewer(160, 120);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerRequestStateAt(2), QString("ready"), 1500);
        QCOMPARE(provider->releaseMask.load(), 0);
        session->setViewerOpen(false);
        provider->releaseMask.store(3);
        QTRY_COMPARE_WITH_TIMEOUT(provider->completed.load(), 5, 2000);
        runtime->shutdown();
    }

    void scrollingPromotesAnAlreadyPendingBackgroundProbe() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, true);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 4;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("priority-scroll");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 5), 1));
        session->ensurePreviews();
        QTRY_COMPARE_WITH_TIMEOUT(provider->blocked.load(), 2, 2000);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestImageMetadata({3}, true);
        model->requestImageMetadata({}, false);
        provider->releaseMask.store(1);
        QTRY_VERIFY_WITH_TIMEOUT(provider->firstUnblocked.load() >= 0, 2000);
        QCOMPARE(provider->firstUnblocked.load(), 3);
        provider->releaseMask.store(3);
        runtime->shutdown();
    }

    void incrementalLayoutUpdateRetainsFullViewportDemand() {
        QQmlEngine engine;
        ViewportRecordingModel model;
        model.setRowCount(100);
        model.setColumnCount(1);
        for (int row = 0; row < model.rowCount(); ++row) {
            const auto index = model.index(row, 0);
            model.setData(index, QString::number(row), Qt::UserRole + 1000);
            model.setData(index, row, Qt::UserRole + 1001);
            model.setData(index, QStringLiteral("/photo-%1.jpg").arg(row), Qt::UserRole + 1002);
            model.setData(index, QStringLiteral("photo-%1.jpg").arg(row), Qt::UserRole + 1003);
            model.setData(index, QSize(80, 60), Qt::UserRole + 1004);
        }
        MasonryLayout layout;
        QQmlEngine::setContextForObject(&layout, engine.rootContext());
        layout.setSize(QSizeF(600, 400));
        layout.setPresentationMode(MasonryLayout::Grid);
        layout.setModel(&model);
        layout.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(model.visibleDemand.size() > 2, 2000);
        const QList<int> viewport = model.visibleDemand;
        const int calls = model.calls;
        model.setData(model.index(viewport.constFirst(), 0), QSize(80, 60),
                      FileListModel::ImageFullSizeRole);
        QTRY_VERIFY_WITH_TIMEOUT(model.calls > calls, 2000);
        QCOMPARE(model.visibleDemand, viewport);
    }

#if defined(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    void scrollingCancelsOffscreenVideoTransport() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        provider->blockBackgroundMaterializations = true;
        DecodeManager manager(nullptr, 4, provider);
        manager.setImageCacheMode(CacheUsageMode::Off);
        QList<ImageDecodeRequest> requests;
        for (int row = 0; row < 2; ++row) {
            ImageDecodeRequest request;
            request.requestNamespace = "video-viewport-preempt";
            request.panelThumbnailRequest = true;
            request.info.path = QString("video-%1.mp4").arg(row);
            request.info.thumbnailKind = "video";
            request.info.source = {
                .resourceId = QString("resource-%1").arg(row),
                .sourceKey = QString("video-priority-%1").arg(row),
                .contentVersion = "v1",
                .storageClass = "network",
                .accessProfile = "materializeOnce",
            };
            request.targetSize = QSize(96, 64);
            requests.append(request);
        }
        QSignalSpy failed(&manager, &DecodeManager::imageReadFailed);
        manager.decodeImages(requests);
        QTRY_COMPARE_WITH_TIMEOUT(provider->blockedMaterializations.load(), 2, 2000);
        manager.setViewportDemand("video-viewport-preempt", {"new-visible-source"});
        QTRY_COMPARE_WITH_TIMEOUT(provider->canceledMaterializations.load(), 2, 2000);
        QCOMPARE(failed.size(), 0);
        manager.cancelRequests("video-viewport-preempt");
        manager.prepareToClose();
    }
#endif

    void scrollingDoesNotWaitForOffscreenNetworkReads() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, true);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 4;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("priority-scroll-preempt");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 50), 1));
        session->ensurePreviews();
        QTRY_COMPARE_WITH_TIMEOUT(provider->blocked.load(), 2, 2000);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestImageMetadata({49}, true); // End
        for (int page = 1; page <= 10; ++page)
            model->requestImageMetadata({49 - page * 3}, true);
        model->requestImageMetadata({}, false);
        QTRY_VERIFY_WITH_TIMEOUT(provider->materializedRows().contains(19), 2000);
        QCOMPARE(provider->releaseMask.load(), 0);
        // Cancellation must retain the owner so returning can complete it.
        provider->releaseMask.store(3);
        model->requestImageMetadata({0}, true);
        QTRY_VERIFY_WITH_TIMEOUT(provider->materializedRows().contains(0), 2000);
        runtime->shutdown();
    }

    void scrollingPreemptsOffscreenMaterialization() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        provider->blockBackgroundMaterializations = true;
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 4;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("priority-scroll-materialize");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 50), 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestImageMetadata({0, 1}, true);
        QTRY_VERIFY_WITH_TIMEOUT(provider->blockedMaterializations.load() >= 2, 2000);
        model->requestImageMetadata({49}, true);
        for (int page = 1; page <= 10; ++page)
            model->requestImageMetadata({49 - page * 3}, true);
        model->requestImageMetadata({}, false);
        QTRY_VERIFY_WITH_TIMEOUT(provider->materializedRows().contains(19), 2000);
        QVERIFY(!provider->releaseBackgroundMaterializations.load());
        provider->releaseBackgroundMaterializations.store(true);
        model->requestImageMetadata({0}, true);
        QTRY_VERIFY_WITH_TIMEOUT(provider->materializedRows().contains(0), 2000);
        runtime->shutdown();
    }

    void viewportDemandDoesNotMaterializeOffscreenCatalog() {
        QTemporaryDir directory;
        const QString path = directory.filePath("priority.png");
        QImage image(160, 120, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        auto provider = QSharedPointer<PriorityTestProvider>::create(path, false);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("priority-bounded");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(path, 5), 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        model->requestImageMetadata({0}, true);
        model->requestImageMetadata({}, false);
        model->requestImageMetadata({}, false, true);
        QTRY_COMPARE_WITH_TIMEOUT(provider->completed.load(), 5, 3000);
        QTRY_VERIFY_WITH_TIMEOUT(provider->materializedRows().contains(0), 3000);
        QTest::qWait(300);
        QCOMPARE(provider->materializedRows(), QSet<int>{0});
        runtime->shutdown();
    }

    void sameRevisionCompletionPromotesProvisionalCatalogToSparse() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession("priority-sparse-completion");
        const QVariantList rows{entry("first", 0, "first.txt")};
        QVERIFY(session->applyExternalCatalog(rows, 1, {
            {QStringLiteral("currentPath"), QStringLiteral("/camera")},
            {QStringLiteral("catalogProvisional"), true},
        }));
        QCOMPARE(session->model()->rowCount(), 1);
        QPersistentModelIndex firstRow(session->model()->index(0, 0));
        QSignalSpy reset(session->model(), &QAbstractItemModel::modelReset);
        QVERIFY(session->applyExternalCatalog(rows, 1, {
            {QStringLiteral("currentPath"), QStringLiteral("/camera")},
            {QStringLiteral("catalogProvisional"), false},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("totalCount"), 6275},
        }));
        QCOMPARE(session->model()->rowCount(), 6275);
        QCOMPARE(reset.size(), 0);
        QVERIFY(firstRow.isValid());
        QCOMPARE(session->entryIdAt(firstRow.row()), QStringLiteral("first"));
        runtime->shutdown();
    }

    void sparseCatalogAddsDirectoryPreviewSourceWithoutReset() {
        QQmlEngine engine;
        auto provider = QSharedPointer<DirectoryPreviewFixture>::create();
        provider->names = {"photo.jpg"};
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.directoryPreviewProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("sparse-directory-source");
        const QVariantMap sparse{{"catalogRowsDeferred", true}, {"totalCount", 10}};
        const auto authoritative = previewFolder(0);
        auto provisional = authoritative;
        provisional.remove("directorySource");
        QVERIFY(session->applyExternalCatalog({provisional}, 1, sparse));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const QPersistentModelIndex firstRow(model->index(0, 0));
        QSignalSpy reset(model, &QAbstractItemModel::modelReset);

        QVERIFY(session->applyExternalCatalog({authoritative}, 2, sparse));

        QCOMPARE(reset.size(), 0);
        QVERIFY(firstRow.isValid());
        model->requestDirectoryPreviews({0});
        QTRY_VERIFY(model->directoryPreviewAvailable(0));
    }

    void embeddedProbePublishesCatalogGeometryBeforeFullMetadata() {
        QQmlEngine engine;
        auto provider = QSharedPointer<PriorityTestProvider>::create(QString(), true);
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("probe-geometry");
        QVERIFY(session->applyExternalCatalog(priorityCatalog(QString(), 1), 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        session->ensurePreviews();
        QTRY_COMPARE(provider->blocked.load(), 1);
        auto *manager = runtime->findChild<DecodeManager *>();
        QVERIFY(manager);
        ZoinGallery::ImageProbeResult result;
        result.request.source = model->imageSourceAt(0);
        result.request.requestNamespace = session->sessionId();
        result.status = ZoinGallery::ImageSourceProbeStatus::Found;
        result.preview = QImage(16, 12, QImage::Format_RGB32);
        result.preview.fill(Qt::red);
        result.sourceSize = QSize(800, 600);
        result.orientation = 6;
        manager->imageProbeReady(result);
        // Layout reads catalog geometry, not the temporary ImageFile facade.
        const auto index = model->index(0, 0);
        const QSize knownSize = index.data(ZoinGallery::ExternalCatalogModel::KnownImageSizeRole).toSize();
        const QVariantMap snapshot = index.data(ZoinGallery::ExternalCatalogModel::VisualSnapshotRole).toMap();
        provider->releaseMask.store(3);
        QCOMPARE(knownSize, QSize(600, 800));
        QVERIFY(snapshot.value("imageDimensionsKnown").toBool());
        QCOMPARE(snapshot.value("imageWidth").toInt(), 600);
        QCOMPARE(snapshot.value("imageHeight").toInt(), 800);
        runtime->shutdown();
    }

    void viewerFitPrefetchBypassesCatalogProbeBarrier() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("viewer-barrier.png"));
        QImage source(800, 600, QImage::Format_RGBA8888);
        source.fill(Qt::darkBlue);
        QVERIFY(source.save(backing, "PNG"));

        constexpr int CatalogSize = 6;
        const QString blockedSourceKey =
            QStringLiteral("network/barrier/1");
        auto provider = QSharedPointer<ViewerProbeBarrierProvider>::create(
            backing, blockedSourceKey);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("viewer-probe-barrier"));
        QVERIFY(session);

        const QFileInfo backingInfo(backing);
        QVariantList catalog;
        for (int row = 0; row < CatalogSize; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("remote-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("remote-%1.png").arg(row)},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("resourceId"),
                 QStringLiteral("resource:%1").arg(row)},
                {QStringLiteral("sourceKey"),
                 QStringLiteral("network/barrier/%1").arg(row)},
                {QStringLiteral("contentVersion"),
                 QStringLiteral("strong-v1-%1").arg(row)},
                {QStringLiteral("versionStrength"),
                 QStringLiteral("strong")},
                {QStringLiteral("storageClass"),
                 QStringLiteral("network")},
                {QStringLiteral("accessProfile"),
                 QStringLiteral("materializeOnce")},
                {QStringLiteral("mimeType"),
                 QStringLiteral("image/png")},
                {QStringLiteral("size"), backingInfo.size()},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QVERIFY(session->applyExternalState(
            QStringLiteral("remote-0"), 0, {}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        session->ensurePreviews();
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->blockedProbeEntered.load(std::memory_order_acquire),
            5000);
        QCOMPARE(provider->completedProbes.load(), CatalogSize - 1);

        session->setViewerOpen(true);
        session->requestViewer(160, 120);
        // Fit neighbors proceed while an unrelated catalog probe is blocked.
        QTRY_COMPARE_WITH_TIMEOUT(model->viewerFitFrameCount(),
                                  qsizetype(CatalogSize - 1), 5000);
        QCOMPARE(provider->materializations.load(), CatalogSize - 1);

        session->requestViewer(0, 0);
        QTRY_COMPARE_WITH_TIMEOUT(
            model->viewerNativeFrameCount(), qsizetype(1), 5000);
        QTest::qWait(500);
        // The blocked neighbor still prevents native prefetch, but it must not
        // hold the selected image's 100% texture behind the same barrier.
        QVERIFY(!provider->releaseBlockedProbe.load());
        QCOMPARE(model->viewerNativeFrameCount(), qsizetype(1));

        provider->releaseBlockedProbe.store(true,
                                             std::memory_order_release);
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->completedProbes.load() >= CatalogSize, 5000);
        QTest::qWait(250);
        // Metadata completion replays the retained viewer plan. It must stay
        // current-only until the Fit window has completed its 450 ms dwell.
        QCOMPARE(model->viewerNativeFrameCount(), qsizetype(1));
        QTRY_COMPARE_WITH_TIMEOUT(
            provider->materializations.load(), CatalogSize, 15000);

        runtime->shutdown();
    }

    void catalogFitPrimesCanonicalThumbnailWithoutSecondSourceRead() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("catalog-thumbnail.png"));
        QImage source(640, 480, QImage::Format_RGBA8888);
        source.fill(Qt::darkCyan);
        QVERIFY(source.save(backing, "PNG"));

        constexpr int CatalogSize = 3;
        auto provider =
            QSharedPointer<MaterializingTestProvider>::create(backing);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("catalog-thumbnail-prime"));
        QVERIFY(session);

        const QFileInfo backingInfo(backing);
        QVariantList catalog;
        for (int row = 0; row < CatalogSize; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("remote-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("remote-%1.png").arg(row)},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("resourceId"),
                 QStringLiteral("resource:%1").arg(row)},
                {QStringLiteral("sourceKey"),
                 QStringLiteral("network/catalog-thumbnail/%1").arg(row)},
                {QStringLiteral("contentVersion"),
                 QStringLiteral("strong-v1-%1").arg(row)},
                {QStringLiteral("versionStrength"),
                 QStringLiteral("strong")},
                {QStringLiteral("storageClass"),
                 QStringLiteral("network")},
                {QStringLiteral("accessProfile"),
                 QStringLiteral("materializeOnce")},
                {QStringLiteral("mimeType"),
                 QStringLiteral("image/png")},
                {QStringLiteral("size"), backingInfo.size()},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        session->ensurePreviews();
        QTRY_COMPARE_WITH_TIMEOUT(
            provider->materializations.load(), CatalogSize, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(
            runtime->thumbnailCacheFrameCount(),
            qsizetype(CatalogSize), 10000);

        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        QVERIFY(imageFileRole >= 0);
        QVERIFY(imageUrlRole >= 0);
        const QModelIndex targetIndex = session->model()->index(2, 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(targetIndex, imageFileRole)
                .value<QObject *>());
        QVERIFY(imageFile);

        ImageDecodeRequest request{
            .info = imageFile->info(),
            .targetSize = QSize(128, 96),
            .highPriority = true,
            .thumbnailTransformKey = QStringLiteral(
                "thumbnail-aspect-v1"),
        };
        model->decodeImages({request});
        QTRY_VERIFY_WITH_TIMEOUT(
            !session->model()->data(targetIndex, imageUrlRole)
                 .toString().isEmpty(),
            2000);
        QCOMPARE(provider->materializations.load(), CatalogSize);

        runtime->shutdown();
    }

    void catalogDiffDoesNotResumeFitBeforeNewProbeBarrier() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("catalog-diff-barrier.png"));
        QImage source(160, 120, QImage::Format_RGBA8888);
        source.fill(Qt::darkYellow);
        QVERIFY(source.save(backing, "PNG"));

        const QString blockedSourceKey = QStringLiteral("network/diff/3");
        auto provider = QSharedPointer<ViewerProbeBarrierProvider>::create(
            backing, blockedSourceKey);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("catalog-diff-probe-barrier"));
        QVERIFY(session);

        const QFileInfo backingInfo(backing);
        const auto remoteEntry = [&backingInfo](int row) {
            return QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("remote-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("remote-%1.png").arg(row)},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("resourceId"),
                 QStringLiteral("resource:%1").arg(row)},
                {QStringLiteral("sourceKey"),
                 QStringLiteral("network/diff/%1").arg(row)},
                {QStringLiteral("contentVersion"),
                 QStringLiteral("strong-v1-%1").arg(row)},
                {QStringLiteral("versionStrength"),
                 QStringLiteral("strong")},
                {QStringLiteral("storageClass"),
                 QStringLiteral("network")},
                {QStringLiteral("accessProfile"),
                 QStringLiteral("materializeOnce")},
                {QStringLiteral("mimeType"),
                 QStringLiteral("image/png")},
                {QStringLiteral("size"), backingInfo.size()},
            };
        };

        QVariantList catalog{remoteEntry(0), remoteEntry(1)};
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        session->ensurePreviews();
        QTRY_COMPARE_WITH_TIMEOUT(provider->materializations.load(), 2, 10000);

        catalog.append(remoteEntry(2));
        catalog.append(remoteEntry(3));
        QVERIFY(session->applyExternalCatalog(catalog, 2));
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->blockedProbeEntered.load(std::memory_order_acquire),
            5000);
        QTest::qWait(300);
        QCOMPARE(provider->materializations.load(), 2);

        provider->releaseBlockedProbe.store(true,
                                             std::memory_order_release);
        QTRY_COMPARE_WITH_TIMEOUT(provider->materializations.load(), 4, 10000);

        runtime->shutdown();
    }

    void backgroundRetriesDoNotStarveNinthSource() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("many-retries.png"));
        QImage source(96, 64, QImage::Format_RGBA8888);
        source.fill(Qt::darkGreen);
        QVERIFY(source.save(backing, "PNG"));

        constexpr int CatalogSize = 10;
        auto provider = QSharedPointer<FailFirstPerSourceProvider>::create(
            backing);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("background-retry-fairness"));
        QVERIFY(session);

        const QFileInfo backingInfo(backing);
        QVariantList catalog;
        for (int row = 0; row < CatalogSize; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("retry-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("retry-%1.png").arg(row)},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("resourceId"),
                 QStringLiteral("retry-resource:%1").arg(row)},
                {QStringLiteral("sourceKey"),
                 QStringLiteral("network/retry-fairness/%1").arg(row)},
                {QStringLiteral("contentVersion"),
                 QStringLiteral("strong-v1-%1").arg(row)},
                {QStringLiteral("versionStrength"),
                 QStringLiteral("strong")},
                {QStringLiteral("storageClass"),
                 QStringLiteral("network")},
                {QStringLiteral("accessProfile"),
                 QStringLiteral("materializeOnce")},
                {QStringLiteral("mimeType"),
                 QStringLiteral("image/png")},
                {QStringLiteral("size"), backingInfo.size()},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        session->ensurePreviews();

        const auto resolvedCount = [session] {
            int count = 0;
            for (int row = 0; row < CatalogSize; ++row) {
                if (session->imageOriginalSizeAt(row).isValid()) {
                    ++count;
                }
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(resolvedCount(), CatalogSize, 15000);
        QCOMPARE(provider->materializations.load(), CatalogSize * 2);

        runtime->shutdown();
    }

    void versionStrengthChangeInvalidatesPublishedAuthority() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("authority-strength-change"));
        QVERIFY(session);

        QVariantMap imageEntry{
            {QStringLiteral("entryId"), QStringLiteral("remote")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("remote.png")},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("resourceId"),
             QStringLiteral("authority-a/resource")},
            {QStringLiteral("sourceKey"),
             QStringLiteral("network/authority-image")},
            {QStringLiteral("contentVersion"), QStringLiteral("revision-1")},
            {QStringLiteral("versionStrength"), QStringLiteral("strong")},
            {QStringLiteral("storageClass"), QStringLiteral("network")},
            {QStringLiteral("accessProfile"),
             QStringLiteral("materializeOnce")},
            {QStringLiteral("mimeType"), QStringLiteral("image/png")},
            {QStringLiteral("size"), 42},
        };
        QVERIFY(session->applyExternalCatalog({imageEntry}, 1));

        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        QVERIFY(imageFileRole >= 0);
        QVERIFY(imageUrlRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);

        ImageDecodeRequest result{
            .info = imageFile->info(),
            .targetSize = QSize(32, 24),
            .requestNamespace = session->sessionId(),
        };
        QImage decoded(32, 24, QImage::Format_ARGB32_Premultiplied);
        decoded.fill(Qt::red);
        decodeManager->imageReady(result, decoded, {});
        const QModelIndex modelIndex = session->model()->index(0, 0);
        QVERIFY(!session->model()->data(modelIndex, imageUrlRole)
                     .toString().isEmpty());

        imageEntry.insert(QStringLiteral("versionStrength"),
                          QStringLiteral("session"));
        QVERIFY(session->applyExternalCatalog({imageEntry}, 2));
        QVERIFY(session->model()->data(modelIndex, imageUrlRole)
                    .toString().isEmpty());

        // A queued completion carrying the former strong authority contract
        // must not republish into the newly resource-scoped session identity.
        decodeManager->imageReady(result, decoded, {});
        QVERIFY(session->model()->data(modelIndex, imageUrlRole)
                    .toString().isEmpty());

        runtime->shutdown();
    }

    void progressiveRemotePassesProbeThenFitThenFiveNative() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("remote-source.png"));
        QImage source(2400, 1800, QImage::Format_RGBA8888);
        source.fill(Qt::darkCyan);
        QVERIFY(source.save(backing, "PNG"));

        auto provider =
            QSharedPointer<ProgressiveTestProvider>::create(backing);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("progressive-vfs"));
        QVERIFY(session);

        const QFileInfo backingInfo(backing);
        QVariantList catalog;
        constexpr int CatalogSize = 7;
        for (int row = 0; row < CatalogSize; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("remote-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("remote-%1.png").arg(row)},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("resourceId"),
                 QStringLiteral("resource:%1").arg(row)},
                {QStringLiteral("sourceKey"),
                 QStringLiteral("network/source/%1").arg(row)},
                {QStringLiteral("contentVersion"),
                 QStringLiteral("strong-version-%1").arg(row)},
                {QStringLiteral("versionStrength"),
                 QStringLiteral("strong")},
                {QStringLiteral("storageClass"),
                 QStringLiteral("network")},
                {QStringLiteral("accessProfile"),
                 QStringLiteral("nativeRange")},
                {QStringLiteral("mimeType"),
                 QStringLiteral("image/png")},
                {QStringLiteral("size"), backingInfo.size()},
            });
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        session->ensurePreviews();
        QTRY_COMPARE_WITH_TIMEOUT(
            provider->completedProbes.load(), CatalogSize, 5000);
        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        QVERIFY(imageUrlRole >= 0);
        for (int row = 0; row < CatalogSize; ++row) {
            QTRY_VERIFY_WITH_TIMEOUT(
                !session->model()->data(
                    session->model()->index(row, 0), imageUrlRole)
                     .toString().isEmpty(),
                5000);
        }

        QTRY_COMPARE_WITH_TIMEOUT(
            provider->firstMaterializationAfterProbes.load(),
            CatalogSize, 5000);
        QTRY_COMPARE_WITH_TIMEOUT(
            provider->materializations.load(), CatalogSize, 10000);
        QCOMPARE(provider->rangeReads.load(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            model->viewerFitFrameCount() >= CatalogSize, 20000);

        QVERIFY(session->applyExternalState(
            QStringLiteral("remote-3"), 3, {}, 1));
        session->setViewerOpen(true);
        // The catalog pass prepared the 1536px Fit tier. A tiny viewport grow
        // across that raw boundary must keep the same prepared URL instead of
        // decoding the same tier again and rejecting it as undersized.
        session->requestViewer(1536, 1152);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerSourceLevel(), 1, 5000);
        const QUrl stableFitSource = session->viewerSource();
        QVERIFY(!stableFitSource.isEmpty());
        session->requestViewer(1540, 1155);
        QCOMPARE(session->viewerSource(), stableFitSource);
        QTest::qWait(150);
        QCOMPARE(session->viewerSource(), stableFitSource);
        QCOMPARE(provider->materializations.load(), CatalogSize);

        session->requestViewer(0, 0);
        // The actively displayed image must enter its native decode immediately:
        // stretching the prepared Fit tier at 100% leaves the viewer visibly
        // soft. Neighbor native prefetch still waits for the separate dwell.
        QTRY_VERIFY_WITH_TIMEOUT(
            model->viewerNativeFrameCount() >= 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(
            model->viewerNativeFrameCount() == 5, 20000);
        // Fit and Native reuse the same bounded strong leases: no second
        // provider materialization and therefore no second network download.
        QCOMPARE(provider->materializations.load(), CatalogSize);

        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *center = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(3, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(center);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);
        ImageDecodeRequest tile{
            .info = center->info(),
            .targetSize = QSize(513, 342),
            .highPriority = true,
        };
        model->decodeImages({tile});
        QTRY_COMPARE_WITH_TIMEOUT(readySpy.size(), 1, 10000);
        tile.targetSize = QSize(514, 343);
        model->decodeImages({tile});
        QTest::qWait(150);
        // Both presentation sizes map to one 768px remote tier; layout jitter
        // neither decodes again nor re-enters the provider.
        QCOMPARE(readySpy.size(), 1);
        QCOMPARE(provider->materializations.load(), CatalogSize);

        runtime->shutdown();
    }

    void catalogDiffKeepsUnchangedInFlightProbeAlive() {
        auto provider =
            QSharedPointer<BlockingCatalogProbeProvider>::create();
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("targeted-catalog-diff"));
        QVERIFY(session);

        const auto remoteEntry = [](const QString &entryId,
                                    const QString &sourceKey,
                                    const QString &version) {
            return QVariantMap{
                {QStringLiteral("entryId"), entryId},
                {QStringLiteral("index"),
                 entryId == QStringLiteral("unchanged") ? 0 : 1},
                {QStringLiteral("name"), entryId + QStringLiteral(".jpg")},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("resourceId"),
                 QStringLiteral("resource:") + sourceKey},
                {QStringLiteral("sourceKey"), sourceKey},
                {QStringLiteral("contentVersion"), version},
                {QStringLiteral("versionStrength"),
                 QStringLiteral("strong")},
                {QStringLiteral("storageClass"),
                 QStringLiteral("network")},
                {QStringLiteral("accessProfile"),
                 QStringLiteral("nativeRange")},
                {QStringLiteral("mimeType"), QStringLiteral("image/jpeg")},
                {QStringLiteral("size"), 42},
            };
        };

        QVariantList catalog{
            remoteEntry(QStringLiteral("unchanged"),
                        QStringLiteral("network/unchanged"),
                        QStringLiteral("v1")),
            remoteEntry(QStringLiteral("changed"),
                        QStringLiteral("network/old"),
                        QStringLiteral("v1")),
        };
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        std::atomic_int unchangedResults{0};
        connect(decodeManager, &DecodeManager::imageProbeReady, this,
                [&unchangedResults](
                    const ZoinGallery::ImageProbeResult &result) {
                    if (result.request.source.sourceKey ==
                        QStringLiteral("network/unchanged")) {
                        ++unchangedResults;
                    }
                });

        session->ensurePreviews();
        QTRY_VERIFY_WITH_TIMEOUT(
            provider->unchangedProbeEntered.load(std::memory_order_acquire),
            5000);

        catalog[1] = remoteEntry(
            QStringLiteral("changed"), QStringLiteral("network/replacement"),
            QStringLiteral("v2"));
        const bool applied = session->applyExternalCatalog(catalog, 2);
        QTest::qWait(100);
        const bool canceledBeforeRelease =
            provider->unchangedProbeCanceled.load(std::memory_order_acquire);
        const int callsBeforeRelease =
            provider->unchangedProbeCalls.load(std::memory_order_acquire);
        provider->releaseUnchangedProbe.store(true,
                                              std::memory_order_release);

        QVERIFY(applied);
        QVERIFY(!canceledBeforeRelease);
        QCOMPARE(callsBeforeRelease, 1);
        QTRY_COMPARE_WITH_TIMEOUT(unchangedResults.load(), 1, 5000);
        QTest::qWait(100);
        QCOMPARE(provider->unchangedProbeCalls.load(), 1);
        QVERIFY(provider->otherProbeCalls.load() >= 1);

        runtime->shutdown();
    }

    void unknownSourceSizeRetriesTransportFailureWithoutPoisoningAdmission() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing = directory.filePath(
            QStringLiteral("retry-source.png"));
        QImage source(80, 60, QImage::Format_RGBA8888);
        source.fill(Qt::darkGreen);
        QVERIFY(source.save(backing, "PNG"));
        const QFileInfo backingInfo(backing);

        auto provider = QSharedPointer<RetryingMaterializeProvider>::create(
            backing, true);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 2;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("unknown-size-transport-retry"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("retry")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("retry-source.png")},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("resourceId"), QStringLiteral("resource:retry")},
            {QStringLiteral("sourceKey"), QStringLiteral("network/retry")},
            {QStringLiteral("contentVersion"), QStringLiteral("strong-v1")},
            {QStringLiteral("versionStrength"), QStringLiteral("strong")},
            {QStringLiteral("storageClass"), QStringLiteral("network")},
            {QStringLiteral("accessProfile"),
             QStringLiteral("materializeOnce")},
            {QStringLiteral("mimeType"), QStringLiteral("image/png")},
            // A stale numeric placeholder must be ignored when the host says
            // the source size is not authoritative.
            {QStringLiteral("size"), backingInfo.size()},
            {QStringLiteral("sizeKnown"), false},
        }}, 1));

        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);
        QCOMPARE(imageFile->info().source.size, qint64(-1));
        QCOMPARE(imageFile->info().fileSize, qint64(-1));

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy failedSpy(decodeManager,
                             &DecodeManager::imageReadFailed);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);
        QSignalSpy changedSpy(session->model(),
                              &QAbstractItemModel::dataChanged);

        ImageDecodeRequest request;
        request.info = imageFile->info();
        // Simulate a materialized QFile discovering its real size. Admission
        // must still be released with the host-authoritative -1 key.
        request.info.fileSize = backingInfo.size();
        request.targetSize = QSize(40, 30);
        request.highPriority = true;
        model->decodeImages({request});

        QTRY_COMPARE_WITH_TIMEOUT(failedSpy.size(), 1, 5000);
        QVERIFY(failedSpy.constFirst().at(0)
                    .value<ImageDecodeRequest>().sourceAccessFailed);
        QCOMPARE(provider->materializations.load(), 1);
        QCOMPARE(provider->lastDescriptorSize.load(), qint64(-1));

        // Transport retry is delayed, so a disconnected backend cannot spin
        // through materializations on synchronous layout notifications.
        QTest::qWait(350);
        QCOMPARE(changedSpy.size(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(changedSpy.size() >= 1, 1000);

        model->decodeImages({request});
        QTRY_COMPARE_WITH_TIMEOUT(readySpy.size(), 1, 5000);
        QVERIFY(!readySpy.constFirst().at(1).value<QImage>().isNull());
        QCOMPARE(provider->materializations.load(), 2);
        QCOMPARE(provider->lastDescriptorSize.load(), qint64(-1));

        runtime->shutdown();
    }

    void corruptMaterializedSourceStaysTerminalUntilExplicitRetry() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString corruptPath = directory.filePath(
            QStringLiteral("corrupt-source.heic"));
        QFile corrupt(corruptPath);
        QVERIFY(corrupt.open(QIODevice::WriteOnly));
        QCOMPARE(corrupt.write("not-a-heif-image"), qint64(16));
        corrupt.close();

        auto provider = QSharedPointer<RetryingMaterializeProvider>::create(
            corruptPath, false);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 2;
        options.persistentCache = false;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("corrupt-terminal"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("corrupt")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("corrupt-source.heic")},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("resourceId"),
             QStringLiteral("resource:corrupt")},
            {QStringLiteral("sourceKey"), QStringLiteral("network/corrupt")},
            {QStringLiteral("contentVersion"), QStringLiteral("strong-v1")},
            {QStringLiteral("versionStrength"), QStringLiteral("strong")},
            {QStringLiteral("storageClass"), QStringLiteral("network")},
            {QStringLiteral("accessProfile"),
             QStringLiteral("materializeOnce")},
            {QStringLiteral("mimeType"), QStringLiteral("image/heic")},
            {QStringLiteral("size"), QFileInfo(corruptPath).size()},
        }}, 1));

        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy failedSpy(decodeManager,
                             &DecodeManager::imageReadFailed);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);
        ImageDecodeRequest request;
        request.info = imageFile->info();
        request.targetSize = QSize(32, 32);
        request.highPriority = true;
        model->decodeImages({request});

        QTRY_VERIFY_WITH_TIMEOUT(
            readySpy.size() + failedSpy.size() == 1, 5000);
        if (!readySpy.isEmpty()) {
            QVERIFY(readySpy.constFirst().at(1).value<QImage>().isNull());
        }
        if (!failedSpy.isEmpty()) {
            QVERIFY(!failedSpy.constFirst().at(0)
                         .value<ImageDecodeRequest>().sourceAccessFailed);
        }
        const int firstReadyCount = readySpy.size();
        const int firstFailedCount = failedSpy.size();

        // Decoder corruption is terminal for this automatic request. Only a
        // later explicit layout/user request is allowed to try it again.
        QTest::qWait(750);
        QCOMPARE(readySpy.size(), firstReadyCount);
        QCOMPARE(failedSpy.size(), firstFailedCount);

        model->decodeImages({request});
        QTRY_VERIFY_WITH_TIMEOUT(
            readySpy.size() + failedSpy.size() == 2, 5000);

        runtime->shutdown();
    }

    void externalCatalogUsesOpaqueSourceIdentityAndSharedMaterialization() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString backing =
            directory.filePath(QStringLiteral("materialized-blob"));
        QImage source(48, 32, QImage::Format_RGBA8888);
        source.fill(Qt::cyan);
        QVERIFY(source.save(backing, "PNG"));

        auto provider =
            QSharedPointer<MaterializingTestProvider>::create(backing);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.imageSourceProvider = provider;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *left =
            runtime->createExternalSession(QStringLiteral("vfs-left"));
        ZoinGallery::GallerySession *right =
            runtime->createExternalSession(QStringLiteral("vfs-right"));
        QVERIFY(left);
        QVERIFY(right);

        const QFileInfo backingInfo(backing);
        const QString opaqueVersion =
            QStringLiteral("etag:\"abc\"/revision#42");
        const QVariantMap remoteEntry{
            {QStringLiteral("entryId"), QStringLiteral("remote-image")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("remote.png")},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("resourceId"), QStringLiteral("resource:7")},
            {QStringLiteral("sourceKey"),
             QStringLiteral("cloudfox/google/item-7")},
            {QStringLiteral("contentVersion"), opaqueVersion},
            {QStringLiteral("versionStrength"), QStringLiteral("strong")},
            {QStringLiteral("storageClass"), QStringLiteral("remote")},
            {QStringLiteral("accessProfile"), QStringLiteral("hybrid-range")},
            {QStringLiteral("mimeType"), QStringLiteral("image/png")},
            {QStringLiteral("size"), backingInfo.size()},
        };
        QVERIFY(left->applyExternalCatalog({remoteEntry}, 1));
        QVERIFY(right->applyExternalCatalog({remoteEntry}, 1));
        QVERIFY(left->localPathAt(0).isEmpty());
        QCOMPARE(left->model()->data(
                     left->model()->index(0, 0),
                     left->model()->roleNames().key("versionToken"))
                     .toString(),
                 opaqueVersion);

        auto *leftModel = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            left->model());
        auto *rightModel = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            right->model());
        QVERIFY(leftModel);
        QVERIFY(rightModel);
        leftModel->requestImageMetadata({0}, true);
        rightModel->requestImageMetadata({0}, true);
        QTRY_COMPARE_WITH_TIMEOUT(leftModel->imageOriginalSizeAt(0),
                                  QSize(48, 32), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(rightModel->imageOriginalSizeAt(0),
                                  QSize(48, 32), 5000);
        QCOMPARE(provider->materializations.load(), 1);
        QCOMPARE(provider->lastResourceId, QStringLiteral("resource:7"));

        // A resolved backing path and display timestamp enrich an immutable
        // opaque revision; they do not invalidate already-known dimensions.
        QSignalSpy changed(leftModel, &QAbstractItemModel::dataChanged);
        const QVariantMap enrichment{{"entryId", "remote-image"},
            {"localPath", backing},
            {"mtimeNanos", backingInfo.lastModified().toMSecsSinceEpoch() * qint64(1'000'000)}};
        QVERIFY(leftModel->applyMetadata({enrichment}));
        QCOMPARE(changed.size(), 1);
        const auto enrichedRoles = changed[0][2].value<QList<int>>();
        QVERIFY(enrichedRoles.contains(ZoinGallery::ExternalCatalogModel::LocalPathRole));
        QVERIFY(enrichedRoles.contains(FileListModel::LastModifiedRole));
        QVERIFY(enrichedRoles.contains(ZoinGallery::ExternalCatalogModel::VisualSnapshotRole));
        QVERIFY(!enrichedRoles.contains(FileListModel::IsImageRole));
        QVERIFY(!enrichedRoles.contains(FileListModel::ImageFullSizeRole));
        QVERIFY(!enrichedRoles.contains(FileListModel::ImageIdUrlRole));
        QCOMPARE(leftModel->imageOriginalSizeAt(0), QSize(48, 32));
        QCOMPARE(left->localPathAt(0), backing);
        QCOMPARE(leftModel->data(leftModel->index(0, 0),
            ZoinGallery::ExternalCatalogModel::VersionTokenRole).toString(), opaqueVersion);
        changed.clear();
        QVERIFY(leftModel->applyMetadata({enrichment}));
        QCOMPARE(changed.size(), 0);
        QVERIFY(leftModel->applyMetadata({QVariantMap{{"entryId", "remote-image"},
            {"contentVersion", "revision-43"}}}));
        QCOMPARE(changed.size(), 1);
        const auto replacementRoles = changed[0][2].value<QList<int>>();
        QVERIFY(replacementRoles.contains(FileListModel::IsImageRole));
        QVERIFY(replacementRoles.contains(FileListModel::ImageFullSizeRole));
        QVERIFY(replacementRoles.contains(FileListModel::ImageIdUrlRole));

        runtime->shutdown();
    }

    void scansAndWatchesLocalFilesystemSession() {
        QTemporaryDir leftDirectory;
        QTemporaryDir rightDirectory;
        QVERIFY(leftDirectory.isValid());
        QVERIFY(rightDirectory.isValid());

        QVERIFY(QDir(leftDirectory.path()).mkdir(QStringLiteral("folder")));
        QFile textFile(leftDirectory.filePath(QStringLiteral("note.txt")));
        QVERIFY(textFile.open(QIODevice::WriteOnly));
        QVERIFY(textFile.write("hello") == 5);
        textFile.close();
        QImage image(24, 18, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::magenta);
        const QString imagePath =
            leftDirectory.filePath(QStringLiteral("pixel.png"));
        QVERIFY(image.save(imagePath));

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *left =
            runtime->createSession(QStringLiteral("local/left"));
        ZoinGallery::GallerySession *right =
            runtime->createSession(QStringLiteral("local-right"));
        QVERIFY(left);
        QVERIFY(right);
        QCOMPARE(left->sourceKind(),
                 ZoinGallery::GallerySession::LocalFilesystemSource);
        QVERIFY(left->localSource());
        QVERIFY(left->fileListModel());
        QVERIFY(left->galleryViewModel());
        QVERIFY(left->selectedImagesModel());
        QVERIFY(left->imageModel());
        QCOMPARE(left->sessionId(), QStringLiteral("local_left"));
        QCOMPARE(runtime->createSession(QStringLiteral("local_left")), left);

        QVERIFY(left->cd(leftDirectory.path()) >= 0);
        QCOMPARE(right->cd(rightDirectory.path()), -1);
        QCOMPARE(left->currentPath(), leftDirectory.path());
        QTRY_COMPARE_WITH_TIMEOUT(left->model()->rowCount(), 3, 5000);
        auto *leftGallery = qobject_cast<GalleryViewModel *>(
            left->galleryViewModel());
        QVERIFY(leftGallery);
        leftGallery->setSortMode(GalleryViewModel::NameAscending);
        QCOMPARE(left->entryNameAt(0), QStringLiteral("folder"));
        QCOMPARE(left->entryNameAt(1), QStringLiteral("note.txt"));
        QCOMPARE(left->entryNameAt(2), QStringLiteral("pixel.png"));
        QCOMPARE(left->entryIdAt(2), imagePath);
        QVERIFY(left->isDirectoryAt(0));
        QVERIFY(left->isImageAt(2));

        const qulonglong selectionRevision = left->selectionRevision();
        left->requestToggleSelection(2);
        QTRY_VERIFY_WITH_TIMEOUT(
            left->selectionRevision() > selectionRevision, 2000);
        QVERIFY(left->isSelectedAt(2));

        QFile watchedFile(
            leftDirectory.filePath(QStringLiteral("watched.txt")));
        QVERIFY(watchedFile.open(QIODevice::WriteOnly));
        QVERIFY(watchedFile.write("watch") == 5);
        watchedFile.close();
        QTRY_COMPARE_WITH_TIMEOUT(left->model()->rowCount(), 4, 7000);
        QVERIFY(left->catalogRevision() > 0);

        left->shutdown();
        QVERIFY(left->shutdownComplete());
        QVERIFY(!right->shutdownComplete());
        runtime->shutdown();
        QVERIFY(right->shutdownComplete());
    }

    void localViewerPrefetchFollowsSortedProxyOrder_data() {
        QTest::addColumn<bool>("videoAnchor");
        QTest::newRow("image") << false;
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
        QTest::newRow("video") << true;
#endif
    }

    void localViewerPrefetchFollowsSortedProxyOrder() {
        QFETCH(bool, videoAnchor);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        constexpr int imageCount = 24;
        for (int sourceRow = 0; sourceRow < imageCount; ++sourceRow) {
            const QString path = directory.filePath(
                QStringLiteral("image-%1.png")
                    .arg(sourceRow, 2, 10, QLatin1Char('0')));
            QImage image(640, 480, QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor::fromHsv((sourceRow * 29) % 360, 190, 220));
            QVERIFY2(image.save(path), qPrintable(path));

            // Deliberately make modified-time order unrelated to the raw
            // name/source order. Seven is coprime with 24, so every rank is
            // unique and the proxy has a deterministic permutation.
            QFile stampedFile(path);
            QVERIFY(stampedFile.open(QIODevice::ReadWrite));
            const qint64 modifiedRank = (sourceRow * 7) % imageCount;
            QVERIFY(stampedFile.setFileTime(
                QDateTime::fromMSecsSinceEpoch(
                    1'700'000'000'000LL + modifiedRank * 1000,
                    QTimeZone::UTC),
                QFileDevice::FileModificationTime));
        }

        if (videoAnchor) {
            const QString videoPath = directory.filePath("video.mp4");
            QVERIFY(QFile::copy(QFINDTESTDATA("data/gallery-video-playback.mp4"), videoPath));
            QFile videoFile(videoPath);
            QVERIFY(videoFile.open(QIODevice::ReadWrite));
            QVERIFY(videoFile.setFileTime(QDateTime::fromMSecsSinceEpoch(
                1'700'000'011'500LL, QTimeZone::UTC), QFileDevice::FileModificationTime));
        }

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        options.enableVideoPlayback = true;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createSession(QStringLiteral("sorted-prefetch"));
        QVERIFY(session);
        QVERIFY(session->cd(directory.path()) >= 0);
        const int catalogCount = imageCount + int(videoAnchor);
        QTRY_COMPARE_WITH_TIMEOUT(session->model()->rowCount(), catalogCount,
                                  5000);

        auto *fileList = qobject_cast<FileListModel *>(
            session->fileListModel());
        auto *gallery = qobject_cast<GalleryViewModel *>(
            session->galleryViewModel());
        QVERIFY(fileList);
        QVERIFY(gallery);
        gallery->setSortMode(GalleryViewModel::ModifiedDescending);

        constexpr int centerViewRow = 12;
        QTRY_VERIFY_WITH_TIMEOUT(
            gallery->mapToSourceRow(centerViewRow) != centerViewRow, 2000);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (int viewRow = 0; viewRow < catalogCount; ++viewRow) {
                if (session->isImageAt(viewRow) && session->imageOriginalSizeAt(viewRow) != QSize(640, 480)) {
                    return false;
                }
            }
            return true;
        }(), 10000);

        const QVariantList orderedRows =
            gallery->viewerPrefetchSourceRows(centerViewRow, 16);
        QCOMPARE(orderedRows.size(), 16);
        QCOMPARE(session->isVideoAt(centerViewRow), videoAnchor);
        QCOMPARE(orderedRows.at(videoAnchor ? 0 : 1).toInt(),
                 gallery->mapToSourceRow(centerViewRow + 1));
        QSet<int> expectedSourceRows;
        for (const QVariant &row : orderedRows) {
            expectedSourceRows.insert(row.toInt());
        }
        QCOMPARE(expectedSourceRows.size(), 16);

        session->setCurrentIndex(centerViewRow);
        session->setViewerOpen(true);
        session->requestViewer(320, 240);

        QList<int> fitRows{centerViewRow};
        for (const auto &sourceRow : orderedRows) {
            const int row = gallery->mapFromSourceRow(sourceRow.toInt());
            if (row != centerViewRow) fitRows.append(row);
        }
        QCOMPARE(session->viewerFitPrefetchRows(), fitRows);
        QCOMPARE(session->viewerFitByteBudget(), options.viewerFitCacheByteBudget);

        const auto preparedFitSourceRows = [&] {
            QSet<int> result;
            for (int sourceRow = 0; sourceRow < catalogCount; ++sourceRow) {
                const auto sources = fileList->viewerImageSourcesForIndex(
                    sourceRow, QSize(320, 240));
                const bool hasPreparedFit = std::any_of(
                    sources.cbegin(), sources.cend(),
                    [](const auto &source) { return source.second == 1; });
                if (hasPreparedFit) {
                    result.insert(sourceRow);
                }
            }
            return result;
        };
        QTRY_COMPARE_WITH_TIMEOUT(preparedFitSourceRows(), expectedSourceRows,
                                  15000);

        for (const int sourceRow : std::as_const(expectedSourceRows)) {
            const auto sources = fileList->viewerImageSourcesForIndex(
                sourceRow, QSize(320, 240));
            const auto fit = std::find_if(
                sources.crbegin(), sources.crend(),
                [](const auto &source) { return source.second == 1; });
            QVERIFY(fit != sources.crend());
            const QString imageId = fit->first.section(QLatin1Char('/'), -1);
            const QSize preparedSize =
                fileList->viewerForImageId(imageId).size();
            QVERIFY(preparedSize.width() >= 320);
            QVERIFY(preparedSize.height() >= 240);
        }

        const int nextViewRow =
            session->adjacentImageIndex(centerViewRow, 1);
        const int nextSourceRow = gallery->mapToSourceRow(nextViewRow);
        const auto nextSources = fileList->viewerImageSourcesForIndex(
            nextSourceRow, QSize(320, 240));
        QVERIFY(!nextSources.isEmpty());
        const QUrl prefetchedNextSource(nextSources.constLast().first);
        session->setCurrentIndex(nextViewRow);
        session->requestViewer(320, 240);
        QCOMPARE(session->viewerSource(), prefetchedNextSource);

        // Do not leak this test's persistent standalone sort preference into
        // subsequent local-session tests or developer runs.
        gallery->setSortMode(GalleryViewModel::NameAscending);
        runtime->shutdown();
    }

    void localPreparedViewerTierUsesExplicitSizeNotLastRequestMode() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const QString currentPath =
            directory.filePath(QStringLiteral("a-current.png"));
        const QString neighborPath =
            directory.filePath(QStringLiteral("b-neighbor.png"));
        QImage currentImage(1800, 1200,
                            QImage::Format_ARGB32_Premultiplied);
        currentImage.fill(Qt::red);
        QVERIFY(currentImage.save(currentPath));
        QImage neighborImage(1200, 1800,
                             QImage::Format_ARGB32_Premultiplied);
        neighborImage.fill(Qt::blue);
        QVERIFY(neighborImage.save(neighborPath));

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 3;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createSession(QStringLiteral("explicit-viewer-tier"));
        QVERIFY(session);
        QVERIFY(session->cd(directory.path()) >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(session->model()->rowCount(), 2, 5000);

        auto *fileList = qobject_cast<FileListModel *>(
            session->fileListModel());
        auto *gallery = qobject_cast<GalleryViewModel *>(
            session->galleryViewModel());
        QVERIFY(fileList);
        QVERIFY(gallery);
        gallery->setSortMode(GalleryViewModel::NameAscending);
        QTRY_COMPARE_WITH_TIMEOUT(
            session->imageOriginalSizeAt(0), QSize(1800, 1200), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(
            session->imageOriginalSizeAt(1), QSize(1200, 1800), 10000);

        constexpr int currentViewRow = 0;
        constexpr int neighborViewRow = 1;
        const int neighborSourceRow =
            gallery->mapToSourceRow(neighborViewRow);
        QVERIFY(neighborSourceRow >= 0);
        session->setCurrentIndex(currentViewRow);
        session->setViewerOpen(true);

        const QSize fitViewport(640, 420);
        const QSize expectedFitSize = QSize(1200, 1800).scaled(
            fitViewport, Qt::KeepAspectRatio);
        fileList->requestViewerAt(neighborSourceRow, fitViewport.width(),
                                  fitViewport.height());
        QString fitUrl;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            fitUrl = fileList->preparedViewerImageUrlForIndex(
                neighborSourceRow, fitViewport.width(),
                fitViewport.height());
            if (fitUrl.isEmpty()) {
                return false;
            }
            const QString imageId =
                fitUrl.section(QLatin1Char('/'), -1);
            const QSize preparedSize =
                fileList->viewerForImageId(imageId).size();
            return preparedSize.width() >= expectedFitSize.width()
                && preparedSize.height() >= expectedFitSize.height();
        }(), 15000);

        // Populate the native tier after Fit so an implicit "best image"
        // lookup would be governed by the wrong last request mode.  The
        // explicitly-sized presentation query must remain stable.
        fileList->requestViewerAt(neighborSourceRow, -1, -1);
        QString nativeUrl;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            nativeUrl = fileList->preparedViewerImageUrlForIndex(
                neighborSourceRow, -1, -1);
            if (nativeUrl.isEmpty()) {
                return false;
            }
            const QString imageId =
                nativeUrl.section(QLatin1Char('/'), -1);
            return fileList->fullSizeViewerForImageId(imageId).size()
                == QSize(1200, 1800);
        }(), 15000);
        QVERIFY(nativeUrl != fitUrl);
        QCOMPARE(fileList->preparedViewerImageUrlForIndex(
                     neighborSourceRow, fitViewport.width(),
                     fitViewport.height()),
                 fitUrl);
        QCOMPARE(session->currentIndex(), currentViewRow);

        // Keep developer and later-test standalone preferences deterministic.
        gallery->setSortMode(GalleryViewModel::NameAscending);
        runtime->shutdown();
    }

    void destroyedLocalSessionDisconnectsSharedManagerCallbacks() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString imagePath =
            directory.filePath(QStringLiteral("survivor.bmp"));
        QImage source(96, 64, QImage::Format_RGB32);
        source.fill(QColor(QStringLiteral("#4c6ef5")));
        QVERIFY(source.save(imagePath, "BMP"));

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 3;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);

        auto *shortLivedOwner = new QObject;
        QPointer<ZoinGallery::GallerySession> shortLived =
            runtime->createSession(QStringLiteral("short-lived"),
                                   shortLivedOwner);
        ZoinGallery::GallerySession *survivor =
            runtime->createSession(QStringLiteral("survivor"));
        QVERIFY(shortLived);
        QVERIFY(survivor);
        QPointer<QObject> destroyedFileList =
            shortLived->fileListModel();
        auto *survivingFileList = qobject_cast<FileListModel *>(
            survivor->fileListModel());
        QVERIFY(destroyedFileList);
        QVERIFY(survivingFileList);

        QVERIFY(survivor->cd(directory.path()) >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(survivor->model()->rowCount(), 1, 5000);
        QCOMPARE(survivor->localPathAt(0), imagePath);

        // The external owner destroys GallerySession and its FileListModel,
        // while GalleryRuntime and its shared DecodeManager deliberately stay
        // alive for the other panel.
        delete shortLivedOwner;
        QVERIFY(shortLived.isNull());
        QVERIFY(destroyedFileList.isNull());
        QVERIFY(!survivor->shutdownComplete());

        QSignalSpy survivingTasksSpy(
            survivingFileList, &FileListModel::runningTasksChanged);
        // This synchronous emission deterministically enters every remaining
        // connection. Before the QObject context fix it also entered the
        // lambda capturing the deleted FileListModel and caused a UAF.
        decodeManager->runningTasksChanged(
            QStringLiteral("lifetime-probe"),
            {QStringLiteral("manual shared-manager emission")});
        QCOMPARE(survivingTasksSpy.size(), 1);

        QSignalSpy decodedSpy(decodeManager, &DecodeManager::imageReady);
        ImageDecodeRequest request;
        request.info.path = imagePath;
        request.info.lastModified = QFileInfo(imagePath).lastModified();
        request.info.fileSize = QFileInfo(imagePath).size();
        request.info.imageSize = source.size();
        request.targetSize = QSize(48, 32);
        request.requestNamespace =
            QStringLiteral("zoingallery.local.survivor.catalog");
        request.viewerRequest = false;
        request.checkCache = false;
        request.expandToCacheResolution = false;
        request.storeInPersistentCache = false;
        decodeManager->decodeImages({request});

        QTRY_VERIFY_WITH_TIMEOUT(decodedSpy.size() >= 1, 5000);
        bool matchingDecodeCompleted = false;
        for (const QList<QVariant> &arguments : decodedSpy) {
            const ImageDecodeRequest completed =
                qvariant_cast<ImageDecodeRequest>(arguments.at(0));
            const QImage decoded = qvariant_cast<QImage>(arguments.at(1));
            if (completed.requestNamespace == request.requestNamespace &&
                completed.info.path == imagePath && !decoded.isNull()) {
                matchingDecodeCompleted = true;
                QCOMPARE(decoded.size(), request.targetSize);
                break;
            }
        }
        QVERIFY(matchingDecodeCompleted);
        QTRY_VERIFY_WITH_TIMEOUT(survivingTasksSpy.size() > 1, 5000);
        QCOMPARE(survivor->model()->rowCount(), 1);
        QCOMPARE(survivor->entryNameAt(0), QStringLiteral("survivor.bmp"));

        runtime->shutdown();
        QVERIFY(survivor->shutdownComplete());
    }

    void destroyLocalSessionDuringActiveDecodeKeepsSharedRuntimeUsable() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        const QString largeImagePath =
            directory.filePath(QStringLiteral("active-session.png"));
        QImage largeImage(3072, 3072,
                          QImage::Format_ARGB32_Premultiplied);
        largeImage.fill(QColor(QStringLiteral("#6c5ce7")));
        QVERIFY(largeImage.save(largeImagePath, "PNG"));

        const QString survivorImagePath =
            directory.filePath(QStringLiteral("survivor.bmp"));
        QImage survivorImage(96, 64, QImage::Format_RGB32);
        survivorImage.fill(QColor(QStringLiteral("#00b894")));
        QVERIFY(survivorImage.save(survivorImagePath, "BMP"));

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 3;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);

        auto *shortLivedOwner = new QObject;
        QPointer<ZoinGallery::GallerySession> shortLived =
            runtime->createSession(QStringLiteral("active-short-lived"),
                                   shortLivedOwner);
        ZoinGallery::GallerySession *survivor =
            runtime->createSession(QStringLiteral("active-survivor"));
        QVERIFY(shortLived);
        QVERIFY(survivor);
        auto *shortLivedModel = qobject_cast<FileListModel *>(
            shortLived->fileListModel());
        auto *survivorModel = qobject_cast<FileListModel *>(
            survivor->fileListModel());
        QVERIFY(shortLivedModel);
        QVERIFY(survivorModel);
        QPointer<QObject> destroyedFileList = shortLivedModel;

        ImageDecodeRequest largeRequest;
        largeRequest.info.path = largeImagePath;
        largeRequest.info.lastModified =
            QFileInfo(largeImagePath).lastModified();
        largeRequest.info.fileSize = QFileInfo(largeImagePath).size();
        largeRequest.info.imageSize = largeImage.size();
        largeRequest.targetSize = largeImage.size();
        largeRequest.viewerRequest = true;
        largeRequest.checkCache = false;
        largeRequest.expandToCacheResolution = false;
        largeRequest.storeInPersistentCache = false;

        // Keep both decode workers occupied long enough for the main thread
        // to observe an active task before destroying its owning session.
        QList<ImageDecodeRequest> largeRequests;
        largeRequests.fill(largeRequest, 12);
        QSignalSpy tasksSpy(
            decodeManager, &DecodeManager::runningTasksChanged);
        shortLivedModel->decodeImages(largeRequests);

        const auto observedActiveWorker = [&tasksSpy] {
            for (const QList<QVariant> &arguments : tasksSpy) {
                bool ok = false;
                const int active = arguments.at(0)
                                       .toString()
                                       .section(QLatin1Char('/'), 0, 0)
                                       .toInt(&ok);
                if (ok && active > 0) {
                    return true;
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(observedActiveWorker(), 5000);

        delete shortLivedOwner;
        QVERIFY(shortLived.isNull());
        QVERIFY(destroyedFileList.isNull());
        QVERIFY(!survivor->shutdownComplete());

        QSignalSpy decodedSpy(decodeManager, &DecodeManager::imageReady);
        ImageDecodeRequest survivorRequest;
        survivorRequest.info.path = survivorImagePath;
        survivorRequest.info.lastModified =
            QFileInfo(survivorImagePath).lastModified();
        survivorRequest.info.fileSize =
            QFileInfo(survivorImagePath).size();
        survivorRequest.info.imageSize = survivorImage.size();
        survivorRequest.targetSize = QSize(48, 32);
        survivorRequest.viewerRequest = false;
        survivorRequest.checkCache = false;
        survivorRequest.expandToCacheResolution = false;
        survivorRequest.storeInPersistentCache = false;
        survivorModel->decodeImages({survivorRequest});

        const QString survivorNamespace =
            QStringLiteral("zoingallery.local.active-survivor.catalog");
        const auto survivorDecodeCompleted = [&decodedSpy,
                                               &survivorImagePath,
                                               &survivorNamespace] {
            for (const QList<QVariant> &arguments : decodedSpy) {
                const ImageDecodeRequest completed =
                    qvariant_cast<ImageDecodeRequest>(arguments.at(0));
                const QImage decoded =
                    qvariant_cast<QImage>(arguments.at(1));
                if (completed.requestNamespace == survivorNamespace &&
                    completed.info.path == survivorImagePath &&
                    decoded.size() == QSize(48, 32)) {
                    return true;
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(survivorDecodeCompleted(), 10000);

        runtime->shutdown();
        QVERIFY(survivor->shutdownComplete());
    }

    void finalizesSparseCatalogByExtendingLogicalTail() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("sparse-tail-finalization"));
        QVERIFY(session);

        QVariantList finalWindow;
        finalWindow.reserve(48);
        for (int row = 0; row < 48; ++row) {
            finalWindow.append(entry(
                QStringLiteral("winsxs-%1").arg(row), row,
                QStringLiteral("winsxs-%1.txt").arg(row)));
        }
        const QVariantList provisional = finalWindow.mid(0, 40);
        const QVariantMap provisionalOptions{
            {QStringLiteral("currentPath"),
             QStringLiteral("C:/Windows/WinSxS")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("catalogRowsDeferred"), true},
            {QStringLiteral("catalogProvisional"), true},
            {QStringLiteral("totalCount"), 43},
            {QStringLiteral("cursorIndex"), 0},
            {QStringLiteral("cursorEntryId"),
             QStringLiteral("winsxs-0")},
        };
        QVERIFY(session->applyExternalCatalog(
            provisional, 1, provisionalOptions));
        QCOMPARE(session->model()->rowCount(), 43);

        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        QCOMPARE(model->materializedRows().size(), 40);
        const int itemRole = model->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        const int sizeRole = model->roleNames().key(
            QByteArrayLiteral("fileSizeRole"), -1);
        QVERIFY(itemRole >= 0);
        QVERIFY(sizeRole >= 0);
        ImageFile *retainedItem = model->data(
            model->index(0, 0), itemRole).value<ImageFile *>();
        QVERIFY(retainedItem);

        const QVariantMap metadata{
            {QStringLiteral("entryId"), QStringLiteral("winsxs-0")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("size"), qint64(8192)},
            {QStringLiteral("mtimeNanos"),
             qint64(1'700'000'000'000'000'000LL)},
            {QStringLiteral("sizeText"), QStringLiteral("8 KB")},
        };
        QVERIFY(model->applyMetadata({metadata}));

        QSignalSpy resetSpy(model, &QAbstractItemModel::modelReset);
        QSignalSpy insertedSpy(model, &QAbstractItemModel::rowsInserted);
        QSignalSpy changedSpy(model, &QAbstractItemModel::dataChanged);
        QVariantMap finalOptions = provisionalOptions;
        finalOptions.remove(QStringLiteral("catalogProvisional"));
        finalOptions[QStringLiteral("totalCount")] = 30'000;
        QVERIFY(session->applyExternalCatalog(
            finalWindow, 2, finalOptions));

        QCOMPARE(resetSpy.size(), 0);
        QCOMPARE(insertedSpy.size(), 1);
        QCOMPARE(insertedSpy.constFirst().at(1).toInt(), 43);
        QCOMPARE(insertedSpy.constFirst().at(2).toInt(), 29'999);
        QCOMPARE(changedSpy.size(), 1);
        QCOMPARE(changedSpy.constFirst().at(0).value<QModelIndex>().row(),
                 40);
        QCOMPARE(changedSpy.constFirst().at(1).value<QModelIndex>().row(),
                 42);
        QCOMPARE(model->rowCount(), 30'000);
        QCOMPARE(model->materializedRows().size(), 48);
        QCOMPARE(model->entryIdAt(47), QStringLiteral("winsxs-47"));
        QVERIFY(model->entryIdAt(100).isEmpty());
        QCOMPARE(model->data(model->index(0, 0), itemRole)
                     .value<ImageFile *>(),
                 retainedItem);
        QCOMPARE(model->data(model->index(0, 0), sizeRole).toLongLong(),
                 qint64(8192));

        runtime->shutdown();
    }

    void preservesExternalOrderAndStableState() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("left"));
        QVERIFY(session);

        const QVariantList first{
            entry(QStringLiteral("b"), 8, QStringLiteral("b.txt"), false,
                  false, 1234567891),
            entry(QStringLiteral("a"), 3, QStringLiteral("a.txt"), false,
                  true, 1234567892),
            entry(QStringLiteral("c"), 12, QStringLiteral("c.txt"), false,
                  false, 1234567893),
        };
        QVERIFY(session->applyExternalCatalog(
            first, 10, {{QStringLiteral("currentPath"),
                         QStringLiteral("/virtual/gallery-session-test")}}));
        QCOMPARE(session->currentPath(),
                 QStringLiteral("/virtual/gallery-session-test"));
        QCOMPARE(session->entryIdAt(0), QStringLiteral("b"));
        QCOMPARE(session->entryIdAt(1), QStringLiteral("a"));
        QCOMPARE(session->sourceIndexAt(0), 8);
        QCOMPARE(session->sourceIndexAt(1), 3);

        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        ImageFile *firstImageFile = qvariant_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole));
        QVERIFY(firstImageFile);
        QSignalSpy appearanceReset(session->model(),
                                   &QAbstractItemModel::modelReset);
        const QVariantMap appearanceStyle{
            {QStringLiteral("icon"), QStringLiteral("qrc:/custom/archive.svg")},
            {QStringLiteral("normal"), QVariantMap{
                 {QStringLiteral("foreground"), QStringLiteral("#112233")}}},
        };
        QVERIFY(session->applyExternalAppearance(
            {QVariantMap{{QStringLiteral("entryId"), QStringLiteral("b")},
                         {QStringLiteral("highlightStyle"), appearanceStyle}}},
            7));
        QCOMPARE(appearanceReset.size(), 0);
        QCOMPARE(qvariant_cast<ImageFile *>(session->model()->data(
                     session->model()->index(0, 0), imageFileRole)),
                 firstImageFile);
        QCOMPARE(firstImageFile->highlightStyle(), appearanceStyle);
        QCOMPARE(session->highlightStyleAt(0), appearanceStyle);
        QVERIFY(session->highlightStyleAt(-1).isEmpty());
        QVERIFY(session->highlightStyleAt(session->model()->rowCount()).isEmpty());
        QCOMPARE(firstImageFile->iconPath(),
                 QStringLiteral("qrc:/custom/archive.svg"));

        QSignalSpy scrollChanges(
            session, &ZoinGallery::GallerySession::panelScrollOffsetChanged);
        session->setPanelScrollOffset(91.5);
        QCOMPARE(session->panelScrollOffset(), qreal(91.5));
        QCOMPARE(scrollChanges.size(), 1);

        const QHash<int, QByteArray> roles = session->model()->roleNames();
        const int versionRole = roles.key(QByteArrayLiteral("versionToken"), -1);
        QVERIFY(versionRole >= 0);
        QCOMPARE(session->model()->data(session->model()->index(0, 0),
                                        versionRole).toLongLong(),
                 qint64(1234567891));

        QVERIFY(session->applyExternalState(
            QStringLiteral("c"), 0, {QStringLiteral("a")}, 20));
        QCOMPARE(session->currentIndex(), 2);
        QCOMPARE(session->cursorEntryId(), QStringLiteral("c"));
        QCOMPARE(session->selectionRevision(), qulonglong(20));
        QVERIFY(!session->isSelectedAt(0));
        QVERIFY(session->isSelectedAt(1));
        QVERIFY(!session->isSelectedAt(2));

        // Cursor-only acknowledgements carry the unchanged selection
        // revision. They must not rescan or rewrite the entire catalog.
        const int selectedRole = roles.key(
            QByteArrayLiteral("selectedRole"), -1);
        QVERIFY(selectedRole >= 0);
        QSignalSpy cursorOnlyDataChanges(
            session->model(), &QAbstractItemModel::dataChanged);
        QVERIFY(session->applyExternalState(
            QStringLiteral("b"), 0, {}, 20));
        QCOMPARE(session->currentIndex(), 0);
        QCOMPARE(session->model()->data(session->model()->index(1, 0),
                                        selectedRole).toBool(),
                 true);
        QCOMPARE(cursorOnlyDataChanges.size(), 0);
        QVERIFY(session->applyExternalState(
            QStringLiteral("c"), 2, {QStringLiteral("a")}, 20));
        QCOMPARE(cursorOnlyDataChanges.size(), 0);

        QSignalSpy sparseSelectionChanges(
            session->model(), &QAbstractItemModel::dataChanged);
        const QVariantList delta{
            QVariantMap{{QStringLiteral("index"), 8},
                        {QStringLiteral("entryId"), QStringLiteral("b")},
                        {QStringLiteral("selected"), true}},
            QVariantMap{{QStringLiteral("index"), 3},
                        {QStringLiteral("entryId"), QStringLiteral("a")},
                        {QStringLiteral("selected"), false}},
        };
        QVERIFY(session->applyExternalStateDelta(
            QStringLiteral("c"), 2, delta, 20, 21));
        QCOMPARE(session->selectionRevision(), qulonglong(21));
        QCOMPARE(session->currentIndex(), 2);
        QVERIFY(session->isSelectedAt(0));
        QVERIFY(!session->isSelectedAt(1));
        QCOMPARE(sparseSelectionChanges.size(), 1);

        // Revision mismatch and one invalid identity both reject the complete
        // operation; the valid first row must not be changed partially.
        QVERIFY(!session->applyExternalStateDelta(
            QStringLiteral("c"), 2, delta, 20, 22));
        const QVariantList invalidDelta{
            QVariantMap{{QStringLiteral("index"), 8},
                        {QStringLiteral("entryId"), QStringLiteral("b")},
                        {QStringLiteral("selected"), false}},
            QVariantMap{{QStringLiteral("index"), 999},
                        {QStringLiteral("entryId"), QStringLiteral("c")},
                        {QStringLiteral("selected"), true}},
        };
        QVERIFY(!session->applyExternalStateDelta(
            QStringLiteral("c"), 2, invalidDelta, 21, 22));
        QCOMPARE(session->selectionRevision(), qulonglong(21));
        QVERIFY(session->isSelectedAt(0));
        QVERIFY(!session->isSelectedAt(1));

        QSignalSpy viewportCursorChanges(
            session,
            &ZoinGallery::GallerySession::panelViewportCursorEntryIdChanged);
        session->setPanelViewportCursorEntryId(session->cursorEntryId());
        QCOMPARE(session->panelViewportCursorEntryId(), QStringLiteral("c"));
        QCOMPARE(viewportCursorChanges.size(), 1);

        const QVariantList reordered{
            first.at(2), first.at(0), first.at(1),
        };
        QVERIFY(session->applyExternalCatalog(reordered, 11));
        // A catalog refresh/reorder in the same directory must not jump a
        // panel whose Loader was recreated or temporarily switched to list.
        QCOMPARE(session->panelScrollOffset(), qreal(91.5));
        QCOMPARE(session->panelViewportCursorEntryId(), QStringLiteral("c"));
        QCOMPARE(session->entryIdAt(0), QStringLiteral("c"));
        QCOMPARE(session->entryIdAt(1), QStringLiteral("b"));
        QCOMPARE(session->cursorEntryId(), QStringLiteral("c"));
        QVERIFY(!session->applyExternalCatalog(first, 9));
        QCOMPARE(session->entryIdAt(0), QStringLiteral("c"));

        QVERIFY(session->applyExternalCatalog(
            reordered, 12,
            {{QStringLiteral("currentPath"),
              QStringLiteral("/virtual/gallery-session-test/other")},
             {QStringLiteral("catalogProvisional"), true}}));
        QVERIFY(!session->catalogReady());
        QCOMPARE(session->panelScrollOffset(), qreal(0));
        QVERIFY(session->panelViewportCursorEntryId().isEmpty());
        QVERIFY(!session->panelViewportStateAvailable());

        session->setPanelScrollOffset(73);
        session->setPanelViewportCursorEntryId(QStringLiteral("c"));
        QVERIFY(session->panelViewportStateAvailable());
        QVERIFY(session->applyExternalCatalog(
            reordered, 13,
            {{QStringLiteral("currentPath"),
              QStringLiteral("/virtual/gallery-session-test/other")}}));
        QVERIFY(session->catalogReady());

        QVERIFY(session->applyExternalCatalog(
            reordered, 14,
            {{QStringLiteral("currentPath"),
              QStringLiteral("/virtual/gallery-session-test")}}));
        QCOMPARE(session->panelScrollOffset(), qreal(91.5));
        QCOMPARE(session->panelViewportCursorEntryId(), QStringLiteral("c"));
        QVERIFY(session->panelViewportStateAvailable());

        QVERIFY(session->applyExternalCatalog(
            reordered, 15,
            {{QStringLiteral("currentPath"),
              QStringLiteral("/virtual/gallery-session-test/other")}}));
        QCOMPARE(session->panelScrollOffset(), qreal(73));
        QCOMPARE(session->panelViewportCursorEntryId(), QStringLiteral("c"));
        QVERIFY(session->panelViewportStateAvailable());

        session->resetExternalSource();
        QCOMPARE(session->panelScrollOffset(), qreal(0));
        QVERIFY(session->panelViewportCursorEntryId().isEmpty());
        QCOMPARE(session->model()->rowCount(), 0);
        QCOMPARE(session->catalogRevision(), qulonglong(0));
        QCOMPARE(session->selectionRevision(), qulonglong(0));
        QVERIFY(session->applyExternalCatalog(first, 1));
        QCOMPARE(session->entryIdAt(0), QStringLiteral("b"));

        runtime->shutdown();
        QVERIFY(session->shutdownComplete());
        QVERIFY(!QCoreApplication::closingDown());
    }

    void batchesExternalAppearanceChanges() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("appearance-batch"));
        QVERIFY(session);

        constexpr int entryCount = 128;
        const QVariantMap initialStyle{
            {QStringLiteral("icon"),
             QStringLiteral("qrc:/custom/initial.svg")},
        };
        QVariantList catalog;
        catalog.reserve(entryCount);
        for (int row = 0; row < entryCount; ++row) {
            QVariantMap value = entry(
                QStringLiteral("appearance-%1").arg(row), row,
                QStringLiteral("appearance-%1.txt").arg(row));
            value.insert(QStringLiteral("highlightStyle"), initialStyle);
            catalog.append(value);
        }

        QSignalSpy resetSpy(session->model(),
                            &QAbstractItemModel::modelReset);
        QSignalSpy changedSpy(session->model(),
                              &QAbstractItemModel::dataChanged);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QCOMPARE(resetSpy.size(), 1);
        QCOMPARE(changedSpy.size(), 0);
        QCOMPARE(session->highlightStyleAt(64), initialStyle);

        const QVariantMap updatedStyle{
            {QStringLiteral("icon"),
             QStringLiteral("qrc:/custom/updated.svg")},
            {QStringLiteral("normal"), QVariantMap{
                 {QStringLiteral("foreground"),
                  QStringLiteral("#abcdef")},
             }},
        };
        QVariantList appearance;
        appearance.reserve(entryCount);
        for (int row = 0; row < entryCount; ++row) {
            appearance.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("appearance-%1").arg(row)},
                {QStringLiteral("highlightStyle"), updatedStyle},
            });
        }

        QVERIFY(session->applyExternalAppearance(appearance, 2));
        QCOMPARE(changedSpy.size(), 1);
        const QList<QVariant> arguments = changedSpy.constFirst();
        QCOMPARE(arguments.at(0).value<QModelIndex>().row(), 0);
        QCOMPARE(arguments.at(1).value<QModelIndex>().row(),
                 entryCount - 1);
        const QList<int> roles = arguments.at(2).value<QList<int>>();
        QVERIFY(roles.contains(FileListModel::ImageFileRole));

        // Replaying an equivalent semantic snapshot is a no-op for both the
        // item properties and the model observers.
        QVERIFY(session->applyExternalAppearance(appearance, 2));
        QCOMPARE(changedSpy.size(), 1);

        runtime->shutdown();
    }

    void appliesRevisionedMetadataChunksWithoutResettingCatalog() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("metadata-chunks"));
        QVERIFY(session);

        QVariantMap first{
            {QStringLiteral("entryId"), QStringLiteral("first")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("first.png")},
            {QStringLiteral("path"), QStringLiteral("/virtual/first.png")},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("isHidden"), true},
            {QStringLiteral("displayBaseName"), QStringLiteral("first")},
            {QStringLiteral("displayExtension"), QStringLiteral("png")},
        };
        QVariantMap second{
            {QStringLiteral("entryId"), QStringLiteral("second")},
            {QStringLiteral("index"), 1},
            {QStringLiteral("name"), QStringLiteral("second.txt")},
            {QStringLiteral("path"), QStringLiteral("/virtual/second.txt")},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), false},
            {QStringLiteral("displayBaseName"), QStringLiteral("second")},
            {QStringLiteral("displayExtension"), QStringLiteral("txt")},
        };
        const QVariantMap options{
            {QStringLiteral("currentPath"), QStringLiteral("/virtual")},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("metadataRevision"), qulonglong(77)},
        };
        QVERIFY(session->applyExternalCatalog({first, second}, 12, options));

        const auto roles = session->model()->roleNames();
        const int itemRole = roles.key(QByteArrayLiteral("imageFileRole"), -1);
        const int sizeRole = roles.key(QByteArrayLiteral("fileSizeRole"), -1);
        QVERIFY(itemRole >= 0);
        QVERIFY(sizeRole >= 0);
        ImageFile *firstItem = qvariant_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0), itemRole));
        QVERIFY(firstItem);
        QVERIFY(firstItem->displayFields().value(
                    QStringLiteral("isHidden")).toBool());
        QCOMPARE(session->model()->data(session->model()->index(0, 0), sizeRole)
                     .toLongLong(),
                 qint64(-1));
        QVERIFY(!firstItem->lastModified().isValid());

        QSignalSpy resetSpy(session->model(),
                            &QAbstractItemModel::modelReset);
        QSignalSpy changedSpy(session->model(),
                              &QAbstractItemModel::dataChanged);
        const QVariantMap style{
            {QStringLiteral("icon"), QStringLiteral("qrc:/custom/png.svg")},
        };
        const QVariantMap firstMetadata{
            {QStringLiteral("entryId"), QStringLiteral("first")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("size"), qint64(8192)},
            {QStringLiteral("mtimeNanos"), qint64(1'700'000'000'123'000'000LL)},
            {QStringLiteral("sizeText"), QStringLiteral("8 KB")},
            {QStringLiteral("mtimeText"), QStringLiteral("now")},
            {QStringLiteral("modeText"), QStringLiteral("rw-r--r--")},
            {QStringLiteral("highlightStyle"), style},
        };

        // Wrong catalog/revision and a malformed chunk are atomic no-ops.
        QVERIFY(!session->applyExternalMetadata(
            {firstMetadata}, 11, 77));
        QVariantMap missing = firstMetadata;
        missing.insert(QStringLiteral("entryId"), QStringLiteral("missing"));
        QVERIFY(!session->applyExternalMetadata(
            {firstMetadata, missing}, 12, 77));
        QCOMPARE(changedSpy.size(), 0);

        QVERIFY(session->applyExternalMetadata(
            {firstMetadata}, 12, 77, false));
        QCOMPARE(resetSpy.size(), 0);
        QCOMPARE(qvariant_cast<ImageFile *>(session->model()->data(
                     session->model()->index(0, 0), itemRole)),
                 firstItem);
        QCOMPARE(session->model()->data(session->model()->index(0, 0), sizeRole)
                     .toLongLong(),
                 qint64(8192));
        QCOMPARE(firstItem->displayFields().value(
                     QStringLiteral("sizeText")).toString(),
                 QStringLiteral("8 KB"));
        QVERIFY(firstItem->displayFields().value(
                    QStringLiteral("isHidden")).toBool());
        QCOMPARE(firstItem->highlightStyle(), style);
        QCOMPARE(firstItem->iconPath(), QStringLiteral("qrc:/custom/png.svg"));
        QVERIFY(firstItem->lastModified().isValid());
        QCOMPARE(changedSpy.size(), 1);
        const QList<int> metadataRoles =
            changedSpy.constFirst().at(2).value<QList<int>>();
        QVERIFY(metadataRoles.contains(FileListModel::FileSizeRole));
        QVERIFY(metadataRoles.contains(
            ZoinGallery::ExternalCatalogModel::VisualSnapshotRole));

        const QVariantMap secondMetadata{
            {QStringLiteral("entryId"), QStringLiteral("second")},
            {QStringLiteral("index"), 1},
            {QStringLiteral("size"), qint64(17)},
            {QStringLiteral("mtimeNanos"), qint64(42'000'000)},
            {QStringLiteral("sizeText"), QStringLiteral("17 B")},
        };
        QVERIFY(session->applyExternalMetadata(
            {secondMetadata}, 12, 77, true));
        QCOMPARE(resetSpy.size(), 0);
        QVERIFY(!session->applyExternalMetadata(
            {firstMetadata}, 12, 77, false));
        QVERIFY(session->applyExternalCatalog({first, second}, 12, options));
        QVERIFY(!session->applyExternalMetadata(
            {firstMetadata}, 12, 77, false));

        // Replacing the base catalog invalidates every outstanding chunk.
        QVERIFY(session->applyExternalCatalog(
            {first, second}, 13,
            {{QStringLiteral("currentPath"), QStringLiteral("/virtual")},
             {QStringLiteral("metadataDeferred"), true},
             {QStringLiteral("metadataRevision"), qulonglong(78)}}));
        QVERIFY(!session->applyExternalMetadata(
            {firstMetadata}, 12, 77));

        runtime->shutdown();
    }

    void appearanceMetadataDoesNotInvalidateImageGeometry() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession(
            QStringLiteral("appearance-metadata-roles"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QVariantList catalog;
        QVariantList updates;
        for (int row = 0; row < 4; ++row) {
            const QString id = QString::number(row);
            catalog.append(QVariantMap{{"entryId", id}, {"index", row},
                {"name", id + ".txt"}, {"path", "D:/synthetic/" + id + ".txt"},
                {"isImage", false}, {"size", 10}});
            QVariantMap update{{"entryId", id}, {"sizeText", "10 B"},
                {"highlightStyle", QVariantMap{{"icon", "qrc:/custom/text.svg"}}}};
            if (row >= 2) update.insert("size", 20);
            if (row == 3) update.insert("mtimeNanos", qint64(42'000'000));
            updates.append(update);
        }
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        QSignalSpy changed(model, &QAbstractItemModel::dataChanged);
        QVERIFY(model->applyMetadata(updates));
        QCOMPARE(changed.size(), 2);
        QCOMPARE(changed[0][0].value<QModelIndex>().row(), 0);
        QCOMPARE(changed[0][1].value<QModelIndex>().row(), 1);
        QCOMPARE(changed[0][2].value<QList<int>>(),
                 QList<int>{ZoinGallery::ExternalCatalogModel::VisualSnapshotRole});
        QCOMPARE(changed[1][0].value<QModelIndex>().row(), 2);
        QCOMPARE(changed[1][1].value<QModelIndex>().row(), 3);
        const auto replacementRoles = changed[1][2].value<QList<int>>();
        QVERIFY(replacementRoles.contains(FileListModel::ImageIdUrlRole));
        QVERIFY(replacementRoles.contains(FileListModel::ImageFullSizeRole));
        QVERIFY(replacementRoles.contains(FileListModel::IsImageRole));
        QVERIFY(replacementRoles.contains(FileListModel::FileSizeRole));
        const auto snapshot = model->data(model->index(0, 0),
            ZoinGallery::ExternalCatalogModel::VisualSnapshotRole).toMap();
        QCOMPARE(snapshot.value("displayFields").toMap().value("sizeText").toString(),
                 QStringLiteral("10 B"));
        QCOMPARE(snapshot.value("iconPath").toString(), QStringLiteral("qrc:/custom/text.svg"));
        changed.clear();
        QVERIFY(model->applyMetadata(updates));
        QCOMPARE(changed.size(), 0);
        runtime->shutdown();
    }

    void deferredMetadataRequeuesVisiblePreviewForPublishedVersion() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(
            QStringLiteral("deferred-preview.png"));
        QImage source(41, 29, QImage::Format_ARGB32_Premultiplied);
        source.fill(Qt::cyan);
        QVERIFY(source.save(path));
        const QFileInfo file(path);

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions runtimeOptions;
        runtimeOptions.maxDecodeThreads = 1;
        runtimeOptions.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, runtimeOptions);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("deferred-preview-version"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        const QVariantMap base{
            {QStringLiteral("entryId"), QStringLiteral("preview")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("path"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
        };
        const QVariantMap options{
            {QStringLiteral("currentPath"), directory.path()},
            {QStringLiteral("metadataDeferred"), true},
            {QStringLiteral("metadataRevision"), qulonglong(91)},
        };
        QVERIFY(session->applyExternalCatalog({base}, 23, options));

        // Seed the exact race exercised by the phased protocol: the first
        // painted catalog asks for image geometry while its version is still
        // provisional, then the authoritative metadata arrives.
        model->requestImageMetadata({0}, true);
        for (int attempt = 0;
             attempt < 20 && model->metadataSubmittedBatchCount() == 0;
             ++attempt) {
            QCoreApplication::processEvents();
            QTest::qWait(1);
        }
        QVERIFY(model->metadataSubmittedBatchCount() > 0);

        QSignalSpy changedSpy(model, &QAbstractItemModel::dataChanged);
        const qint64 version =
            file.lastModified().toMSecsSinceEpoch() * 1'000'000;
        const QVariantMap metadata{
            {QStringLiteral("entryId"), QStringLiteral("preview")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("size"), file.size()},
            {QStringLiteral("mtimeNanos"), version},
            {QStringLiteral("isImage"), true},
        };
        QVERIFY(session->applyExternalMetadata(
            {metadata}, 23, 91, true));

        bool invalidationRolesSeen = false;
        for (const QList<QVariant> &arguments : changedSpy) {
            const QList<int> roles = arguments.at(2).value<QList<int>>();
            if (roles.contains(FileListModel::ImageIdUrlRole)
                && roles.contains(FileListModel::ImageFullSizeRole)) {
                invalidationRolesSeen = true;
                break;
            }
        }
        QVERIFY(invalidationRolesSeen);
        QTRY_COMPARE_WITH_TIMEOUT(
            model->imageOriginalSizeAt(0), source.size(), 5000);

        runtime->shutdown();
    }

    void preservesPreviousIdentityAcrossCatalogDiffsAndViewerReloads() {
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("previous-state"));
        QVERIFY(session);

        const QVariantMap a = entry(QStringLiteral("a"), 11,
                                    QStringLiteral("a.png"), true);
        const QVariantMap b = entry(QStringLiteral("b"), 22,
                                    QStringLiteral("b.png"), true);
        const QVariantMap c = entry(QStringLiteral("c"), 33,
                                    QStringLiteral("c.png"), true);
        QVERIFY(session->applyExternalCatalog(
            {a, b, c}, 1,
            {{QStringLiteral("currentPath"), QStringLiteral("/one")}}));
        QVERIFY(session->applyExternalState(QStringLiteral("b"), 22, {}, 1));
        QCOMPARE(session->indexForEntryId(QStringLiteral("a")), 0);
        QCOMPARE(session->indexForEntryId(QStringLiteral("b")), 1);
        QCOMPARE(session->indexForEntryId(QStringLiteral("missing")), -1);

        QSignalSpy stateChanges(
            session,
            &ZoinGallery::GallerySession::viewerPreviousStateChanged);
        const QVariantMap pendingViewport{
            {QStringLiteral("targetEntryId"), QStringLiteral("a")},
            {QStringLiteral("centerRatioX"), 0.35},
            {QStringLiteral("centerRatioY"), 0.65},
            {QStringLiteral("zoomToFitRatio"), 2.0},
        };
        session->setViewerPreviousState(QStringLiteral("a"), QString(),
                                        false, pendingViewport);
        QCOMPARE(stateChanges.size(), 1);
        session->setViewerPreviousState(QStringLiteral("a"), QString(),
                                        false, pendingViewport);
        QCOMPARE(stateChanges.size(), 1);

        QVERIFY(session->applyExternalCatalog({c, b, a}, 2));
        QCOMPARE(session->viewerPreviousEntryId(), QStringLiteral("a"));
        QCOMPARE(session->indexForEntryId(QStringLiteral("a")), 2);
        QCOMPARE(session->viewerPreviousViewport(), pendingViewport);

        // An ordinary previous identity is forgotten when its file vanishes.
        QVERIFY(session->applyExternalCatalog({c, b}, 3));
        QVERIFY(session->viewerPreviousEntryId().isEmpty());
        QVERIFY(session->viewerPreviousViewport().isEmpty());

        // A lock is semantic rather than positional: keep the identity while
        // absent, discard only an impossible in-flight viewport, and revive
        // the same identity if a later snapshot brings it back.
        session->setViewerPreviousState(QStringLiteral("b"),
                                        QStringLiteral("c"), true,
                                        {{QStringLiteral("targetEntryId"),
                                          QStringLiteral("b")}});
        QVERIFY(session->applyExternalCatalog({c}, 4));
        QVERIFY(session->viewerPreviousLocked());
        QCOMPARE(session->viewerPreviousEntryId(), QStringLiteral("b"));
        QCOMPARE(session->viewerPreviousReturnEntryId(),
                 QStringLiteral("c"));
        QVERIFY(session->viewerPreviousViewport().isEmpty());
        QCOMPARE(session->indexForEntryId(QStringLiteral("b")), -1);

        session->setViewerOpen(true);
        session->setViewerOpen(false);
        QVERIFY(session->viewerPreviousLocked());
        QCOMPARE(session->viewerPreviousEntryId(), QStringLiteral("b"));
        QVERIFY(session->applyExternalCatalog({b, c}, 5));
        QCOMPARE(session->indexForEntryId(QStringLiteral("b")), 0);

        // f4's GallerySession outlives its transient Loader. Destroying and
        // recreating the actual windowless viewer must not discard a lock.
        engine.rootContext()->setContextProperty(
            QStringLiteral("previousStateSession"), session);
        QQmlComponent viewerComponent(&engine);
        viewerComponent.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryViewer {
                width: 320
                height: 240
                session: previousStateSession
                animationDuration: 1
            }
        )QML", QUrl(QStringLiteral("inline:PreviousStateViewer.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(
            viewerComponent.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(viewerComponent.isReady(),
                 qPrintable(viewerComponent.errorString()));
        {
            QScopedPointer<QObject> firstViewer(viewerComponent.create());
            QVERIFY2(firstViewer, qPrintable(viewerComponent.errorString()));
        }
        QVERIFY(session->viewerPreviousLocked());
        QCOMPARE(session->viewerPreviousEntryId(), QStringLiteral("b"));
        {
            QScopedPointer<QObject> recreatedViewer(viewerComponent.create());
            QVERIFY2(recreatedViewer,
                     qPrintable(viewerComponent.errorString()));
            QCOMPARE(session->viewerPreviousEntryId(), QStringLiteral("b"));
        }

        session->setViewerPreviousState(QStringLiteral("c"), QString(),
                                        false, QVariantMap());
        session->setViewerOpen(true);
        session->setViewerOpen(false);
        QVERIFY(session->viewerPreviousEntryId().isEmpty());
        QVERIFY(!session->viewerPreviousLocked());

        session->setViewerPreviousState(QStringLiteral("b"),
                                        QStringLiteral("c"), true,
                                        QVariantMap());
        QVERIFY(session->applyExternalCatalog(
            {b, c}, 6,
            {{QStringLiteral("currentPath"), QStringLiteral("/two")}}));
        QVERIFY(session->viewerPreviousEntryId().isEmpty());
        QVERIFY(!session->viewerPreviousLocked());

        runtime->shutdown();
    }

    void equivalentCatalogRevisionAdvancesWithoutModelReset() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("equivalent-catalog"));
        QVERIFY(session);

        const QVariantList catalog{
            entry(QStringLiteral("first"), 4, QStringLiteral("first.png"),
                  true, false, 1234567891),
            entry(QStringLiteral("second"), 9, QStringLiteral("second.txt"),
                  false, false, 1234567892),
        };
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        QAbstractItemModel *model = session->model();
        QVERIFY(model);
        const int imageFileRole = model->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        QObject *firstItem = model->data(model->index(0, 0), imageFileRole)
                                 .value<QObject *>();
        QObject *secondItem = model->data(model->index(1, 0), imageFileRole)
                                  .value<QObject *>();
        QVERIFY(firstItem);
        QVERIFY(secondItem);

        QSignalSpy resetSpy(model, &QAbstractItemModel::modelReset);
        QSignalSpy revisionSpy(
            session, &ZoinGallery::GallerySession::catalogRevisionChanged);

        QVariantList equivalent = catalog;
        QVariantMap first = equivalent.at(0).toMap();
        // f4 can advance its authoritative revision for semantic fields that
        // are intentionally absent from Gallery's effective catalog.
        first.insert(QStringLiteral("isCached"), true);
        equivalent[0] = first;
        QVERIFY(session->applyExternalCatalog(equivalent, 2));

        QCOMPARE(session->catalogRevision(), qulonglong(2));
        QCOMPARE(revisionSpy.size(), 1);
        QCOMPARE(resetSpy.size(), 0);
        QCOMPARE(model->data(model->index(0, 0), imageFileRole)
                     .value<QObject *>(),
                 firstItem);
        QCOMPARE(model->data(model->index(1, 0), imageFileRole)
                     .value<QObject *>(),
                 secondItem);

        runtime->shutdown();
    }

    void batchesMetadataOnceAcrossEquivalentRevision() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        QVariantList catalog;
        constexpr int imageCount = 5;
        for (int row = 0; row < imageCount; ++row) {
            const QString name = QStringLiteral("metadata-%1.png").arg(row);
            const QString path = directory.filePath(name);
            QImage image(32 + row, 24 + row,
                         QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor::fromHsv(row * 47, 180, 230));
            QVERIFY2(image.save(path), qPrintable(path));
            const QFileInfo file(path);
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("metadata-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"), name},
                {QStringLiteral("localPath"), path},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("mtimeNs"),
                 file.lastModified().toMSecsSinceEpoch() * 1'000'000 + row},
                {QStringLiteral("size"), file.size()},
            });
        }

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("metadata-batch"));
        QVERIFY(session);
        auto *externalModel =
            qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(externalModel);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);

        int metadataReadyCount = 0;
        connect(decodeManager, &DecodeManager::imageInfoReady, this,
                [&](const ImageInfo &info) {
                    if (info.requestNamespace == session->sessionId()) {
                        ++metadataReadyCount;
                    }
                });

        int fullSizeChangeCount = 0;
        int flushChangeCount = 0;
        connect(session->model(), &QAbstractItemModel::dataChanged, this,
                [&](const QModelIndex &topLeft, const QModelIndex &bottomRight,
                    const QList<int> &roles) {
                    if (roles.contains(FileListModel::ImageFullSizeRole)) {
                        fullSizeChangeCount +=
                            bottomRight.row() - topLeft.row() + 1;
                    }
                    if (roles.contains(FileListModel::TimeToFlushRole)) {
                        ++flushChangeCount;
                    }
                });
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        session->ensurePreviews();
        QCoreApplication::processEvents();
        QCOMPARE(metadataReadyCount, 0);
        externalModel->requestImageMetadata({}, false, true);
        QSignalSpy resetSpy(session->model(), &QAbstractItemModel::modelReset);

        QVariantList equivalent = catalog;
        QVariantMap last = equivalent.constLast().toMap();
        last.insert(QStringLiteral("isCached"), true);
        equivalent.last() = last;
        QVERIFY(session->applyExternalCatalog(equivalent, 2));
        QCOMPARE(resetSpy.size(), 0);

        QTRY_COMPARE_WITH_TIMEOUT(metadataReadyCount, imageCount, 10000);
        QCOMPARE(fullSizeChangeCount, imageCount);
        QCOMPARE(flushChangeCount, 1);
        for (int row = 0; row < imageCount; ++row) {
            QVERIFY(externalModel->imageOriginalSizeAt(row).isValid());
        }

        runtime->shutdown();
    }

    void catalogMetadataUsesDenseRowsForNoncontiguousSourceIndexes() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVariantList catalog;
        const QList<int> sourceIndexes{17, 38, 91};
        for (int row = 0; row < sourceIndexes.size(); ++row) {
            const QString name = QString("dense-metadata-%1.png").arg(row);
            const QString path = directory.filePath(name);
            QImage image(32 + row, 24 + row, QImage::Format_RGB32);
            image.fill(Qt::red);
            QVERIFY(image.save(path));
            auto value = entry(name, sourceIndexes[row], name, true);
            value["localPath"] = path;
            value["size"] = QFileInfo(path).size();
            catalog.append(value);
        }
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("dense-metadata-indexes");
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        model->requestImageMetadata({0}, true);
        model->requestImageMetadata({}, false, true);
        for (int row = 0; row < sourceIndexes.size(); ++row)
            QTRY_COMPARE_WITH_TIMEOUT(model->imageOriginalSizeAt(row), QSize(32 + row, 24 + row), 3000);
        runtime->shutdown();
    }

    void coalescesVisibleAndCatalogMetadataIntoOneSubmission() {
        constexpr int imageCount = 128;
        constexpr int visibleCount = 16;
        QVariantList catalog;
        catalog.reserve(imageCount);
        for (int row = 0; row < imageCount; ++row) {
            catalog.append(entry(
                QStringLiteral("coalesced-metadata-%1").arg(row), row,
                QStringLiteral("coalesced-%1.png").arg(row), true, false,
                1'700'000'000'000'000'000LL + row));
        }

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 4;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("coalesced-metadata-submission"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        QList<int> visibleRows;
        visibleRows.reserve(visibleCount);
        for (int row = 0; row < visibleCount; ++row) {
            visibleRows.append(row);
        }
        model->requestImageMetadata(visibleRows, true, false);
        model->requestImageMetadata({}, false, true);

        QTRY_COMPARE_WITH_TIMEOUT(
            model->metadataSubmittedBatchCount(), quint64(1), 1000);
        QCOMPARE(model->metadataPeakPendingRequestCount(),
                 qsizetype(imageCount));
        QVERIFY(model->metadataPeakPendingRequestCount() <=
                model->metadataRequestLimit());

        runtime->shutdown();
    }

    void thumbnailPublicationKeepsUnchangedIconBindings() {
        GalleryEntryVisual visual;
        QVariantMap snapshot{
            {QStringLiteral("entryId"), QStringLiteral("photo")},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("iconKey"), QStringLiteral("file-image")},
            {QStringLiteral("iconPath"), QStringLiteral("qrc:/icons/image.svg")},
        };
        visual.applySnapshot(snapshot);
        VisualBindingReadCounter counter;
        QQmlEngine engine;
        engine.rootContext()->setContextProperty("observedVisual", &visual);
        engine.rootContext()->setContextProperty("bindingCounter", &counter);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQml
            QtObject {
                readonly property string icon: bindingCounter.observeIconKey(observedVisual.iconKey)
                readonly property string path: bindingCounter.observeIconPath(observedVisual.iconPath)
                readonly property string imageSource: bindingCounter.observeImageSource(observedVisual.imageIdUrl)
            }
        )QML", QUrl());
        QScopedPointer<QObject> bound(component.create());
        QVERIFY2(bound, qPrintable(component.errorString()));
        QCOMPARE(bound->property("icon").toString(), QStringLiteral("file-image"));
        QCOMPARE(bound->property("path").toString(), QStringLiteral("qrc:/icons/image.svg"));
        const int iconKeyReads = counter.iconKeyReads;
        const int iconPathReads = counter.iconPathReads;
        const int imageSourceReads = counter.imageSourceReads;
        QSignalSpy mediaChanged(&visual, &GalleryEntryVisual::mediaChanged);

        snapshot.insert(QStringLiteral("imageIdUrl"), QStringLiteral("image://thumbnail/photo"));
        snapshot.insert(QStringLiteral("imageDimensionsKnown"), true);
        QVERIFY(visual.applySnapshot(snapshot) & GalleryEntryVisual::MediaChange);
        QCOMPARE(bound->property("imageSource").toString(), QStringLiteral("image://thumbnail/photo"));
        QVERIFY(counter.imageSourceReads > imageSourceReads);
        QCOMPARE(mediaChanged.count(), 1);
        QCOMPARE(counter.iconKeyReads, iconKeyReads);
        QCOMPARE(counter.iconPathReads, iconPathReads);

        snapshot.insert(QStringLiteral("iconKey"), QStringLiteral("file-video"));
        QVERIFY(visual.applySnapshot(snapshot) & GalleryEntryVisual::MediaChange);
        QCOMPARE(bound->property("icon").toString(), QStringLiteral("file-video"));
        QVERIFY(counter.iconKeyReads > iconKeyReads);
        snapshot.insert(QStringLiteral("iconPath"), QStringLiteral("qrc:/icons/video.svg"));
        visual.applySnapshot(snapshot);
        QCOMPARE(bound->property("path").toString(), QStringLiteral("qrc:/icons/video.svg"));

        const int stableKeyReads = counter.iconKeyReads;
        const int stablePathReads = counter.iconPathReads;
        QCOMPARE(visual.applySnapshot(snapshot), quint8(0));
        QCOMPARE(counter.iconKeyReads, stableKeyReads);
        QCOMPARE(counter.iconPathReads, stablePathReads);
        visual.applySnapshot({});
        QVERIFY(bound->property("icon").toString().isEmpty());
        QVERIFY(bound->property("path").toString().isEmpty());
    }

    void catalogRowVisualUpdatesDoNotRewrap_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QVariant>("value");
        QTest::newRow("selection") << QString("selected") << QVariant(true);
        QTest::newRow("caption-metadata") << QString("sizeText") << QVariant("updated size");
        QTest::newRow("hidden") << QString("isHidden") << QVariant(true);
    }

    void catalogRowVisualUpdatesDoNotRewrap() {
        QFETCH(QString, field);
        QFETCH(QVariant, value);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("row-visual-update");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QVariantMap row{{"entryId", "ordinary"}, {"index", 0},
                        {"name", "ordinary.bin"}, {"isImage", false}, {"size", 12}};
        QVERIFY(model->applyCatalog({row}));
        MasonryLayout layout;
        QQmlEngine::setContextForObject(&layout, engine.rootContext());
        layout.setSize(QSizeF(600, 400));
        layout.setModel(model);
        layout.componentComplete();
        const quint64 revision = layout.layoutRevision();
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        QSignalSpy rewraps(&layout, &MasonryLayout::rewrapFinished);
        row[field] = value;
        QVERIFY(model->applyCatalogRows({row}));
        QCOMPARE(changes.size(), 1);
        const auto roles = changes.first().at(2).value<QList<int>>();
        QVERIFY2(!roles.isEmpty(), "Visual-only publication incorrectly invalidates every role");
        QVERIFY(roles.contains(ZoinGallery::ExternalCatalogModel::VisualSnapshotRole));
        QVERIFY(roles.contains(FileListModel::ImageFileRole));
        QVERIFY(!roles.contains(FileListModel::IsImageRole));
        QVERIFY(!roles.contains(FileListModel::FolderRole));
        QVERIFY(!roles.contains(FileListModel::ImageFullSizeRole));
        QVERIFY(!roles.contains(ZoinGallery::ExternalCatalogModel::EntryNameRole));
        QCOMPARE(rewraps.size(), 0);
        QCOMPARE(layout.layoutRevision(), revision);
        const auto snapshot = model->data(model->index(0),
            ZoinGallery::ExternalCatalogModel::VisualSnapshotRole).toMap();
        if (field == "selected") QCOMPARE(snapshot.value("isSelected"), value);
        else QCOMPARE(snapshot.value("displayFields").toMap().value(field), value);
        runtime->shutdown();
    }

    void catalogRowSemanticUpdatesStillPublishGeometryRoles() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession("row-semantic-update");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QVariantMap row{{"entryId", "ordinary"}, {"index", 0},
                        {"name", "ordinary.bin"}, {"isImage", false}};
        QVERIFY(model->applyCatalog({row}));
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        row["isDir"] = true;
        row["name"] = "new folder";
        QVERIFY(model->applyCatalogRows({row}));
        QCOMPARE(changes.size(), 1);
        const auto roles = changes.first().at(2).value<QList<int>>();
        QVERIFY(roles.contains(FileListModel::FolderRole));
        QVERIFY(roles.contains(ZoinGallery::ExternalCatalogModel::EntryNameRole));
        QVERIFY(model->isDirectoryAt(0));
        QCOMPARE(model->entryNameAt(0), QString("new folder"));
        runtime->shutdown();
    }

    void catalogRowReplacementRetainsOldFacadeThroughNotification() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession("row-facade-replacement");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QVariantMap row{{"entryId", "ordinary"}, {"index", 0},
                        {"name", "ordinary.bin"}, {"isImage", false}};
        QVERIFY(model->applyCatalog({row}));
        QPointer<ImageFile> previous = model->data(model->index(0),
            FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(previous);
        bool observedReplacement = false;
        connect(model, &QAbstractItemModel::dataChanged, model,
            [&](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                QVERIFY(previous);
                QVERIFY(roles.contains(FileListModel::ImageFileRole));
                auto *current = model->data(model->index(0),
                    FileListModel::ImageFileRole).value<ImageFile *>();
                QVERIFY(current);
                QVERIFY(current != previous);
                observedReplacement = true;
            });
        row["selected"] = true;
        QVERIFY(model->applyCatalogRows({row}));
        QVERIFY(observedReplacement);
        QTRY_VERIFY(previous.isNull());
        runtime->shutdown();
    }

    void identicalCatalogRowsPreserveFacadeAndDerivedState() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession("identical-row-replay");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        const QVariantMap row{{"entryId", "ordinary"}, {"index", 0},
            {"name", "ordinary.bin"}, {"isImage", false}, {"resourceId", "resource"},
            {"sourceKey", "source"}, {"contentVersion", "v1"}, {"versionStrength", "strong"}};
        QVERIFY(model->applyCatalog({row}));
        QPointer<ImageFile> facade = model->data(model->index(0),
            FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(facade);
        ImageInfo derived = facade->info();
        derived.typedFileFields = {{"decoded-field", "retained"}};
        facade->setInfo(derived);
        facade->setFullSize(QSize(64, 32));
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        for (int replay = 0; replay < 8; ++replay) {
            QVERIFY(model->applyCatalogRows({row}));
            QCOMPARE(model->data(model->index(0), FileListModel::ImageFileRole)
                         .value<ImageFile *>(), facade.data());
            QCOMPARE(changes.size(), 0);
        }
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(facade);
        QCOMPARE(facade->fullSize(), QSize(64, 32));
        QCOMPARE(facade->info().typedFileFields, derived.typedFileFields);
        QVariantMap transportOnly = row;
        transportOnly["unused-transport-field"] = 7;
        QVERIFY(model->applyCatalogRows({transportOnly}));
        QCOMPARE(changes.size(), 0);
        runtime->shutdown();
    }

    void changedCatalogRowInputsAreNotSuppressed_data() {
        QTest::addColumn<QString>("field");
        QTest::addColumn<QVariant>("value");
        const QList<QPair<QString, QVariant>> changes{
            {"name", "renamed.bin"}, {"localPath", "/another/path.bin"},
            {"isDir", true}, {"isImage", true}, {"selected", true},
            {"mtimeNs", qint64(123)}, {"size", qint64(99)},
            {"resourceId", "new-resource"}, {"sourceKey", "new-source"},
            {"contentVersion", "v2"}, {"versionStrength", "weak"},
            {"storageClass", "remote"}, {"accessProfile", "new-lease"},
            {"mimeType", "text/plain"}, {"generation", quint64(2)},
            {"thumbnailKind", "video"},
            {"displayFields", QVariantMap{{"extra", "changed"}}},
            {"highlightStyle", QVariantMap{{"label", "changed"}}},
            {"directorySource", QVariantMap{{"resourceId", "directory-resource"},
                {"sourceKey", "directory-source"}, {"version", "v2"}}},
        };
        for (const auto &change : changes)
            QTest::newRow(qPrintable(change.first)) << change.first << change.second;
    }

    void changedCatalogRowInputsAreNotSuppressed() {
        QFETCH(QString, field);
        QFETCH(QVariant, value);
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession("changed-row-input");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVariantMap row{{"entryId", "ordinary"}, {"index", 0},
            {"name", "ordinary.bin"}, {"isImage", false}, {"size", qint64(42)},
            {"resourceId", "resource"}, {"sourceKey", "source"},
            {"contentVersion", "v1"}, {"versionStrength", "strong"}};
        QVERIFY(model->applyCatalog({row}));
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        row[field] = value;
        QVERIFY(model->applyCatalogRows({row}));
        QCOMPARE(changes.size(), 1);
        runtime->shutdown();
    }

    void noOpCatalogRowsStillValidateWholeBatch() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *session = runtime->createExternalSession("validated-noop-row");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVariantMap first{{"entryId", "first"}, {"index", 0}, {"name", "first.bin"}};
        QVariantMap second{{"entryId", "second"}, {"index", 1}, {"name", "second.bin"}};
        QVERIFY(model->applyCatalog({first, second}));
        QPointer<ImageFile> facade = model->data(model->index(0),
            FileListModel::ImageFileRole).value<ImageFile *>();
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        QVERIFY(!model->applyCatalogRows({first, first}));
        QVariantMap invalid = second;
        invalid["entryId"] = "wrong-identity";
        QVERIFY(!model->applyCatalogRows({first, invalid}));
        QCOMPARE(changes.size(), 0);
        QCOMPARE(model->data(model->index(0), FileListModel::ImageFileRole)
                     .value<ImageFile *>(), facade.data());
        second["selected"] = true;
        QVERIFY(model->applyCatalogRows({first, second}));
        QCOMPARE(changes.size(), 1);
        QCOMPARE(changes.first().at(0).value<QModelIndex>().row(), 1);
        QCOMPARE(changes.first().at(1).value<QModelIndex>().row(), 1);
        QCOMPARE(model->data(model->index(0), FileListModel::ImageFileRole)
                     .value<ImageFile *>(), facade.data());
        runtime->shutdown();
    }

    void identicalRowReplayCanPublishNewCachedDimensions() {
        QQmlEngine engine;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine);
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(decoder);
        decoder->setImageCacheMode(CacheUsageMode::On);
        auto *session = runtime->createExternalSession("late-row-cache");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        const QString key = "late-row-cache-" + QUuid::createUuid().toString();
        const QVariantMap row{{"entryId", key}, {"index", 0}, {"name", "late.png"},
            {"isImage", true}, {"resourceId", key}, {"sourceKey", key},
            {"contentVersion", "v1"}, {"versionStrength", "strong"},
            {"size", qint64(42)}, {"sizeKnown", true}};
        QVERIFY(model->applyCatalog({row}));
        QVERIFY(model->imageOriginalSizeAt(0).isEmpty());
        auto *facade = model->data(model->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(facade);
        auto info = facade->info();
        info.imageSize = QSize(96, 72);
        PersistentDerivedImageCache::storeMetadata(info);
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        QVERIFY(model->applyCatalogRows({row}));
        QCOMPARE(model->imageOriginalSizeAt(0), QSize(96, 72));
        QCOMPARE(changes.size(), 1);
        changes.clear();
        info.orientation = ExifOrientation::Rotate180;
        PersistentDerivedImageCache::storeMetadata(info);
        QVERIFY(model->applyCatalogRows({row}));
        QCOMPARE(changes.size(), 1);
        facade = model->data(model->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
        QCOMPARE(facade->info().orientation, ExifOrientation::Rotate180);
        changes.clear();
        info.typedFileFields = {{"cached-field", "new value"}};
        info.fileFieldsRead = true;
        PersistentDerivedImageCache::storeMetadata(info);
        QVERIFY(model->applyCatalogRows({row}));
        QCOMPARE(changes.size(), 1);
        const auto snapshot = model->data(model->index(0),
            ZoinGallery::ExternalCatalogModel::VisualSnapshotRole).toMap();
        QCOMPARE(snapshot.value("displayFields").toMap().value("cached-field").toString(), QString("new value"));
        runtime->shutdown();
    }

    void videoRowReplayKeepsDecodedDimensionsWithoutCache() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("replayed-video");
        auto video = entry("video", 0, "portrait.mp4");
        video["thumbnailKind"] = "video";
        video["contentVersion"] = "v1";
        video["versionStrength"] = "strong";
        video["sourceKey"] = "replayed-video-source";
        QVERIFY(session->applyExternalCatalog({video}, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        auto *facade = model->data(model->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
        auto *decoder = runtime->findChild<DecodeManager *>();
        QVERIFY(facade && decoder);
        decoder->setImageCacheMode(CacheUsageMode::Off);
        ImageDecodeRequest request{.info = facade->info(), .targetSize = QSize(90, 160),
            .requestNamespace = session->sessionId()};
        request.info.imageSize = QSize(1080, 1920);
        request.thumbnailTransformKey = "video-contact-sheet-2x2-display-v6";
        QImage sheet(QSize(90, 160), QImage::Format_ARGB32_Premultiplied);
        sheet.fill(Qt::red);
        decoder->imageReady(request, sheet, {});
        QCOMPARE(model->imageOriginalSizeAt(0), QSize(1080, 1920));
        QSignalSpy changes(model, &QAbstractItemModel::dataChanged);
        QVERIFY(model->applyCatalogRows({video}));
        QCOMPARE(model->imageOriginalSizeAt(0), QSize(1080, 1920));
        QCOMPARE(changes.size(), 0);
        QCOMPARE(model->data(model->index(0), FileListModel::ImageFileRole).value<ImageFile *>(), facade);
        runtime->shutdown();
    }

    void cachedDimensionsExistBeforeCatalogPublication() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *decoder = runtime->findChild<DecodeManager *>();
        decoder->setImageCacheMode(CacheUsageMode::On);
        auto *session = runtime->createExternalSession("warm-dimensions");
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVariantList catalog;
        for (int row = 0; row < 355; ++row) {
            const auto key = QStringLiteral("warm-dimension-%1").arg(row);
            ImageInfo info;
            info.source = {.resourceId = key, .sourceKey = key, .contentVersion = "v1",
                .versionStrength = "strong", .displayName = "image.jpg", .size = 4096 + row};
            info.sourceVersionToken = "v1";
            info.imageSize = QSize(900 + row, 600 + row);
            PersistentDerivedImageCache::storeMetadata(info);
            catalog.append(QVariantMap{{"entryId", key}, {"index", row}, {"name", "image.jpg"},
                {"isImage", true}, {"resourceId", key}, {"sourceKey", key}, {"contentVersion", "v1"},
                {"versionStrength", "strong"}, {"size", 4096 + row}, {"sizeKnown", true}});
        }
        // Exercise deferred display metadata and sparse page installation as F4 does.
        QVariantMap context{{"metadataDeferred", true}, {"catalogRowsDeferred", true}, {"totalCount", 355}};
        for (int cycle = 0; cycle < 3; ++cycle) {
            QVERIFY(session->applyExternalCatalog(catalog.mid(0, 64), cycle * 2 + 1, context));
            for (int row = 0; row < 64; ++row)
                QCOMPARE(model->imageOriginalSizeAt(row), QSize(900 + row, 600 + row));
            for (int offset = 64; offset < 355; offset += 64)
                QVERIFY(model->applyCatalogRows(catalog.mid(offset, 64), true));
            for (int row = 0; row < 355; ++row)
                QCOMPARE(model->imageOriginalSizeAt(row), QSize(900 + row, 600 + row));
            auto *image = model->data(model->index(0), FileListModel::ImageFileRole).value<ImageFile *>();
            QSignalSpy resized(image, &ImageFile::fullSizeChanged);
            QVERIFY(model->applyMetadata({QVariantMap{{"entryId", "warm-dimension-0"}, {"index", 0},
                {"localPath", "/newly-resolved/image.jpg"}, {"mtimeNs", qint64(123456789)},
                {"size", 4096}, {"sizeText", "4 KB"}}}));
            QCOMPARE(resized.size(), 0);
            QCOMPARE(model->imageOriginalSizeAt(0), QSize(900, 600));
            QCOMPARE(model->metadataSubmittedBatchCount(), quint64(0));
            QVERIFY(session->applyExternalCatalog({}, cycle * 2 + 2));
        }
        runtime->shutdown();
    }

    void appliesCachedMetadataBatchWithOneModelRange() {
        constexpr int imageCount = 128;
        QVariantList catalog;
        catalog.reserve(imageCount);
        for (int row = 0; row < imageCount; ++row) {
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("cached-metadata-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"),
                 QStringLiteral("cached-%1.png").arg(row)},
                {QStringLiteral("localPath"),
                 QStringLiteral("/virtual/cache/cached-%1.png").arg(row)},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("mtimeNs"), qint64(1'700'000'000'000'000'000LL + row)},
                {QStringLiteral("size"), qint64(4096 + row)},
            });
        }

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(
                QStringLiteral("cached-metadata-range"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);

        QList<ImageInfo> infos;
        infos.reserve(imageCount);
        for (int row = 0; row < imageCount; ++row) {
            ImageFile *image = session->model()
                ->data(session->model()->index(row, 0),
                       FileListModel::ImageFileRole)
                .value<ImageFile *>();
            QVERIFY(image);
            ImageInfo info = image->info();
            info.imageSize = QSize(900 + row, 700 + row);
            info.isCached = true;
            info.isLast = row == imageCount - 1;
            info.requestNamespace = session->sessionId();
            infos.append(std::move(info));
        }

        int fullSizeSignals = 0;
        int firstChanged = -1;
        int lastChanged = -1;
        bool flushed = false;
        bool cachedBatch = false;
        connect(session->model(), &QAbstractItemModel::dataChanged, this,
                [&](const QModelIndex &topLeft,
                    const QModelIndex &bottomRight,
                    const QList<int> &roles) {
                    if (!roles.contains(FileListModel::ImageFullSizeRole)) {
                        return;
                    }
                    ++fullSizeSignals;
                    firstChanged = topLeft.row();
                    lastChanged = bottomRight.row();
                    flushed = roles.contains(FileListModel::TimeToFlushRole);
                    cachedBatch = roles.contains(
                        FileListModel::CachedMetadataBatchRole);
                });

        decodeManager->imagesInfoReady(infos);

        QCOMPARE(fullSizeSignals, 1);
        QCOMPARE(firstChanged, 0);
        QCOMPARE(lastChanged, imageCount - 1);
        QVERIFY(flushed);
        QVERIFY(cachedBatch);
        for (int row = 0; row < imageCount; ++row) {
            QCOMPARE(session->imageOriginalSizeAt(row),
                     QSize(900 + row, 700 + row));
        }

        runtime->shutdown();
    }

    void externalThumbnailUsesExactTargetAndDeduplicates_data() {
        QTest::addColumn<QSize>("sourceSize");
        QTest::addColumn<QSize>("targetSize");
        QTest::addColumn<QSize>("expectedPixelSize");
        QTest::newRow("landscape-width-limited")
            << QSize(1600, 900) << QSize(123, 77) << QSize(123, 69);
        QTest::newRow("landscape-height-limited")
            << QSize(1600, 900) << QSize(123, 40) << QSize(71, 40);
        QTest::newRow("portrait-height-limited")
            << QSize(900, 1600) << QSize(123, 77) << QSize(43, 77);
    }

    void externalThumbnailUsesExactTargetAndDeduplicates() {
        QFETCH(QSize, sourceSize);
        QFETCH(QSize, targetSize);
        QFETCH(QSize, expectedPixelSize);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("large.png"));
        QImage source(sourceSize, QImage::Format_ARGB32_Premultiplied);
        source.fill(QColor(32, 96, 160));
        QVERIFY(source.save(path));
        const QFileInfo file(path);

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("exact-thumbnail"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("large")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), QStringLiteral("large.png")},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("mtimeNs"),
             file.lastModified().toMSecsSinceEpoch() * 1'000'000},
            {QStringLiteral("size"), file.size()},
        }}, 1));

        session->ensurePreviews();
        model->requestImageMetadata({0}, true);
        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);
        QTRY_VERIFY_WITH_TIMEOUT(imageFile->fullSize().isValid(), 5000);

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        int readyCount = 0;
        ImageDecodeRequest deliveredRequest;
        QImage deliveredImage;
        connect(decodeManager, &DecodeManager::imageReady, this,
                [&](const ImageDecodeRequest &request, const QImage &image,
                    const DecodedImageInfo &) {
                    if (request.requestNamespace == session->sessionId() &&
                        !request.viewerRequest) {
                        ++readyCount;
                        deliveredRequest = request;
                        deliveredImage = image;
                    }
                });

        const ImageDecodeRequest request{
            .info = imageFile->info(),
            .targetSize = targetSize,
        };
        model->decodeImages({request, request});
        QTRY_COMPARE_WITH_TIMEOUT(readyCount, 1, 5000);
        QCOMPARE(deliveredRequest.targetSize, targetSize);
        QVERIFY(deliveredRequest.checkCache);
        QVERIFY(!deliveredRequest.expandToCacheResolution);
        QVERIFY(deliveredRequest.storeInPersistentCache);
        // Target metadata describes the physical tile envelope, not stretched
        // pixels. The decoder preserves the source aspect ratio within it.
        QCOMPARE(deliveredImage.size(), expectedPixelSize);
        QCOMPARE(sourceSize.scaled(targetSize, Qt::KeepAspectRatio), expectedPixelSize);


        // The published frame already covers the same physical tile, so an
        // identical later layout pass must not enqueue another decode.
        model->decodeImages({request});
        QTest::qWait(100);
        QCOMPARE(readyCount, 1);

        // Reuse must not accept undersized pixels for a larger physical tile.
        ImageDecodeRequest largerRequest = request;
        largerRequest.targetSize = targetSize * 2;
        model->decodeImages({largerRequest});
        QTRY_COMPARE_WITH_TIMEOUT(readyCount, 2, 5000);
        QCOMPARE(deliveredRequest.targetSize, largerRequest.targetSize);
        QCOMPARE(deliveredImage.size(),
                 sourceSize.scaled(largerRequest.targetSize, Qt::KeepAspectRatio));

        runtime->shutdown();
    }

    void externalHeicPublishesAspectPreservingDecodeForExactRequest() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("portrait.heic"));
        QFile fixture(path);
        QVERIFY(fixture.open(QIODevice::WriteOnly));
        const QByteArray fixtureBytes =
            ZoinGalleryTest::portraitHeicFixture();
        QCOMPARE(fixtureBytes.size(), 589);
        QCOMPARE(fixture.write(fixtureBytes), fixtureBytes.size());
        fixture.close();

        const QFileInfo file(path);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("portable-heic"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        // Positive Go int64 fields arrive through MessagePack as qulonglong.
        const qulonglong version = static_cast<qulonglong>(
            file.lastModified().toMSecsSinceEpoch()) * 1'000'000ULL;
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("portable-heic")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("selected"), false},
            {QStringLiteral("mtimeNs"), QVariant::fromValue(version)},
            {QStringLiteral("size"), QVariant::fromValue<qulonglong>(
                 static_cast<qulonglong>(file.size()))},
        }}, 1));
        QVERIFY(session->isImageAt(0));

        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy failedSpy(decodeManager, &DecodeManager::imageReadFailed);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);

        model->requestImageMetadata({0}, true);
        QTRY_COMPARE_WITH_TIMEOUT(imageFile->fullSize(), QSize(48, 64), 5000);

        // Deliberately use a bounding box rather than the source aspect.
        // HeicDecoder correctly returns 24x32. The exact request owner still
        // has to publish that valid result even though the shared cache must
        // not advertise it as covering a full 32x32 tier for other callers.
        const ImageDecodeRequest request{
            .info = imageFile->info(),
            .targetSize = QSize(32, 32),
            .highPriority = true,
        };
        model->decodeImages({request});
        QTRY_VERIFY_WITH_TIMEOUT(readySpy.size() + failedSpy.size() > 0,
                                 5000);
        QCOMPARE(failedSpy.size(), 0);
        QCOMPARE(readySpy.size(), 1);
        const QImage decoded = readySpy.constFirst().at(1).value<QImage>();
        QCOMPARE(decoded.size(), QSize(24, 32));
        QTRY_VERIFY_WITH_TIMEOUT(!imageFile->imageIdUrl().isEmpty(), 5000);

        runtime->shutdown();
    }

    void rawBitmapThumbnailSamples() {
        const unsigned char rgb[] = {255, 0, 0, 0, 255, 0, 0, 0, 255};
        const QImage image = rawBitmapPreview(rgb, sizeof(rgb), 3, 1, 3, 8);
        QCOMPARE(image.size(), QSize(3, 1));
        QCOMPARE(image.pixelColor(0, 0), QColor(Qt::red));
        QCOMPARE(image.pixelColor(1, 0), QColor(Qt::green));
        QCOMPARE(image.pixelColor(2, 0), QColor(Qt::blue));
        const quint16 gray[] = {0, 65535};
        const auto grayscale = rawBitmapPreview(reinterpret_cast<const unsigned char *>(gray), sizeof(gray), 2, 1, 1, 16);
        QCOMPARE(grayscale.pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(grayscale.pixelColor(1, 0), QColor(Qt::white));
        QVERIFY(rawBitmapPreview(rgb, 2, 3, 1, 3, 8).isNull());
    }

    void rawEmbeddedPreviewFromRuntimeFixture() {
        const QString path = qEnvironmentVariable("F4_TEST_RAW_PREVIEW");
        if (path.isEmpty()) QSKIP("Set F4_TEST_RAW_PREVIEW to exercise a real RAW preview");
        ImageInfo info{.path = path};
        QVERIFY(ThumbnailLoader::readMetadata(info));
        ImageData data(ImageDecodeRequest{.info = info, .targetSize = QSize(100, 100), .checkCache = true,
            .expandToCacheResolution = false, .storeInPersistentCache = false});
        QVERIFY(ThumbnailLoader::readImage(data));
        DecodedImageInfo decoded;
        QVERIFY(!ThumbnailLoader::decode(data, decoded).isNull());
    }

    void rawViewerDevelopsBayerDngWithoutPreview() {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("sensor.dng"));
        writeBayerDng(path);

        ImageInfo info{.path = path};
        QVERIFY(ThumbnailLoader::readMetadata(info));
        QCOMPARE(info.imageSize, QSize(64, 48));
        QCOMPARE(info.orientation, Rotate90CW);
        RawDecoder decoder;
        ImageData thumbnail(ImageDecodeRequest{.info = info, .panelThumbnailRequest = true});
        QVERIFY(!decoder.readPreviewAndMime(thumbnail));
        ImageData background(ImageDecodeRequest{.info = info, .viewerRequest = true, .backgroundViewerRequest = true});
        QVERIFY(!decoder.readPreviewAndMime(background));
        ImageData viewer(ImageDecodeRequest{.info = info, .targetSize = QSize(48, 64),
            .viewerRequest = true, .checkCache = true, .expandToCacheResolution = false});
        QVERIFY(ThumbnailLoader::readImage(viewer));
        DecodedImageInfo decoded;
        const QImage image = ThumbnailLoader::decode(viewer, decoded);
        QCOMPARE(image.size(), QSize(48, 64));
        QVERIFY(image.pixelColor(0, 0) != image.pixelColor(47, 0));
    }

    void rawViewerSurvivesMissingPanelThumbnail() {
        QTemporaryDir directory;
        const QString path = directory.filePath(QStringLiteral("sensor.dng"));
        writeBayerDng(path);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("raw-no-thumbnail");
        auto row = entry("raw", 0, "sensor.dng", true);
        row["localPath"] = path;
        row["size"] = QFileInfo(path).size();
        QVERIFY(session->applyExternalCatalog({row}, 1));
        auto *decoder = runtime->findChild<DecodeManager *>();
        auto *item = session->model()->index(0, 0).data(FileListModel::ImageFileRole).value<ImageFile *>();
        QVERIFY(decoder && item);
        ImageDecodeRequest request{.info = item->info(), .targetSize = QSize(48, 64),
            .requestNamespace = session->sessionId(), .panelThumbnailRequest = true};
        decoder->imageReady(request, {}, {});
        QVERIFY(!session->viewerDecodeFailedAt(0));
        decoder->imageReadFailed(request);
        QVERIFY(!session->viewerDecodeFailedAt(0));
        request.viewerRequest = true;
        request.backgroundViewerRequest = true;
        decoder->imageReady(request, {}, {});
        QVERIFY(!session->viewerDecodeFailedAt(0));
        session->setViewerOpen(true);
        session->requestViewer(800, 600);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerRequestStateAt(0), QString("ready"), 3000);
        runtime->shutdown();
    }

    void heicEmbeddedThumbnailDoesNotRequireJpegPlugin() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(
            QStringLiteral("embedded-thumbnail.heic"));
        QFile fixture(path);
        QVERIFY(fixture.open(QIODevice::WriteOnly));
        const QByteArray fixtureBytes =
            ZoinGalleryTest::embeddedThumbnailHeicFixture();
        QCOMPARE(fixtureBytes.size(), 768);
        QCOMPARE(fixture.write(fixtureBytes), fixtureBytes.size());
        fixture.close();

        HeicDecoder decoder;
        ImageInfo info{
            .path = path,
            .lastModified = QFileInfo(path).lastModified(),
            .fileSize = QFileInfo(path).size(),
        };
        QVERIFY(decoder.readMetadata(info));
        QCOMPARE(info.imageSize, QSize(128, 96));

        const ImageDecodeRequest request{
            .info = info,
            .targetSize = QSize(24, 18),
            .expandToCacheResolution = false,
            .storeInPersistentCache = false,
        };
        ImageData imageData(request);
        QVERIFY(decoder.readPreviewAndMime(imageData));

        // The extracted package does not deploy Qt's optional qjpeg plugin.
        // The embedded HEIC thumbnail must therefore use a built-in format and
        // must not silently fall back to the full tiled source image.
        QVERIFY(imageData.data.isEmpty());
        QVERIFY(imageData.previewData);
        QVERIFY(imageData.previewDataSize > 0);
        QCOMPARE(imageData.previewMimeType, QStringLiteral("image/png"));
        QCOMPARE(imageData.previewUsed, QStringLiteral("HEIC thumbnail"));
        const QByteArray previewBytes = QByteArray::fromRawData(
            imageData.previewData.get(), imageData.previewDataSize);
        const QImage preview = QImage::fromData(previewBytes, "PNG");
        QCOMPARE(preview.size(), QSize(32, 24));
    }

    void heicViewerFitAndNativeRequestsBypassUndersizedPreview() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(
            QStringLiteral("viewer-resolution.heic"));
        QFile fixture(path);
        QVERIFY(fixture.open(QIODevice::WriteOnly));
        const QByteArray fixtureBytes =
            ZoinGalleryTest::embeddedThumbnailHeicFixture();
        QCOMPARE(fixture.write(fixtureBytes), fixtureBytes.size());
        fixture.close();

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("heic-viewer"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        const QFileInfo file(path);
        const qulonglong version = static_cast<qulonglong>(
            file.lastModified().toMSecsSinceEpoch()) * 1'000'000ULL;
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("heic")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("selected"), false},
            {QStringLiteral("mtimeNs"), QVariant::fromValue(version)},
            {QStringLiteral("size"), QVariant::fromValue<qulonglong>(
                 static_cast<qulonglong>(file.size()))},
        }}, 1));

        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);
        model->requestImageMetadata({0}, true);
        QTRY_COMPARE_WITH_TIMEOUT(imageFile->fullSize(), QSize(128, 96), 5000);

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);
        QSignalSpy failedSpy(decodeManager, &DecodeManager::imageReadFailed);

        const auto findViewerResult = [&](bool fitRequest,
                                          const QSize &targetSize) {
            for (int resultIndex = 0; resultIndex < readySpy.size();
                 ++resultIndex) {
                const ImageDecodeRequest request =
                    readySpy.at(resultIndex).at(0)
                        .value<ImageDecodeRequest>();
                if (request.viewerRequest &&
                    request.fitToViewerRequest == fitRequest &&
                    request.targetSize == targetSize) {
                    return resultIndex;
                }
            }
            return -1;
        };
        const auto hasViewerSourceLevel = [&](int level) {
            const QVariantList sources = session->viewerSourcesAt(0);
            return std::any_of(
                sources.cbegin(), sources.cend(), [level](const QVariant &value) {
                    return value.toMap().value(QStringLiteral("level")).toInt()
                        == level;
                });
        };

        // The fixture's embedded preview is only 32x24. A larger Fit request
        // must decode the HEIC source instead of upscaling that preview and
        // labelling the resulting 80x60 buffer as a prepared viewer tier.
        session->activateIndex(0);
        session->setViewerOpen(true);
        const QSize fitSize(80, 60);
        session->requestViewer(fitSize.width(), fitSize.height());
        QTRY_VERIFY_WITH_TIMEOUT(findViewerResult(true, fitSize) >= 0, 10000);
        QCOMPARE(failedSpy.size(), 0);
        const int fitResultIndex = findViewerResult(true, fitSize);
        QCOMPARE(readySpy.at(fitResultIndex).at(1).value<QImage>().size(),
                 fitSize);
        QVERIFY(readySpy.at(fitResultIndex).at(2)
                    .value<DecodedImageInfo>().previewUsed.isEmpty());

        QVERIFY(hasViewerSourceLevel(1));

        // 0x0 is the public native/100% sentinel. The resulting request must
        // produce real 128x96 source pixels and publish a level-2 texture.
        readySpy.clear();
        session->requestViewer(0, 0);
        const QSize nativeSize(128, 96);
        QTRY_VERIFY_WITH_TIMEOUT(findViewerResult(false, nativeSize) >= 0,
                                 10000);
        QCOMPARE(failedSpy.size(), 0);
        const int nativeResultIndex = findViewerResult(false, nativeSize);
        QCOMPARE(readySpy.at(nativeResultIndex).at(1).value<QImage>().size(),
                 nativeSize);
        QVERIFY(readySpy.at(nativeResultIndex).at(2)
                    .value<DecodedImageInfo>().previewUsed.isEmpty());

        QTRY_VERIFY_WITH_TIMEOUT(hasViewerSourceLevel(2), 5000);

        runtime->shutdown();
    }

    void localExternalHeicMasonryRegression() {
        const QString path = qEnvironmentVariable(
            "ZOIN_HEIC_REGRESSION_PATH");
        if (path.isEmpty()) {
            QSKIP("Set ZOIN_HEIC_REGRESSION_PATH for the native HEIC proof");
        }
        const QFileInfo file(path);
        if (!file.isFile()) {
            QSKIP("ZOIN_HEIC_REGRESSION_PATH is not a file");
        }

        HeicDecoder heicDecoder;
        ImageInfo nativeInfo{
            .path = path,
            .lastModified = file.lastModified(),
            .fileSize = file.size(),
        };
        QVERIFY(heicDecoder.readMetadata(nativeInfo));
        QVERIFY(nativeInfo.imageSize.isValid());

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        options.maxDecodeThreads = 2;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("external-heic"));
        QVERIFY(session);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);

        // The MessagePack bridge represents positive Go int64 values as a
        // QVariant qulonglong. Exercise that exact transport type here.
        const qulonglong version = static_cast<qulonglong>(
            file.lastModified().toMSecsSinceEpoch()) * 1'000'000ULL;
        QVERIFY(session->applyExternalCatalog({QVariantMap{
            {QStringLiteral("entryId"), QStringLiteral("heic")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("selected"), false},
            {QStringLiteral("mtimeNs"), QVariant::fromValue(version)},
            {QStringLiteral("size"), QVariant::fromValue<qulonglong>(
                 static_cast<qulonglong>(file.size()))},
        }}, 1));
        QVERIFY(session->isImageAt(0));

        const int imageFileRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFileRole"), -1);
        QVERIFY(imageFileRole >= 0);
        auto *imageFile = qobject_cast<ImageFile *>(
            session->model()->data(session->model()->index(0, 0),
                                   imageFileRole).value<QObject *>());
        QVERIFY(imageFile);

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        QSignalSpy failedSpy(decodeManager, &DecodeManager::imageReadFailed);
        QSignalSpy readySpy(decodeManager, &DecodeManager::imageReady);
        model->requestImageMetadata({0}, true);
        QTRY_COMPARE_WITH_TIMEOUT(imageFile->fullSize(), nativeInfo.imageSize,
                                  5000);

        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        engine.rootContext()->setContextProperty(
            QStringLiteral("externalHeicSession"), session);
        QQmlComponent panel(&engine);
        panel.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryPanel {
                width: 640
                height: 480
                session: externalHeicSession
                presentationMode: "masonry"
                autoFocus: false
                devicePixelRatio: 2
            }
        )QML", QUrl(QStringLiteral("inline:ExternalHeicThumbnailTest.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(
            panel.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(panel.isReady(), qPrintable(panel.errorString()));
        QScopedPointer<QObject> panelObject(panel.create());
        QVERIFY2(panelObject, qPrintable(panel.errorString()));

        QTRY_VERIFY_WITH_TIMEOUT(readySpy.size() + failedSpy.size() > 0,
                                 10000);
        QCOMPARE(failedSpy.size(), 0);
        QVERIFY(!readySpy.isEmpty());
        const ImageDecodeRequest deliveredRequest =
            readySpy.constLast().at(0).value<ImageDecodeRequest>();
        const QImage decoded = readySpy.constLast().at(1).value<QImage>();
        QVERIFY(!decoded.isNull());
        QCOMPARE(decoded.size(), deliveredRequest.targetSize);
        const DecodedImageInfo decodedInfo =
            readySpy.constLast().at(2).value<DecodedImageInfo>();
        QVERIFY2(decodedInfo.previewUsed.contains(
                     QStringLiteral("HEIC thumbnail")),
                 qPrintable(decodedInfo.previewUsed));
        QTRY_VERIFY_WITH_TIMEOUT(!imageFile->imageIdUrl().isEmpty(), 10000);

        runtime->shutdown();
    }

    void explicitlyRegistersBuiltInDecoders() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("formats"));
        QVERIFY(session);

        QVariantMap inferredPng = entry(
            QStringLiteral("png"), 0, QStringLiteral("thumbnail.png"));
        inferredPng.remove(QStringLiteral("isImage"));
        QVERIFY(session->applyExternalCatalog({inferredPng}, 1));
        QVERIFY(session->isImageAt(0));

        QVariantMap inferredText = entry(
            QStringLiteral("text"), 1, QStringLiteral("notes.txt"));
        inferredText.remove(QStringLiteral("isImage"));
        QVERIFY(session->applyExternalCatalog({inferredText}, 2));
        QVERIFY(!session->isImageAt(0));

        runtime->shutdown();
    }

    void decodesThumbnailWithSessionAndVersionNamespacing() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("pixel.png"));
        QImage source(32, 24, QImage::Format_ARGB32_Premultiplied);
        source.fill(QColor(QStringLiteral("#4c8bf5")));
        QVERIFY(source.save(path));

        const QFileInfo file(path);
        const qint64 version =
            file.lastModified().toMSecsSinceEpoch() * 1000000;
        const qint64 size = file.size();
        QVariantMap imageEntry{
            {QStringLiteral("entryId"), QStringLiteral("pixel")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("mtimeNs"), version},
            {QStringLiteral("size"), size},
        };

        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("versioned"));
        QVERIFY(session->applyExternalCatalog({imageEntry}, 1));
        engine.rootContext()->setContextProperty(
            QStringLiteral("versionedGallerySession"), session);

        QQmlComponent panel(&engine);
        panel.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryPanel {
                width: 640
                height: 480
                session: versionedGallerySession
            }
        )QML", QUrl(QStringLiteral("inline:VersionedThumbnailTest.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(
            panel.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(panel.isReady(), qPrintable(panel.errorString()));
        QScopedPointer<QObject> panelObject(panel.create());
        QVERIFY2(panelObject, qPrintable(panel.errorString()));

        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        QVERIFY(imageUrlRole >= 0);
        const QModelIndex modelIndex = session->model()->index(0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !session->model()->data(modelIndex, imageUrlRole)
                 .toString().isEmpty(),
            5000);
        const QString imageUrl =
            session->model()->data(modelIndex, imageUrlRole).toString();
        QVERIFY(imageUrl.contains(QStringLiteral("versioned-")));
        QVERIFY(imageUrl.contains(QStringLiteral("-v%1-s%2-")
                                      .arg(version)
                                      .arg(size)));

        session->activateIndex(0);
        session->setViewerOpen(true);
        session->requestViewer(640, 480);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerSourceLevel(), 1, 5000);
        const QVariantList fitSources = session->viewerSourcesAt(0);
        QVERIFY(fitSources.size() >= 2);
        QCOMPARE(fitSources.constFirst().toMap()
                     .value(QStringLiteral("level")).toInt(), 0);
        QCOMPARE(fitSources.constLast().toMap()
                     .value(QStringLiteral("level")).toInt(), 1);
        QVERIFY(session->viewerSource().toString().startsWith(
            QStringLiteral("image://zoingallery-thumbnails/")));
        const QString viewerUrl = session->viewerSource().toString();
        QVERIFY(viewerUrl.contains(QStringLiteral("versioned-")));
        QVERIFY(viewerUrl.contains(QStringLiteral("-view-v%1-s%2-")
                                       .arg(version)
                                       .arg(size)));

        // A native request republishes the same prepared frame as level 2,
        // while retaining the thumbnail as the level-0 base. Returning to a
        // fit request presents that cached native frame synchronously as
        // level 1 again; neither switch requires another decode.
        session->requestViewer(0, 0);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerSourceLevel(), 2, 5000);
        const QVariantList nativeSources = session->viewerSourcesAt(0);
        QVERIFY(nativeSources.size() >= 2);
        QCOMPARE(nativeSources.constFirst().toMap()
                     .value(QStringLiteral("level")).toInt(), 0);
        QCOMPARE(nativeSources.constLast().toMap()
                     .value(QStringLiteral("level")).toInt(), 2);
        QVERIFY(session->viewerSource().toString().startsWith(
            QStringLiteral("image://zoingallery-async/")));
        session->requestViewer(640, 480);
        QTRY_COMPARE_WITH_TIMEOUT(session->viewerSourceLevel(), 1, 5000);
        QCOMPARE(session->viewerSource(), QUrl(viewerUrl));

        session->setViewerOpen(false);
        QCOMPARE(session->viewerSource().toString(), imageUrl);
        QVERIFY(!session->viewerSource().toString().startsWith(
            QStringLiteral("image://zoingallery-async/")));

        imageEntry.insert(QStringLiteral("mtimeNs"), version + 1);
        QVERIFY(session->applyExternalCatalog({imageEntry}, 2));
        QVERIFY(session->model()->data(session->model()->index(0, 0),
                                       imageUrlRole).toString().isEmpty());
        QVERIFY(session->viewerSource().isEmpty());

        runtime->shutdown();
    }

    void decodesThumbnailWhenCatalogArrivesAfterPanel() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("late.png"));
        QImage source(96, 72, QImage::Format_ARGB32_Premultiplied);
        source.fill(QColor(QStringLiteral("#2f9e44")));
        QVERIFY(source.save(path));

        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("late-catalog"));
        engine.rootContext()->setContextProperty(
            QStringLiteral("lateGallerySession"), session);

        QQmlComponent panel(&engine);
        panel.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryPanel {
                width: 640
                height: 480
                session: lateGallerySession
            }
        )QML", QUrl(QStringLiteral("inline:LateCatalogPanelTest.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(
            panel.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(panel.isReady(), qPrintable(panel.errorString()));
        QScopedPointer<QObject> panelObject(panel.create());
        QVERIFY2(panelObject, qPrintable(panel.errorString()));
        QCoreApplication::processEvents();

        const QFileInfo file(path);
        const QVariantMap imageEntry{
            {QStringLiteral("entryId"), QStringLiteral("late")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("mtimeNs"),
             file.lastModified().toMSecsSinceEpoch() * 1000000},
            {QStringLiteral("size"), file.size()},
        };
        QVERIFY(session->applyExternalCatalog({imageEntry}, 1));

        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        QVERIFY(imageUrlRole >= 0);
        const QModelIndex modelIndex = session->model()->index(0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !session->model()->data(modelIndex, imageUrlRole)
                 .toString().isEmpty(),
            2000);
        const QUrl publishedSource = session->model()
            ->data(modelIndex, imageUrlRole).toUrl();
        const auto panelUsesPublishedSource = [&] {
            for (QObject *object : panelObject->findChildren<QObject *>()) {
                const QVariant sourceValue = object->property("source");
                if (sourceValue.isValid() &&
                    sourceValue.toUrl() == publishedSource) {
                    return true;
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(panelUsesPublishedSource(), 2000);

        runtime->shutdown();
    }

    void preservesOpenViewerAcrossCatalogReorderAndRefreshesVersion() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("viewer.png"));
        QImage source(2048, 1536, QImage::Format_ARGB32_Premultiplied);
        source.fill(QColor(QStringLiteral("#2f9e44")));
        QVERIFY(source.save(path));

        const QFileInfo file(path);
        const qint64 version =
            file.lastModified().toMSecsSinceEpoch() * 1000000;
        const qint64 size = file.size();
        const QVariantMap textEntry{
            {QStringLiteral("entryId"), QStringLiteral("text")},
            {QStringLiteral("index"), 7},
            {QStringLiteral("name"), QStringLiteral("notes.txt")},
            {QStringLiteral("localPath"),
             directory.filePath(QStringLiteral("notes.txt"))},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), false},
            {QStringLiteral("mtimeNs"), qint64(1)},
            {QStringLiteral("size"), qint64(0)},
        };
        QVariantMap imageEntry{
            {QStringLiteral("entryId"), QStringLiteral("image")},
            {QStringLiteral("index"), 11},
            {QStringLiteral("name"), file.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("mtimeNs"), version},
            {QStringLiteral("size"), size},
        };

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("viewer-refresh"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog({textEntry, imageEntry}, 1));
        QVERIFY(session->applyExternalState(
            QStringLiteral("image"), 1, {}, 1));
        QCOMPARE(session->currentIndex(), 1);

        session->setViewerOpen(true);
        session->requestViewer(320, 240);
        QTRY_VERIFY_WITH_TIMEOUT(
            session->viewerSource().toString().startsWith(
                QStringLiteral("image://zoingallery-thumbnails/")),
            5000);
        const QString firstViewerUrl = session->viewerSource().toString();
        QCOMPARE(session->viewerFitPrefetchRows(), QList<int>{1});
        const QString firstSourceRevision = session->imageSourceRevisionAt(1);
        QSignalSpy sourceChanges(
            session, &ZoinGallery::GallerySession::viewerSourceChanged);

        // An identical request must reuse the published viewer frame instead
        // of scheduling another decode with a new provider ID.
        session->requestViewer(320, 240);
        QTest::qWait(300);
        QCOMPARE(session->viewerSource().toString(), firstViewerUrl);
        QCOMPARE(sourceChanges.size(), 0);

        // Moving the same stable entry to a different row must not blank or
        // replace the open viewer frame.
        QVERIFY(session->applyExternalCatalog({imageEntry, textEntry}, 2));
        QCOMPARE(session->currentIndex(), 0);
        QCOMPARE(session->viewerFitPrefetchRows(), QList<int>{0});
        QCOMPARE(session->imageSourceRevisionAt(0), firstSourceRevision);
        QCOMPARE(session->cursorEntryId(), QStringLiteral("image"));
        QVERIFY(session->viewerOpen());
        QCOMPARE(session->viewerSource().toString(), firstViewerUrl);

        // The QML viewer keeps its already presented texture while the larger
        // decode is pending, but the model must not advertise that undersized
        // frame as if it satisfied the new viewport. Refreshing the catalog
        // must immediately resume the retained target without another QML
        // request.
        session->requestViewer(1280, 960);
        QVERIFY(session->viewerSource().toString() != firstViewerUrl);
        QVERIFY(session->applyExternalCatalog({imageEntry, textEntry}, 3));
        QVERIFY(session->viewerSource().toString() != firstViewerUrl);
        QTRY_VERIFY_WITH_TIMEOUT(
            session->viewerSource().toString().startsWith(
                QStringLiteral("image://zoingallery-thumbnails/")) &&
                session->viewerSource().toString() != firstViewerUrl,
            5000);
        const QString enlargedViewerUrl =
            session->viewerSource().toString();

        // Shrinking the viewport must reuse the already decoded larger Fit
        // frame. It is the same source version and covers the new target, so
        // replacing it with a smaller frame would only add decode churn and
        // make a later grow decode the image again.
        sourceChanges.clear();
        session->requestViewer(640, 480);
        QCOMPARE(session->viewerSource().toString(), enlargedViewerUrl);
        QTest::qWait(300);
        QCOMPARE(session->viewerSource().toString(), enlargedViewerUrl);
        QCOMPARE(sourceChanges.size(), 0);

        // A source-version change is different: invalidate the old frame and
        // republish a version-namespaced replacement for the active viewer.
        imageEntry.insert(QStringLiteral("mtimeNs"), version + 1);
        QVERIFY(session->applyExternalCatalog({imageEntry, textEntry}, 4));
        QVERIFY(session->imageSourceRevisionAt(0) != firstSourceRevision);
        QVERIFY(session->viewerOpen());
        QTRY_VERIFY_WITH_TIMEOUT(
            session->viewerSource().toString().startsWith(
                QStringLiteral("image://zoingallery-thumbnails/")) &&
                session->viewerSource().toString() != enlargedViewerUrl,
            5000);
        QVERIFY(session->viewerSource().toString().contains(
            QStringLiteral("-view-v%1-s%2-")
                .arg(version + 1)
                .arg(size)));

        runtime->shutdown();
    }

    void predecodesBoundedSequenceAndReusesNextBackFrames() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        QVariantList catalog;
        catalog.reserve(20);
        QHash<int, qint64> versions;
        for (int row = 0; row < 20; ++row) {
            if (row == 9 || row == 12) {
                QVariantMap textEntry = entry(
                    QStringLiteral("text-%1").arg(row), 500 - row,
                    QStringLiteral("note-%1.txt").arg(row));
                textEntry.insert(
                    QStringLiteral("localPath"),
                    directory.filePath(
                        QStringLiteral("note-%1.txt").arg(row)));
                catalog.append(textEntry);
                continue;
            }

            const QString name =
                QStringLiteral("image-%1.png").arg(row, 2, 10,
                                                     QLatin1Char('0'));
            const QString path = directory.filePath(name);
            QImage image(640, 480, QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor::fromHsv((row * 31) % 360, 190, 220));
            QVERIFY2(image.save(path), qPrintable(path));
            const QFileInfo file(path);
            const qint64 version =
                file.lastModified().toMSecsSinceEpoch() * 1'000'000 +
                row + 1;
            versions.insert(row, version);
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("image-%1").arg(row)},
                {QStringLiteral("index"), 500 - row},
                {QStringLiteral("name"), name},
                {QStringLiteral("localPath"), path},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("mtimeNs"), version},
                {QStringLiteral("size"), file.size()},
            });
        }

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("sequence"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));

        constexpr int centerRow = 8;
        QVERIFY(session->applyExternalState(
            QStringLiteral("image-8"), centerRow, {}, 1));
        QCOMPARE(session->currentIndex(), centerRow);
        // Adjacency follows the host's exact catalog order and skips files
        // that the image viewer cannot present.
        QCOMPARE(session->adjacentImageIndex(centerRow, -1), 7);
        QCOMPARE(session->adjacentImageIndex(centerRow, 1), 10);
        QCOMPARE(session->adjacentImageIndex(0, -1), 0);
        QCOMPARE(session->adjacentImageIndex(centerRow, 0), -1);

        session->setViewerOpen(true);
        session->requestViewer(320, 240);

        const auto cachedViewerRows = [&] {
            QSet<int> rows;
            for (int row = 0; row < catalog.size(); ++row) {
                if (session->viewerSourceAt(row).toString().contains(
                        QStringLiteral("/zg-sequence-view-v"))) {
                    rows.insert(row);
                }
            }
            return rows;
        };
        QTRY_COMPARE_WITH_TIMEOUT(cachedViewerRows().size(), 16, 15000);
        QTRY_COMPARE_WITH_TIMEOUT(
            session->imageOriginalSizeAt(centerRow), QSize(640, 480),
            5000);

        // Current 8, next 10, previous 7, then 11/6, 13/5, etc.
        // Rows 9 and 12 are non-images; the sixteenth image is next-side 18.
        const QSet<int> expectedRows{1, 2, 3, 4, 5, 6, 7, 8,
                                    10, 11, 13, 14, 15, 16, 17, 18};
        QCOMPARE(cachedViewerRows(), expectedRows);

        QList<int> outsideRows;
        for (int row = 0; row < catalog.size(); ++row) {
            if (session->isImageAt(row) && !expectedRows.contains(row)) {
                outsideRows.append(row);
            }
        }
        QCOMPARE(outsideRows.size(), 2);
        session->requestViewerAt(outsideRows.first(), 320, 240);
        QCOMPARE(session->currentIndex(), centerRow);
        QTRY_VERIFY_WITH_TIMEOUT(
            !session->viewerSourceAt(outsideRows.first()).isEmpty(),
            5000);
        QCOMPARE(cachedViewerRows().size(), 17);
        QVERIFY(session->viewerSourceAt(outsideRows.last()).isEmpty());

        const int nextRow = session->adjacentImageIndex(centerRow, 1);
        const QUrl centerSource = session->viewerSourceAt(centerRow);
        const QUrl nextSource = session->viewerSourceAt(nextRow);
        QVERIFY(!centerSource.isEmpty());
        QVERIFY(!nextSource.isEmpty());

        // Explicit neighbor preparation must not mutate the host cursor.
        session->requestViewerAt(nextRow, 320, 240);
        QCOMPARE(session->currentIndex(), centerRow);

        // Switching to either predecoded neighbor publishes its existing
        // provider URL synchronously; no decode flash or replacement occurs.
        session->activateIndex(nextRow);
        QCOMPARE(session->viewerSource(), nextSource);
        session->requestViewer(320, 240);
        QCOMPARE(session->viewerSource(), nextSource);

        session->activateIndex(centerRow);
        QCOMPARE(session->viewerSource(), centerSource);
        session->requestViewer(320, 240);
        QCOMPARE(session->viewerSource(), centerSource);

        // Closing releases only presentation state. Reopening the session
        // reuses the prepared frame immediately.
        session->setViewerOpen(false);
        QCOMPARE(session->viewerSourceAt(centerRow), centerSource);
        session->setViewerOpen(true);
        session->requestViewer(320, 240);
        QCOMPARE(session->viewerSource(), centerSource);

        // A nanosecond-only version change at the same path and size removes
        // that file's frame without evicting unaffected neighbors.
        QVariantMap changed = catalog.at(nextRow).toMap();
        const qint64 changedVersion = versions.value(nextRow) + 1;
        changed.insert(QStringLiteral("mtimeNs"), changedVersion);
        catalog[nextRow] = changed;
        QVERIFY(session->applyExternalCatalog(catalog, 2));
        QVERIFY(session->viewerSourceAt(nextRow).isEmpty());
        QCOMPARE(session->viewerSourceAt(centerRow), centerSource);
        QTRY_VERIFY_WITH_TIMEOUT(
            !session->viewerSourceAt(nextRow).isEmpty() &&
                session->viewerSourceAt(nextRow) != nextSource &&
                session->viewerSourceAt(nextRow).toString().contains(
                    QStringLiteral("v%1-s").arg(changedVersion)),
            10000);

        runtime->shutdown();
    }

    void zeroSizeRequestsNativeTierForPlanAndExplicitRow() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());

        QVariantList catalog;
        catalog.reserve(17);
        for (int row = 0; row < 17; ++row) {
            const QString name =
                QStringLiteral("native-%1.png").arg(row, 2, 10,
                                                      QLatin1Char('0'));
            const QString path = directory.filePath(name);
            QImage image(80, 60, QImage::Format_ARGB32_Premultiplied);
            image.fill(QColor::fromHsv((row * 37) % 360, 180, 230));
            QVERIFY2(image.save(path), qPrintable(path));
            const QFileInfo file(path);
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("native-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"), name},
                {QStringLiteral("localPath"), path},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("mtimeNs"),
                 file.lastModified().toMSecsSinceEpoch() * 1'000'000 +
                     row + 1},
                {QStringLiteral("size"), file.size()},
            });
        }

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("native-plan"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        constexpr int centerRow = 8;
        QVERIFY(session->applyExternalState(
            QStringLiteral("native-8"), centerRow, {}, 1));

        session->setViewerOpen(true);
        session->requestViewer(0, 0);

        const auto nativeRows = [&] {
            QSet<int> rows;
            for (int row = 0; row < catalog.size(); ++row) {
                if (session->viewerSourceAt(row).toString().startsWith(
                        QStringLiteral("image://zoingallery-async/"))) {
                    rows.insert(row);
                }
            }
            return rows;
        };
        // Without a prepared Fit viewport there is no neighbor dwell to
        // satisfy. Native work remains current-only instead of letting a
        // retained metadata plan bypass that admission rule.
        QTRY_COMPARE_WITH_TIMEOUT(nativeRows().size(), 1, 10000);
        QVERIFY(nativeRows().contains(centerRow));
        QCOMPARE(session->viewerSource().toString().startsWith(
                     QStringLiteral("image://zoingallery-async/")),
                 true);

        int outsideRow = -1;
        for (int row = 0; row < catalog.size(); ++row) {
            if (!nativeRows().contains(row)) {
                outsideRow = row;
                break;
            }
        }
        QVERIFY(outsideRow >= 0);
        QVERIFY(session->viewerSourceAt(outsideRow).isEmpty());

        session->requestViewerAt(outsideRow, 0, 0);
        QCOMPARE(session->currentIndex(), centerRow);
        QTRY_VERIFY_WITH_TIMEOUT(
            session->viewerSourceAt(outsideRow).toString().startsWith(
                QStringLiteral("image://zoingallery-async/")),
            5000);
        QTRY_COMPARE_WITH_TIMEOUT(nativeRows().size(), 2, 5000);

        runtime->shutdown();
    }

    void rejectsStaleSameMillisecondDecodeByOpaqueVersion() {
        constexpr qint64 firstVersion = 1700000000123456789LL;
        constexpr qint64 secondVersion = firstVersion + 1;
        static_assert(firstVersion / 1000000 == secondVersion / 1000000);

        QQmlEngine engine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("stale-token"));
        QVERIFY(session);

        QVariantMap imageEntry = entry(
            QStringLiteral("pixel"), 0, QStringLiteral("pixel.png"), true,
            false, firstVersion);
        QVERIFY(session->applyExternalCatalog({imageEntry}, 1));

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        QVERIFY(imageUrlRole >= 0);
        const QModelIndex modelIndex = session->model()->index(0, 0);

        ImageDecodeRequest result;
        result.info.path =
            imageEntry.value(QStringLiteral("localPath")).toString();
        result.info.lastModified = QDateTime::fromMSecsSinceEpoch(
            firstVersion / 1000000, QTimeZone::UTC);
        result.info.fileSize = 42;
        result.info.sourceVersionToken = QString::number(firstVersion);
        result.targetSize = QSize(32, 24);
        result.requestNamespace = session->sessionId();
        QImage decoded(32, 24, QImage::Format_ARGB32_Premultiplied);
        decoded.fill(Qt::red);

        imageEntry.insert(QStringLiteral("mtimeNs"), secondVersion);
        QVERIFY(session->applyExternalCatalog({imageEntry}, 2));

        // Path, size, and QDateTime millisecond all still match. The opaque
        // nanosecond token is what makes this queued result stale.
        decodeManager->imageReady(result, decoded, {});
        QVERIFY(session->model()->data(modelIndex, imageUrlRole)
                    .toString().isEmpty());

        result.info.sourceVersionToken = QString::number(secondVersion);
        decodeManager->imageReady(result, decoded, {});
        const QString published =
            session->model()->data(modelIndex, imageUrlRole).toString();
        QVERIFY(!published.isEmpty());
        QVERIFY(published.contains(QStringLiteral("-v%1-s42-")
                                       .arg(secondVersion)));

        runtime->shutdown();
    }

    void externalMetadataBypassesMillisecondPersistentCache() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath(QStringLiteral("shape.bmp"));

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = true;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        decodeManager->setImageCacheMode(CacheUsageMode::On);

        PersistentImageCache::clear();
        QImage staleImage(40, 20, QImage::Format_RGB32);
        staleImage.fill(Qt::red);
        QVERIFY(staleImage.save(path, "BMP"));
        const QFileInfo initialFile(path);
        const QDateTime sharedModificationTime = initialFile.lastModified();
        const qint64 sharedFileSize = initialFile.size();

        ImageInfo staleInfo;
        staleInfo.path = path;
        staleInfo.lastModified = sharedModificationTime;
        staleInfo.fileSize = sharedFileSize;
        staleInfo.imageSize = staleImage.size();
        const QByteArray cachedImage =
            PersistentImageCache::createImageForCache(staleImage);
        QVERIFY(!cachedImage.isEmpty());
        PersistentImageCache::storeImage(staleInfo, cachedImage);

        QList<ImageInfo> cachedInfos;
        QStringList cacheMisses;
        PersistentImageCache::retrieveImagesInfo(
            {path}, cachedInfos, cacheMisses, true);
        QCOMPARE(cachedInfos.size(), 1);
        QCOMPARE(cachedInfos.first().imageSize, staleImage.size());
        QVERIFY(cacheMisses.isEmpty());

        // BMP dimensions with the same pixel count produce the same file
        // size. Restore the first modification millisecond after replacing
        // the file so the legacy persistent-cache key still appears valid.
        QImage currentImage(20, 40, QImage::Format_RGB32);
        currentImage.fill(Qt::blue);
        QVERIFY(currentImage.save(path, "BMP"));
        QFile timestampFile(path);
        QVERIFY(timestampFile.open(QIODevice::ReadWrite));
        QVERIFY(timestampFile.setFileTime(
            sharedModificationTime, QFileDevice::FileModificationTime));
        timestampFile.close();
        const QFileInfo currentFile(path);
        QCOMPARE(currentFile.size(), sharedFileSize);
        QCOMPARE(currentFile.lastModified().toMSecsSinceEpoch(),
                 sharedModificationTime.toMSecsSinceEpoch());

        const qint64 currentVersion =
            sharedModificationTime.toMSecsSinceEpoch() * 1000000 + 1;
        QVariantMap imageEntry{
            {QStringLiteral("entryId"), QStringLiteral("shape")},
            {QStringLiteral("index"), 0},
            {QStringLiteral("name"), currentFile.fileName()},
            {QStringLiteral("localPath"), path},
            {QStringLiteral("isDir"), false},
            {QStringLiteral("isImage"), true},
            {QStringLiteral("mtimeNs"), currentVersion},
            {QStringLiteral("size"), sharedFileSize},
        };

        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("metadata-source"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog({imageEntry}, 1));

        auto *externalModel = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(externalModel);
        externalModel->ensurePreviews();
        externalModel->requestImageMetadata({0}, true);
        const int fullSizeRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageFullSizeRole"), -1);
        QVERIFY(fullSizeRole >= 0);
        QTRY_COMPARE_WITH_TIMEOUT(
            session->model()
                ->data(session->model()->index(0, 0), fullSizeRole)
                .toSize(),
            currentImage.size(), 5000);

        runtime->shutdown();
        PersistentImageCache::clear();
    }

    void engineOwnsProviderWithoutDanglingRuntimePointer() {
        constexpr qint64 version = 1700000000123456789LL;
        auto *engine = new QQmlEngine;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(engine);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("engine-teardown"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(
            {entry(QStringLiteral("large"), 0, QStringLiteral("large.png"),
                   true, false, version)},
            1));

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        ImageDecodeRequest result;
        result.info.path = session->localPathAt(0);
        result.info.lastModified = QDateTime::fromMSecsSinceEpoch(
            version / 1000000, QTimeZone::UTC);
        result.info.fileSize = 42;
        result.info.sourceVersionToken = QString::number(version);
        result.targetSize = QSize(2048, 2048);
        result.requestNamespace = session->sessionId();
        QImage decoded(2048, 2048, QImage::Format_ARGB32_Premultiplied);
        decoded.fill(Qt::blue);
        decodeManager->imageReady(result, decoded, {});

        const int imageUrlRole = session->model()->roleNames().key(
            QByteArrayLiteral("imageIdUrlRole"), -1);
        const QString imageUrl = session->model()
                                     ->data(session->model()->index(0, 0),
                                            imageUrlRole)
                                     .toString();
        QVERIFY(!imageUrl.isEmpty());
        QString imageId = QUrl(imageUrl).path();
        if (imageId.startsWith(QLatin1Char('/'))) {
            imageId.remove(0, 1);
        }

        auto *provider = dynamic_cast<QmlAsyncImageProvider *>(
            engine->imageProvider(runtime->asyncProviderName()));
        QVERIFY(provider);
        QList<QQuickImageResponse *> responses;
        for (int index = 0; index < 6; ++index) {
            responses.append(provider->requestImageResponse(
                imageId + QStringLiteral("/0,0,2048,2048"), {}));
        }

        // The provider is engine-owned and can be deleted before QObject
        // deletes the child runtime. That ordering must remain safe even with
        // provider work in flight and no explicit runtime shutdown.
        delete engine;
        qDeleteAll(responses);
    }

    void isolatesTwoSessionsAndPreparesViewerBeforeSignal() {
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.providerPrefix = QStringLiteral("test-gallery");
        options.maxDecodeThreads = 4;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        QCOMPARE(runtime->thumbnailProviderName(),
                 QStringLiteral("test-gallery-thumbnails"));
        QVERIFY(runtime->decodeWorkerCount() >= 3);
        QVERIFY(runtime->decodeWorkerCount() <= options.maxDecodeThreads);

        ZoinGallery::GallerySession *left =
            runtime->createExternalSession(QStringLiteral("left"));
        ZoinGallery::GallerySession *right =
            runtime->createExternalSession(QStringLiteral("right"));
        QVERIFY(left);
        QVERIFY(right);
        QVERIFY(left != right);
        QCOMPARE(runtime->createExternalSession(QStringLiteral("left")), left);

        QVERIFY(left->applyExternalCatalog(
            {entry(QStringLiteral("left-image"), 4,
                   QStringLiteral("left.png"), true)}, 1));
        QVERIFY(right->applyExternalCatalog(
            {entry(QStringLiteral("right-file"), 9,
                   QStringLiteral("right.txt"))}, 1));

        bool viewerWasPrepared = false;
        connect(left, &ZoinGallery::GallerySession::viewerRequested,
                this, [&](int index, const QUrl &source) {
                    viewerWasPrepared = left->viewerOpen() &&
                        left->currentIndex() == index &&
                        left->viewerSource() == source;
                });
        left->requestOpen(0);
        QVERIFY(viewerWasPrepared);
        QVERIFY(left->viewerOpen());
        QVERIFY(!right->viewerOpen());

        QSignalSpy actionSpy(
            right, &ZoinGallery::GallerySession::actionRequested);
        right->requestOpen(0);
        QCOMPARE(actionSpy.size(), 1);
        QCOMPARE(actionSpy.at(0).at(0).toString(),
                 QStringLiteral("panel.open"));
        QCOMPARE(actionSpy.at(0).at(1).toMap().value(
                     QStringLiteral("index")).toInt(), 9);

        left->shutdown();
        QVERIFY(left->shutdownComplete());
        QVERIFY(!right->shutdownComplete());
        runtime->shutdown();
        QVERIFY(right->shutdownComplete());
    }

    void runtimeBudgetsKeepHugeNativeSeparateFromFitSequence() {
        constexpr int itemCount = 17;
        constexpr int currentRow = 8;
        const QSize nativeSize(100, 100);
        const QSize fitSize(10, 10);
        const qint64 fitFrameBytes =
            static_cast<qint64>(fitSize.width()) * fitSize.height() * 4;
        const qint64 nativeFrameBytes =
            static_cast<qint64>(nativeSize.width()) * nativeSize.height() * 4;

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage sourceImage(nativeSize,
                           QImage::Format_ARGB32_Premultiplied);
        sourceImage.fill(QColor(QStringLiteral("#4285f4")));
        QStringList paths;
        QList<qint64> versions;
        QList<qint64> fileSizes;
        QVariantList catalog;
        for (int row = 0; row < itemCount; ++row) {
            const QString path = directory.filePath(
                QStringLiteral("tier-%1.png").arg(row));
            QVERIFY(sourceImage.save(path));
            const QFileInfo file(path);
            const qint64 version =
                file.lastModified().toMSecsSinceEpoch() * 1'000'000 + row;
            paths.append(path);
            versions.append(version);
            fileSizes.append(file.size());
            catalog.append(QVariantMap{
                {QStringLiteral("entryId"),
                 QStringLiteral("tier-%1").arg(row)},
                {QStringLiteral("index"), row},
                {QStringLiteral("name"), file.fileName()},
                {QStringLiteral("localPath"), path},
                {QStringLiteral("isDir"), false},
                {QStringLiteral("isImage"), true},
                {QStringLiteral("selected"), false},
                {QStringLiteral("mtimeNs"), version},
                {QStringLiteral("size"), file.size()},
            });
        }

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.maxDecodeThreads = 2;
        options.viewerFitCacheByteBudget = fitFrameBytes * 16;
        options.viewerNativeCacheByteBudget = nativeFrameBytes / 2;
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("tier-budgets"));
        QVERIFY(session);

        QVERIFY(session->applyExternalCatalog(catalog, 1));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(
            session->model());
        QVERIFY(model);
        QCOMPARE(model->viewerFitByteBudget(),
                 options.viewerFitCacheByteBudget);
        QCOMPARE(model->viewerNativeByteBudget(),
                 options.viewerNativeCacheByteBudget);

        DecodeManager *decodeManager = runtime->findChild<DecodeManager *>();
        QVERIFY(decodeManager);
        const auto imageInfoForRow = [&](int row) {
            ImageInfo info;
            info.path = paths.at(row);
            info.imageSize = nativeSize;
            info.orientation = ExifOrientation::Horizontal;
            info.lastModified = QDateTime::fromMSecsSinceEpoch(
                versions.at(row) / 1'000'000, QTimeZone::UTC);
            info.fileSize = fileSizes.at(row);
            info.sourceVersionToken = QString::number(versions.at(row));
            info.requestNamespace = session->sessionId();
            return info;
        };
        for (int row = 0; row < itemCount; ++row) {
            decodeManager->imageInfoReady(imageInfoForRow(row));
        }

        session->activateIndex(currentRow);
        session->setViewerOpen(true);
        session->requestViewer(fitSize.width(), fitSize.height());

        const auto publishFitFrames = [&] {
            for (int row = 0; row < itemCount; ++row) {
                ImageDecodeRequest request;
                request.info = imageInfoForRow(row);
                request.targetSize = fitSize;
                request.viewerRequest = true;
                request.fitToViewerRequest = true;
                request.requestNamespace = session->sessionId();
                QImage decoded(fitSize,
                               QImage::Format_ARGB32_Premultiplied);
                decoded.fill(QColor::fromHsv((row * 31) % 360, 180, 220));
                decodeManager->imageReady(request, decoded, {});
            }
        };
        publishFitFrames();
        QCOMPARE(model->viewerFitFrameCount(), 16);
        QCOMPARE(model->viewerFitRetainedBytes(),
                 options.viewerFitCacheByteBudget);
        QCOMPARE(model->viewerNativeFrameCount(), 0);

        const auto hasFitSource = [&](int row) {
            const QVariantList sources = session->viewerSourcesAt(row);
            return std::any_of(
                sources.cbegin(), sources.cend(), [](const QVariant &value) {
                    return value.toMap().value(QStringLiteral("level"))
                               .toInt() == 1;
                });
        };
        int preparedFitFrames = 0;
        for (int row = 0; row < itemCount; ++row) {
            preparedFitFrames += hasFitSource(row) ? 1 : 0;
        }
        QCOMPARE(preparedFitFrames, 16);

        const auto publishNativeFrame = [&](int row, const QColor &color) {
            ImageDecodeRequest request;
            request.info = imageInfoForRow(row);
            request.targetSize = nativeSize;
            request.viewerRequest = true;
            request.fitToViewerRequest = false;
            request.requestNamespace = session->sessionId();
            QImage decoded(nativeSize,
                           QImage::Format_ARGB32_Premultiplied);
            decoded.fill(color);
            decodeManager->imageReady(request, decoded, {});
        };
        publishNativeFrame(currentRow, Qt::red);
        QCOMPARE(model->viewerNativeFrameCount(), 1);
        QCOMPARE(model->viewerNativeRetainedBytes(), nativeFrameBytes);
        QVERIFY(model->viewerNativeRetainedBytes() >
                model->viewerNativeByteBudget());
        QCOMPARE(model->viewerFitFrameCount(), 16);
        QCOMPARE(model->viewerFitRetainedBytes(),
                 options.viewerFitCacheByteBudget);

        // Changing current releases the previous oversized native before
        // pinning the next one. Session navigation therefore cannot grow an
        // unbounded chain of over-budget panoramas.
        const int nextCurrentRow = currentRow - 1;
        session->activateIndex(nextCurrentRow);
        QCOMPARE(model->viewerNativeFrameCount(), 0);
        QCOMPARE(model->viewerNativeRetainedBytes(), 0);
        publishFitFrames();
        QCOMPARE(model->viewerFitFrameCount(), 16);
        publishNativeFrame(nextCurrentRow, Qt::green);
        QCOMPARE(model->viewerNativeFrameCount(), 1);
        QCOMPARE(model->viewerNativeRetainedBytes(), nativeFrameBytes);
        QCOMPARE(model->viewerFitFrameCount(), 16);
        QCOMPARE(model->viewerFitRetainedBytes(),
                 options.viewerFitCacheByteBudget);

        runtime->shutdown();
    }

    void preparedVectorReentryProgressesWithoutGuiInput() {
        if (!qEnvironmentVariableIsSet("ZOIN_TEST_NATIVE_RENDERER"))
            QSKIP("Requires the native upload-gate renderer");
        QQuickWindow window;
        window.resize(256, 160);
        window.setColor(Qt::blue);
        auto *ancestor = new GallerySceneItem(window.contentItem());
        ancestor->setSize({256, 160});
        auto *gate = new GalleryVectorUploadGate(ancestor);
        gate->setSize({256, 160});
        gate->setSourceKey("progress-test");
        gate->setCpuComplete(true);
        gate->setPresent(true);
        QList<QQuickItem *> leaves;
        for (int i = 0; i < 24; ++i) {
            auto *tile = new UploadProgressTile(gate, QColor(200+i, 0, 0));
            tile->setObjectName(QStringLiteral("progressTile-%1").arg(i));
            tile->setPosition({qreal(16+(i%8)*24), qreal(16+(i/8)*24)});
            leaves.append(tile);
        }
        QSGNode *root = nullptr;
        std::atomic_int resident{0}, frames{0};
        auto sync = connect(&window, &QQuickWindow::afterSynchronizing, &window, [&] {
            root = QQuickItemPrivate::get(gate)->itemNodeInstance;
        }, Qt::DirectConnection);
        auto rendered = connect(&window, &QQuickWindow::afterRendering, &window, [&] {
            auto *renderer = static_cast<QSGBatchRenderer::Renderer *>(
                QQuickWindowPrivate::get(&window)->renderer);
            int count = 0;
            for (const auto *batches : {&renderer->m_opaqueBatches, &renderer->m_alphaBatches})
                for (int i = 0; i < batches->size(); ++i) {
                    auto *batch = batches->at(i);
                    if (!batch->first || batch->isRenderNode || batch->needsUpload || !batch->vbo.buf) continue;
                    for (QSGNode *node = batch->first->node; node; node = node->parent())
                        if (node == root) { ++count; break; }
                }
            resident.store(count); ++frames;
        }, Qt::DirectConnection);
        const auto cleanup = qScopeGuard([&] { disconnect(sync); disconnect(rendered); });
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_VERIFY_WITH_TIMEOUT(gate->nativeKnown(), 5000);
        QVERIFY(gate->nativeAvailable());
        QTRY_VERIFY_WITH_TIMEOUT(gate->nativeReady(), 5000);
        QCOMPARE(resident.load(), 24);
        const QImage complete = window.grabWindow();
        ancestor->setSceneVisible(false);
        window.grabWindow();
        QCOMPARE(resident.load(), 0);
        frames = 0;
        ancestor->setSceneVisible(true);
        // No grabWindow(), update(), key, or mouse request drives these frames.
        QTRY_COMPARE_WITH_TIMEOUT(resident.load(), 24, 5000);
        QVERIFY(frames.load() >= 5);
        QCOMPARE(window.grabWindow(), complete);
        const int settledFrames = frames.load();
        QTest::qWait(100);
        QVERIFY2(frames.load() <= settledFrames + 2, "Completed re-entry keeps requesting render frames");
        gate->setSourceKey("progress-test-replacement");
        QTRY_VERIFY_WITH_TIMEOUT(gate->nativeReady(), 5000);
        for (auto *leaf : leaves) {
            const auto origin = leaf->mapToItem(window.contentItem(), QPointF());
            const qreal dpr = window.devicePixelRatio();
            QVERIFY(qAbs(origin.x()*dpr-qRound(origin.x()*dpr)) < .001);
            QVERIFY(qAbs(origin.y()*dpr-qRound(origin.y()*dpr)) < .001);
            QCOMPARE(leaf->mapToItem(window.contentItem(), {1,0})-origin, QPointF(1,0));
            QCOMPARE(leaf->mapToItem(window.contentItem(), {0,1})-origin, QPointF(0,1));
        }
        QVERIFY(complete.save("prepared-vector-auto-progress-175.png"));
    }

    void vectorSourceAcquisition_data() {
        QTest::addColumn<bool>("remote");
        QTest::addColumn<bool>("compressed");
        QTest::newRow("local") << false << false;
        QTest::newRow("virtual") << true << false;
        QTest::newRow("local-svgz") << false << true;
        QTest::newRow("virtual-svgz") << true << true;
    }

    void vectorClassificationSurvivesExternalRasterHint_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("mime");
        QTest::addColumn<bool>("metadataUpdate");
        for (bool metadata : {false, true}) {
            const QByteArray prefix = metadata ? "metadata-" : "reset-";
            QTest::newRow((prefix + "svg").constData())
                << QString("PlayerControl+icons.svg") << QString() << metadata;
            QTest::newRow((prefix + "svgz").constData())
                << QString("source.svgz") << QString() << metadata;
            QTest::newRow((prefix + "mime").constData())
                << QString("source.dat") << QString("image/svg+xml") << metadata;
        }
    }

    void vectorClassificationSurvivesExternalRasterHint() {
        QFETCH(QString, name);
        QFETCH(QString, mime);
        QFETCH(bool, metadataUpdate);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        const auto shutdown = qScopeGuard([&] { runtime->shutdown(); });
        auto *session = runtime->createExternalSession("vector-classification");
        QVariantMap row = entry("vector", 0, name, metadataUpdate);
        row["localPath"] = QDir::temp().filePath(name);
        row["mimeType"] = mime;
        const QVariantMap catalogOptions{{"metadataDeferred", metadataUpdate},
            {"metadataRevision", qulonglong(7)}};
        QVERIFY(session->applyExternalCatalog({row}, 1, catalogOptions));
        QVERIFY(session->isVectorAt(0));
        if (metadataUpdate) {
            QVERIFY(session->isImageAt(0));
            QVERIFY(session->applyExternalMetadata(
                {QVariantMap{{"entryId", "vector"}, {"index", 0},
                             {"isImage", false}}}, 1, 7));
        }
        // Raster-decoder hints cannot suppress vector source acquisition.
        QVERIFY(session->isImageAt(0));
        const auto snapshot = session->model()->data(session->model()->index(0, 0),
            session->model()->roleNames().key("visualSnapshot")).toMap();
        QVERIFY(snapshot.value("isImage").toBool());
    }

    void vectorSourceAcquisition() {
        QFETCH(bool, remote);
        QFETCH(bool, compressed);
        QTemporaryDir directory;
        const QString name = compressed ? "source.svgz" : "source.svg";
        const QString path = directory.filePath(name);
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(compressed ? QByteArray::fromHex("1f8b080000000000020a558f3d6fc3201086ffcae9baa4430c3855a554c6439666e9daa11b356740a1c60212d27f5f68d321cb49ef879e5737a48b81eb975f92449bf3fac25829a52bbb2e44c37ace39ab0d84e274b612fb278e60c9199b258abe8a8ba3720857891c38d4189a3b0e9ae6340ede2da4e26b54dad192c16989a686298715dad94ec1872831924676f3c33c276a74bcab7cfa33b50ebb6756e36f6a55d942e5bf0910c77eb77f17627f141f08b3f35ee239facd83794408ab9a5cfe96d83db781184ed4e06a3afdcbeded57f13b57bf1f7f008a169ec125010000") : QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"240\" height=\"120\" viewBox=\"0 0 240 120\"><defs><linearGradient id=\"g\"><stop stop-color=\"red\"/><stop offset=\"1\" stop-color=\"blue\"/></linearGradient></defs><path d=\"M1 1H239V119H1Z\" fill=\"url(#g)\" opacity=\".6\" stroke=\"black\" stroke-width=\"1\"/></svg>"));
        file.close();
        auto provider = QSharedPointer<MaterializingTestProvider>::create(path);
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        if (remote) options.imageSourceProvider = provider;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("vector-source");
        QVariantMap row = entry("vector", 0, name, true);
        row["localPath"] = path;
        row["size"] = QFileInfo(path).size();
        if (remote) {
            row.remove("localPath");
            row["resourceId"] = "vfs:svg";
            row["sourceKey"] = "virtual/vector";
            row["contentVersion"] = "v1";
            row["versionStrength"] = "strong";
            row["storageClass"] = "remote";
            row["accessProfile"] = "materializeOnce";
            row["mimeType"] = "image/svg+xml";
        }
        QVERIFY(session->applyExternalCatalog({row}, 1));
        QVERIFY(session->isVectorAt(0));
        session->setCurrentIndex(0);
        session->setViewerOpen(true);
        session->requestViewer(320, 200);
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        QCOMPARE(session->imageOriginalSizeAt(0), QSize(240, 120));
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        QVERIFY(model);
        QCOMPARE(model->viewerFitFrameCount(), qsizetype(0));
        QCOMPARE(model->viewerNativeFrameCount(), qsizetype(0));
        const QUrl source = session->vectorSourceAt(0);
        const int reads = provider->materializations.load();
        for (int size : {40, 200, 640, 1600, 0}) session->requestViewer(size, size);
        QTest::qWait(250);
        QCOMPARE(session->vectorSourceAt(0), source);
        QCOMPARE(provider->materializations.load(), reads);
        const auto snapshot = model->data(model->index(0), model->roleNames().key("visualSnapshot")).toMap();
        QVERIFY(snapshot.value("isVector").toBool());
        QVERIFY(snapshot.value("imageIdUrl").toString().isEmpty());
        QCOMPARE(snapshot.value("vectorState").toString(), QString("ready"));
        if (remote) QCOMPARE(reads, 1);
        runtime->shutdown();
    }

    void invalidVectorRestoresFileAndChangedRevisionRetries() {
        QTemporaryDir directory;
        const QString path = directory.filePath("bad.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg broken");
        file.close();
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("bad-vector");
        QVariantMap row = entry("bad", 0, "bad.svg", true);
        row["localPath"] = path;
        row["size"] = QFileInfo(path).size();
        QVERIFY(session->applyExternalCatalog({row}, 1));
        session->setViewerOpen(true);
        session->requestViewer(300, 200);
        QTRY_VERIFY_WITH_TIMEOUT(session->viewerDecodeFailedAt(0), 5000);
        auto *model = qobject_cast<ZoinGallery::ExternalCatalogModel *>(session->model());
        const auto snapshot = model->data(model->index(0), model->roleNames().key("visualSnapshot")).toMap();
        QVERIFY(!snapshot.value("isImage").toBool());
        QVERIFY(session->vectorSourceAt(0).isEmpty());
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"16\"><rect width=\"32\" height=\"16\" fill=\"green\"/></svg>");
        file.close();
        row["size"] = QFileInfo(path).size();
        row["mtimeNs"] = qint64(1000000000);
        QVERIFY(session->applyExternalCatalog({row}, 2));
        QVERIFY(!session->viewerDecodeFailedAt(0));
        session->requestViewer(300, 200);
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        runtime->shutdown();
    }

    void localVectorFailureIsSkippedByNavigation() {
        QTemporaryDir directory;
        for (const QString &name : {"a.svg", "b.svg", "c.svg"}) {
            QFile file(directory.filePath(name));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(name == "b.svg" ? QByteArray("<svg broken")
                : QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\"/></svg>"));
        }
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createSession("local-vector-skip");
        QVERIFY(session->cd(directory.path()) >= 0);
        QTRY_COMPARE(session->model()->rowCount(), 3);
        session->setCurrentIndex(0);
        session->setViewerOpen(true);
        session->requestViewer(300, 200);
        QTRY_VERIFY_WITH_TIMEOUT(session->viewerDecodeFailedAt(1), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        QCOMPARE(session->adjacentImageIndex(0, 1), 2);
        QCOMPARE(session->adjacentImageIndex(2, -1), 0);
        QVERIFY(session->vectorSourceAt(1).isEmpty());
        runtime->shutdown();
    }

    void vectorPrefetchCountsSuccessesAcrossFailures() {
        QTemporaryDir directory;
        QVariantList rows;
        for (int i = 0; i < 25; ++i) {
            const bool failed = i == 11 || i == 13 || i == 14;
            const bool bitmap = i % 2 == 0;
            const QString name = QString::number(i) + (bitmap ? ".png" : ".svg");
            const QString path = directory.filePath(name);
            if (bitmap) {
                QImage image(80, 40, QImage::Format_RGB32);
                image.fill(Qt::blue);
                QVERIFY(image.save(path));
            } else {
                QFile file(path);
                QVERIFY(file.open(QIODevice::WriteOnly));
                file.write(failed ? QByteArray("<svg broken") : QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\"/></svg>"));
            }
            auto row = entry(QString::number(i), i, name, true);
            row["localPath"] = path;
            row["size"] = QFileInfo(path).size();
            rows.append(row);
        }
        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("vector-mixed-prefetch");
        QVERIFY(session->applyExternalCatalog(rows, 1));
        session->setCurrentIndex(12);
        session->setViewerOpen(true);
        session->requestViewer(160, 80);
        const auto countReady = [&] {
            int count = 0;
            for (int i = 0; i < 25; ++i)
                count += !session->viewerSourcesAt(i).isEmpty();
            return count;
        };
        QTRY_VERIFY_WITH_TIMEOUT(countReady() >= 16, 5000);
        QVERIFY(session->viewerDecodeFailedAt(11));
        QVERIFY(session->viewerDecodeFailedAt(13));
        QCOMPARE(session->adjacentViewableIndex(12, 1), 14);
        QCOMPARE(session->adjacentViewableIndex(12, -1), 10);
        runtime->shutdown();
    }

    void vectorPreparedDirectoryRetirementDoesNotRemoveFilesOnCaller() {
        QThreadPool executor;
        executor.setMaxThreadCount(1);
        QSemaphore entered;
        QSemaphore resume;
        auto finish = qScopeGuard([&] { resume.release(); executor.waitForDone(); });
        executor.start([&] { entered.release(); resume.acquire(); });
        QVERIFY(entered.tryAcquire(1, 3000));
        auto directory = ZoinGallery::Internal::createVectorSourceDirectory(&executor);
        QVERIFY(directory->isValid());
        const QString path = directory->path();
        const QString asset = directory->filePath("Prepared.qml");
        QFile file(asset);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write("Item {}"), qint64(7));
        file.close();
        auto pin = directory;
        directory.clear();
        QVERIFY(QFile::exists(asset));
        pin.clear();
        const bool retainedUntilWorkerRuns = QFile::exists(asset);
        resume.release();
        executor.waitForDone();
        finish.dismiss();
        QVERIFY2(retainedUntilWorkerRuns,
                 "Last-reference release must queue file removal, not perform GUI-thread I/O");
        QVERIFY(!QFile::exists(path));
    }

    void vectorPreparedDirectoryCleanupDrainsAtExecutorShutdown() {
        QString path;
        {
            QThreadPool executor;
            executor.setMaxThreadCount(1);
            auto directory = ZoinGallery::Internal::createVectorSourceDirectory(&executor);
            QVERIFY(directory->isValid());
            path = directory->path();
            directory.clear();
        }
        QVERIFY(!QFile::exists(path));
    }

    void vectorSourceRetirementPreservesIndependentFilePins() {
        QTemporaryDir directory;
        QFile svg(directory.filePath("retirement.svg"));
        QVERIFY(svg.open(QIODevice::WriteOnly));
        svg.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\"/></svg>");
        svg.close();
        ImageInfo info;
        info.path = svg.fileName();
        auto source = acquireVectorSource(info, {});
        QVERIFY(source);
        const QString prepared = source->componentUrl.toLocalFile();
        auto files = source->preparedFiles;
        QWeakPointer<VectorSource> weak = source;
        source.clear();
        QVERIFY(weak.isNull());
        QVERIFY(QFile::exists(prepared));
        files.clear();
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(prepared), 5000);
    }

    void vectorSurfacePinsRevisionAndIgnoresStaleFailures() {
        QTemporaryDir directory;
        const QString path = directory.filePath("pin.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\"/></svg>");
        file.close();
        ImageInfo info;
        info.path = path;
        auto source = acquireVectorSource(info, {});
        QVERIFY(source);
        const QString preparedPath = source->componentUrl.toLocalFile();
        QVERIFY(QFile::exists(preparedPath));
        QCOMPARE(acquireVectorSource(info, {}), source);
        QWeakPointer<VectorSource> weak = source.toWeakRef();
        VectorSourcePin pin;
        pin.setSource(source->url);
        source.clear();
        QVERIFY(!weak.isNull());
        pin.setSource({});
        QVERIFY(weak.isNull());
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(preparedPath), 5000);

        QQmlEngine engine;
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("vector-scene-failure");
        auto row = entry("svg", 0, "pin.svg", true);
        row["localPath"] = path;
        row["size"] = QFileInfo(path).size();
        QVERIFY(session->applyExternalCatalog({row}, 1));
        session->setViewerOpen(true);
        session->requestViewer(300, 200);
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        const auto current = session->vectorSourceAt(0);
        session->reportVectorFailure(0, QUrl("file:///stale.svg"));
        QCOMPARE(session->vectorSourceAt(0), current);
        session->reportVectorFailure(0, current);
        QVERIFY(session->viewerDecodeFailedAt(0));
        QVERIFY(session->vectorSourceAt(0).isEmpty());
        runtime->shutdown();
    }

    void canceledVectorNeverPublishes() {
        ImageDecodeRequest request;
        request.info.path = "not-read.svg";
        ImageReadRunner runner(request, {});
        QSignalSpy ready(&runner, &ImageReadRunner::imageReadReady);
        QSignalSpy failed(&runner, &ImageReadRunner::imageReadFailed);
        runner.sourceCancellation()->cancel();
        runner.run();
        QCOMPARE(ready.count(), 0);
        QCOMPARE(failed.count(), 0);
    }

    void vectorViewerSwapNeverExposesBackground_data() {
        QTest::addColumn<bool>("catalog");
        QTest::newRow("viewport") << false;
        QTest::newRow("catalog-viewer") << true;
    }

    void vectorViewerSwapNeverExposesBackground() {
        QFETCH(bool, catalog);
        QTemporaryDir directory;
        for (const QString &color : {"red", "blue"}) {
            QFile file(directory.filePath(color + ".svg"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            QString geometry = color == "blue" ? "M0 0H80V80H0Z" : "M0 0H80V40H0Z";
            if (color == "blue") {
                // Exercise asynchronous preparation with many curves, without
                // 1000 coincident contours that also stall stock VectorImage's
                // intersection solver and outlive the test at shutdown.
                for (int i = 0; i < 1000; ++i)
                    geometry += QString(" M%1 %2c0.25 -0.5 0.75 0.5 1 0c-0.25 0.75 -0.75 0.75 -1 0Z")
                        .arg(1 + (i % 32) * 2).arg(1 + (i / 32) * 2);
            }
            file.write(QString("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"%3\"><path d=\"%1\" fill=\"%2\"/></svg>").arg(geometry, color).arg(color == "blue" ? 80 : 40).toUtf8());
        }
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        engine.rootContext()->setContextProperty("vectorTestUrl", QUrl::fromLocalFile(directory.filePath("red.svg")));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("geometry-swap");
        QVariantList rows;
        for (const QString &color : {"red", "blue"}) {
            auto row = entry(color, rows.size(), color + ".svg", true);
            row["localPath"] = directory.filePath(color + ".svg");
            row["size"] = QFileInfo(row["localPath"].toString()).size();
            rows.append(row);
        }
        QVERIFY(session->applyExternalCatalog(rows, 1));
        session->setCurrentIndex(0);
        session->setViewerOpen(true);
        session->requestViewer(320, 160);
        QTRY_VERIFY(!session->vectorSourceAt(0).isEmpty());
        QTRY_VERIFY(!session->vectorSourceAt(1).isEmpty());
        engine.rootContext()->setContextProperty("vectorTestSession", session);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            FlickableZoomable { width: 320; height: 160;
                simpleSource: vectorTestUrl; simpleSourceIsVector: true;
                simpleSourceOriginalSize: Qt.size(80, 40);
                devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1 }
        )QML", QUrl("inline:VectorSwapTest.qml"));
        if (catalog) component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryViewer { width: 320; height: 160; session: vectorTestSession;
                devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1 }
        )QML", QUrl("inline:VectorCatalogSwapTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *rootItem = qobject_cast<QQuickItem *>(object.data());
        auto *viewport = catalog
            ? qobject_cast<QQuickItem *>(object->property("flickableArea").value<QObject *>())
            : rootItem;
        QVERIFY(viewport);
        QQuickWindow window;
        window.setColor(Qt::green);
        window.resize(320, 160);
        rootItem->setParentItem(window.contentItem());
        window.show();
        const auto colorAtCenter = [&] {
            const auto frame = window.grabWindow();
            return frame.pixelColor(frame.width() / 2, frame.height() / 2);
        };
        if (catalog) {
            QVERIFY(QMetaObject::invokeMethod(rootItem, "refreshCurrentSource",
                Q_ARG(QVariant, QVariant(true)), Q_ARG(QVariant, QVariant(true))));
        }
        QTRY_COMPARE(colorAtCenter(), QColor(Qt::red));
        if (qEnvironmentVariableIsSet("ZOIN_EXPECT_UPLOAD_GATE")) {
            const bool expected = qEnvironmentVariableIntValue("ZOIN_EXPECT_UPLOAD_GATE") != 0;
            const auto gates = viewport->findChildren<GalleryVectorUploadGate *>();
            QVERIFY(!gates.isEmpty());
            bool observed = false;
            for (auto *gate : gates) {
                if (gate->sourceKey().isEmpty() || !gate->isVisible()) continue;
                QVERIFY(gate->nativeKnown());
                QCOMPARE(gate->nativeAvailable(), expected);
                if (expected) QVERIFY(gate->nativeReady());
                observed = true;
            }
            QVERIFY(observed);
        }
        const QUrl blue = QUrl::fromLocalFile(directory.filePath("blue.svg"));
        const QUrl red = QUrl::fromLocalFile(directory.filePath("red.svg"));
        for (int swap = 0; swap < 4; ++swap) {
            QElapsedTimer swapClock;
            swapClock.start();
            qint64 firstCompleteFrameMs = -1;
            const auto targetColor = QColor(swap % 2 == 0 ? Qt::blue : Qt::red);
            const QSizeF oldSize = viewport->property("originalSize").toSizeF();
            if (catalog) {
                QVERIFY(QMetaObject::invokeMethod(rootItem, "setPresentedIndex",
                    Q_ARG(QVariant, QVariant(swap % 2 == 0 ? 1 : 0)),
                    Q_ARG(QVariant, QVariant(false))));
            } else {
                QVERIFY(QMetaObject::invokeMethod(viewport, "setVectorImage",
                    Q_ARG(QVariant, QVariant(swap % 2 == 0 ? blue : red)),
                    Q_ARG(QVariant, QVariant(QSize(80, swap % 2 == 0 ? 80 : 40))),
                    Q_ARG(QVariant, QVariant(swap))));
            }
            // Geometry belongs to the displayed scene until its replacement is ready.
            if (!viewport->property("imageTextureReady").toBool())
                QCOMPARE(viewport->property("originalSize").toSizeF(), oldSize);
            for (int frame = 0; frame < 12; ++frame) {
                const QColor color = colorAtCenter();
                if (color == targetColor && firstCompleteFrameMs < 0)
                    firstCompleteFrameMs = swapClock.elapsed();
                QVERIFY2(color == QColor(Qt::red) || color == QColor(Qt::blue),
                         qPrintable(QString("Blank SVG swap frame %1: %2").arg(frame).arg(color.name())));
                QTest::qWait(1);
            }
            QTRY_COMPARE(colorAtCenter(), targetColor);
            if (firstCompleteFrameMs < 0) firstCompleteFrameMs = swapClock.elapsed();
            qInfo() << "SVG swap request to first target frame" << firstCompleteFrameMs << "ms"
                    << "catalog" << catalog << "swap" << swap;
        }
        if (catalog) {
            QVERIFY(QMetaObject::invokeMethod(rootItem, "setPresentedIndex",
                Q_ARG(QVariant, QVariant(1)), Q_ARG(QVariant, QVariant(false))));
            QVERIFY(QMetaObject::invokeMethod(rootItem, "setPresentedIndex",
                Q_ARG(QVariant, QVariant(0)), Q_ARG(QVariant, QVariant(false))));
        } else {
            viewport->setProperty("simpleSource", blue);
            viewport->setProperty("simpleSource", red);
        }
        for (int frame = 0; frame < 12; ++frame) {
            QCOMPARE(colorAtCenter(), QColor(Qt::red));
            QTest::qWait(1);
        }
        const qreal dpr = window.devicePixelRatio();
        for (auto *leaf : viewport->findChildren<QQuickItem *>("galleryVectorSurface")) {
            if (!leaf->isVisible()) continue;
            const QPointF origin = leaf->mapToScene(QPointF());
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001);
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        QVERIFY(window.grabWindow().save(catalog ? "artifacts/vector-catalog-swap-175.png" : "artifacts/vector-swap-175.png"));
        runtime->shutdown();
    }

    void entryVisualFactoriesAreSharedWithoutCapturingRows() {
#ifndef Q_MOC_RUN
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::GalleryRuntime::install(&engine);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 336; height: 128
                property alias first: first
                property alias second: second
                property alias panel: panel
                property alias otherPanel: otherPanel
                GalleryPanel { id: panel; visible: false }
                GalleryPanel { id: otherPanel; visible: false }
                GalleryEntryDelegateBase {
                    id: first; panelRoot: panel; viewIndex: 0; sourceIndex: 0
                    width: 160; height: 120
                }
                GalleryEntryDelegateBase {
                    id: second; panelRoot: panel; viewIndex: 1; sourceIndex: 1
                    x: 168; width: 160; height: 120
                }
            }
        )QML", QUrl("inline:SharedEntryVisualFactories.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        auto *panel = root->property("panel").value<QObject *>();
        auto *otherPanel = root->property("otherPanel").value<QObject *>();
        auto *first = qobject_cast<GalleryDelegateItem *>(root->property("first").value<QObject *>());
        auto *second = qobject_cast<GalleryDelegateItem *>(root->property("second").value<QObject *>());
        QVERIFY(panel && otherPanel && first && second);
        auto *factories = panel->property("entryVisualFactories").value<QObject *>();
        QVERIFY2(factories, "Every row currently owns its own factories instead of sharing panel factories");
        QVERIFY(factories != otherPanel->property("entryVisualFactories").value<QObject *>());
        QVariantMap row{{"valid", true}, {"entryId", "first"}, {"text", "first.txt"}};
        first->setVisualRow(row);
        row["entryId"] = "second";
        row["text"] = "second.txt";
        second->setVisualRow(row);
        QQuickWindow window;
        window.resize(336, 128);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QQuickItem *firstHost = nullptr;
        QQuickItem *secondHost = nullptr;
        QTRY_VERIFY((firstHost = first->findChild<QQuickItem *>("galleryEntryModeHost-0")));
        QTRY_VERIFY((secondHost = second->findChild<QQuickItem *>("galleryEntryModeHost-1")));
        QObject *secondVisual = nullptr;
        QTRY_VERIFY((secondVisual = secondHost->property("item").value<QObject *>()));
        QPointer<QObject> retainedSecondVisual(secondVisual);
        const QStringList modes{"masonry", "columns", "details", "grid", "icons"};
        for (int mode = 0; mode < modes.size(); ++mode) {
            first->setPresentationMode(mode);
            QObject *visual = nullptr;
            QTRY_VERIFY((visual = firstHost->property("item").value<QObject *>()));
            QCOMPARE(firstHost->property("sourceComponent").value<QObject *>(),
                     factories->property(qPrintable(modes[mode])).value<QObject *>());
            QTRY_COMPARE(visual->property("entry").value<QObject *>(), first);
            QCOMPARE(secondHost->property("item").value<QObject *>(), retainedSecondVisual.data());
            QCOMPARE(secondVisual->property("entry").value<QObject *>(), second);
        }
        QCOMPARE(first->findChildren<QQmlComponent *>(QString(), Qt::FindDirectChildrenOnly).size(), 0);
        auto *folderHost = first->findChild<QQuickItem *>("galleryEntryFolderHost-0");
        QVERIFY(folderHost);
        QCOMPARE(folderHost->property("sourceComponent").value<QObject *>(),
                 factories->property("folder").value<QObject *>());
        row["entryId"] = "replacement";
        row["text"] = "replacement.txt";
        first->setVisualRow(row);
        QCOMPARE(QQmlProperty::read(firstHost->property("item").value<QObject *>(), "entry.displayName").toString(),
                 QString("replacement.txt"));
        QCOMPARE(QQmlProperty::read(secondVisual, "entry.displayName").toString(), QString("second.txt"));
        QPointer<QObject> retainedFactory(factories);
        delete first;
        QVERIFY(retainedFactory);
        QCOMPARE(secondVisual->property("entry").value<QObject *>(), second);
        root->setParentItem(nullptr);
        object.reset();
        QVERIFY(retainedFactory.isNull());
#endif
    }

    void thumbnailReplacementStagesWithoutBlankingReadyItem() {
#ifndef Q_MOC_RUN
        QTest::failOnWarning(QRegularExpression(QStringLiteral(".*TypeError.*")));
        QQmlIncubationController incubation;
        QQmlEngine engine;
        engine.setIncubationController(&incubation);
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        QVERIFY(ZoinGallery::GalleryRuntime::install(&engine, options));
        QQmlComponent hostComponent(&engine);
        hostComponent.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryPreviewVisualHost {
                preview: null; x: 8; y: 8; width: 80; height: 40
                asynchronous: false
            }
        )QML", QUrl("inline:StagedThumbnailHost.qml"));
        QTRY_VERIFY(hostComponent.status() != QQmlComponent::Loading);
        QVERIFY2(hostComponent.isReady(), qPrintable(hostComponent.errorString()));
        QScopedPointer<QObject> object(hostComponent.create());
        auto *host = qobject_cast<QQuickItem *>(object.data());
        QVERIFY2(host, qPrintable(hostComponent.errorString()));
        QQmlComponent first(&engine), second(&engine), third(&engine);
        first.setData("import QtQuick; Rectangle { objectName: 'first'; color: 'red'; property var owner: parent.preview }", QUrl("inline:StagedFirst.qml"));
        second.setData("import QtQuick; Rectangle { objectName: 'second'; color: 'lime'; Repeater { model: 4096; Item {} } }", QUrl("inline:StagedSecond.qml"));
        third.setData("import QtQuick; Rectangle { objectName: 'third'; color: 'blue' }", QUrl("inline:StagedThird.qml"));
        QTRY_VERIFY(first.isReady() && second.isReady() && third.isReady());
        QVERIFY(host->setProperty("sourceComponent", QVariant::fromValue(&first)));
        auto loadedItem = [&]() { return qvariant_cast<QQuickItem *>(host->property("item")); };
        QPointer<QQuickItem> original = loadedItem();
        QVERIFY(original);
        QCOMPARE(original->objectName(), QStringLiteral("first"));
        QQuickWindow window;
        window.resize(112, 72);
        host->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QSignalSpy swapped(&window, &QQuickWindow::frameSwapped);
        auto settle = [&]() {
            for (int frame=0; frame<3; ++frame) {
                const int before = swapped.count(); window.update();
                QTRY_VERIFY(swapped.count() > before);
            }
        };
        settle();
        QVERIFY(host->setProperty("asynchronous", true));
        QVERIFY(host->setProperty("sourceComponent", QVariant::fromValue(&second)));
        QCOMPARE(loadedItem(), original.data());
        QCOMPARE(host->property("status").toInt(), 2);
        QVERIFY(incubation.incubatingObjectCount() > 0);
        std::atomic<bool> continueIncubation = true;
        const auto attached = connect(host, &QQuickItem::childrenChanged, &engine, [&] {
            if (host->childItems().size() > 1) continueIncubation = false;
        });
        incubation.incubateWhile(&continueIncubation, 100);
        disconnect(attached);
        QVERIFY(!continueIncubation);
        QVERIFY(incubation.incubatingObjectCount() > 0);
        QCOMPARE(loadedItem(), original.data());
        host->setWidth(88);
        QCOMPARE(original->width(), 88.0);
        for (auto *child : host->childItems()) QCOMPARE(child->width(), 88.0);
        host->setWidth(80);
        settle();
        const qreal dpr = window.devicePixelRatio();
        if (qEnvironmentVariableIsSet("ZOIN_EXPECT_TEST_DPR"))
            QCOMPARE(dpr, qEnvironmentVariable("ZOIN_EXPECT_TEST_DPR").toDouble());
        QImage before = window.grabWindow();
        QVERIFY(!before.isNull());
        QCOMPARE(before.pixelColor(qRound(48*dpr), qRound(28*dpr)), QColor(Qt::red));
        before.save(QStringLiteral("D:/Code/f4-zoin/artifacts/staged-thumbnail-before-%1.png").arg(qEnvironmentVariable("QSG_RHI_BACKEND")));
        // Cancel a queued replacement before any incubation work is admitted.
        QVERIFY(host->setProperty("sourceComponent", QVariant::fromValue(&third)));
        QCOMPARE(loadedItem(), original.data());
        for (int i=0; i<100 && incubation.incubatingObjectCount(); ++i) incubation.incubateFor(1);
        QTRY_VERIFY(loadedItem() && loadedItem() != original);
        QCOMPARE(loadedItem()->objectName(), QStringLiteral("third"));
        settle();
        auto *leaf = loadedItem();
        const QPointF origin = leaf->mapToItem(window.contentItem(), QPointF());
        QCOMPARE(origin.x()*dpr, std::round(origin.x()*dpr));
        QCOMPARE(origin.y()*dpr, std::round(origin.y()*dpr));
        QCOMPARE(leaf->mapToItem(window.contentItem(), QPointF(1,0))-origin, QPointF(1,0));
        QCOMPARE(leaf->mapToItem(window.contentItem(), QPointF(0,1))-origin, QPointF(0,1));
        QImage after = window.grabWindow();
        QVERIFY(!after.isNull());
        QCOMPARE(after.pixelColor(qRound(48*dpr), qRound(28*dpr)), QColor(Qt::blue));
        after.save(QStringLiteral("D:/Code/f4-zoin/artifacts/staged-thumbnail-after-%1.png").arg(qEnvironmentVariable("QSG_RHI_BACKEND")));
        QVERIFY(host->setProperty("sourceComponent", QVariant::fromValue(&second)));
        QVERIFY(incubation.incubatingObjectCount() > 0);
        QVERIFY(host->setProperty("active", false));
        QVERIFY(!loadedItem());
        QCOMPARE(incubation.incubatingObjectCount(), 0);
        QVERIFY(host->setProperty("active", true));
        QVERIFY(incubation.incubatingObjectCount() > 0);
        object.reset();
        QCOMPARE(incubation.incubatingObjectCount(), 0);
        // A consumer can close its row immediately on successful publication.
        QScopedPointer<QObject> closing(hostComponent.create());
        auto *closingHost = qobject_cast<GalleryComponentHost *>(closing.data());
        QVERIFY(closingHost);
        connect(closingHost, &GalleryComponentHost::loaded, &engine, [&] { closing.reset(); });
        closingHost->setSourceComponent(&first);
        QVERIFY(!closing);
        QCOMPARE(incubation.incubatingObjectCount(), 0);
        QQmlComponent unsupported(&engine);
        unsupported.setData("import QtQml; QtObject { objectName: 'unsupported-renderer' }", QUrl("inline:UnsupportedRenderer.qml"));
        QTRY_VERIFY(unsupported.isReady());
        QScopedPointer<QObject> rejecting(hostComponent.create());
        auto *rejectingHost = qobject_cast<GalleryComponentHost *>(rejecting.data());
        QVERIFY(rejectingHost);
        rejectingHost->setSourceComponent(&unsupported);
        QCOMPARE(rejectingHost->status(), 3);
        QVERIFY(!rejectingHost->item());
        QVERIFY(!rejectingHost->findChild<QObject *>(QStringLiteral("unsupported-renderer")));
#endif
    }

    void thumbnailFactoriesAreSharedWithoutCapturingPreviews() {
#ifndef Q_MOC_RUN
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage pixels(80, 40, QImage::Format_RGB32);
        pixels.fill(Qt::red);
        const QString firstPath = directory.filePath("first.png");
        const QString replacementPath = directory.filePath("replacement.png");
        QVERIFY(pixels.save(firstPath));
        pixels.fill(Qt::blue);
        QVERIFY(pixels.save(replacementPath));
        const QString vectorPath = directory.filePath("vector.svg");
        QFile vectorFile(vectorPath);
        QVERIFY(vectorFile.open(QIODevice::WriteOnly));
        vectorFile.write("<svg xmlns='http://www.w3.org/2000/svg' width='80' height='40'><path fill='red' d='M0 0H80V40H0Z'/></svg>");
        vectorFile.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("shared-thumbnail-factories");
        QVERIFY(session);
        engine.rootContext()->setContextProperty("factoryTestSession", session);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 336; height: 128
                property alias first: first
                property alias second: second
                property alias panel: panel
                GalleryPanel { id: panel; width: 640; height: 360; visible: false; session: factoryTestSession }
                GalleryEntryDelegateBase {
                    id: first; panelRoot: panel; viewIndex: 0; sourceIndex: 0
                    width: 160; height: 120; masonryGeometryReady: true
                }
                GalleryEntryDelegateBase {
                    id: second; panelRoot: panel; viewIndex: 1; sourceIndex: 1
                    x: 168; width: 160; height: 120; masonryGeometryReady: true
                }
            }
        )QML", QUrl("inline:SharedThumbnailFactories.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(root);
        auto *first = qobject_cast<GalleryDelegateItem *>(root->property("first").value<QObject *>());
        auto *second = qobject_cast<GalleryDelegateItem *>(root->property("second").value<QObject *>());
        QVERIFY(root && first && second);
        const QUrl imageUrl = QUrl::fromLocalFile(firstPath);
        QVariantMap row{{"valid", true}, {"entryId", "first"}, {"text", "first.png"},
            {"isImage", true}, {"imageDimensionsKnown", true}, {"imageIdUrl", imageUrl.toString()}};
        first->setVisualRow(row);
        row["entryId"] = "second";
        row["text"] = "second.png";
        second->setVisualRow(row);
        QQuickWindow window;
        window.resize(336, 128);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const qreal dpr = window.devicePixelRatio();
        if (qEnvironmentVariableIsSet("ZOIN_EXPECT_TEST_DPR"))
            QCOMPARE(dpr, qEnvironmentVariable("ZOIN_EXPECT_TEST_DPR").toDouble());
        root->property("panel").value<QObject *>()->setProperty("devicePixelRatio", dpr);
        QSignalSpy renderedFrames(&window, &QQuickWindow::frameSwapped);
        const auto contentHost = [](GalleryDelegateItem *entry) -> QQuickItem * {
            for (auto *item : entry->findChildren<QQuickItem *>())
                if (item->property("sourceColorIconNeeded").isValid()
                    && item->property("markerNeeded").isValid()) return item;
            return nullptr;
        };
        QQuickItem *firstHost = nullptr, *secondHost = nullptr;
        QTRY_VERIFY((firstHost = contentHost(first)));
        QTRY_VERIFY((secondHost = contentHost(second)));
        auto *panel = root->property("panel").value<QObject *>();
        auto *factories = panel->property("entryVisualFactories").value<QObject *>();
        QVERIFY(factories);
        const auto verifyLeaf = [&](QQuickItem *leaf) {
            QVERIFY(leaf && leaf->width() > 0 && leaf->height() > 0);
            const QPointF origin = leaf->mapToItem(window.contentItem(), QPointF());
            for (qreal coordinate : {origin.x(), origin.y()})
                QVERIFY2(qAbs(coordinate * dpr - qRound(coordinate * dpr)) < .001,
                    qPrintable(QString("%1 physical coordinate %2").arg(leaf->objectName())
                        .arg(coordinate * dpr, 0, 'f', 6)));
            QCOMPARE(leaf->mapToItem(window.contentItem(), {1, 0}) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(window.contentItem(), {0, 1}) - origin, QPointF(0, 1));
        };
        for (int mode = 0; mode < 5; ++mode) {
            first->setPresentationMode(mode);
            second->setPresentationMode(mode);
            QObject *a = nullptr, *b = nullptr;
            QTRY_VERIFY((a = firstHost->property("item").value<QObject *>())
                && a->property("imageSource").toUrl() == imageUrl);
            QTRY_VERIFY((b = secondHost->property("item").value<QObject *>())
                && b->property("imageSource").toUrl() == imageUrl);
            QVERIFY(a != b);
            if (mode == 0)
                QCOMPARE(firstHost->property("sourceComponent").value<QObject *>(),
                         secondHost->property("sourceComponent").value<QObject *>());
            auto *expected = factories->property(mode == 0 || mode == 3
                ? "shaderThumbnail" : "compactThumbnail").value<QObject *>();
            QVERIFY(expected);
            QTRY_COMPARE(firstHost->property("sourceComponent").value<QObject *>(), expected);
            QTRY_COMPARE(secondHost->property("sourceComponent").value<QObject *>(), expected);
            QTRY_VERIFY((a = firstHost->property("item").value<QObject *>())
                && a->property("imageSource").toUrl() == imageUrl);
            QTRY_VERIFY((b = secondHost->property("item").value<QObject *>())
                && b->property("imageSource").toUrl() == imageUrl);
            QCOMPARE(a->property("entry").value<QObject *>(), first);
            QCOMPARE(b->property("entry").value<QObject *>(), second);
            QTRY_COMPARE(a->property("sourceStatus").toInt(), 1);
            QTRY_COMPARE(b->property("sourceStatus").toInt(), 1);
            for (int frame = 0; frame < 3; ++frame) {
                const int before = renderedFrames.size();
                window.update();
                QTRY_VERIFY(renderedFrames.size() > before);
            }
            for (auto *entry : {first, second}) {
                auto *leaf = entry->findChild<QQuickItem *>(
                    QString(mode == 0 || mode == 3 ? "galleryThumbnailShader-%1"
                                                   : "galleryThumbnailImage-%1").arg(entry->viewIndex()));
                QVERIFY(leaf);
                verifyLeaf(leaf);
            }
            const QImage capture = window.grabWindow();
            QVERIFY(!capture.isNull());
            QVERIFY(capture.save(QString("artifacts/shared-thumbnail-mode-%1-%2.png")
                .arg(mode).arg(qEnvironmentVariable("QSG_RHI_BACKEND", "default"))));
        }
        row["entryId"] = "first-replacement";
        row["text"] = "replacement.png";
        row["imageIdUrl"] = QUrl::fromLocalFile(replacementPath).toString();
        first->setVisualRow(row);
        auto *secondVisual = secondHost->property("item").value<QObject *>();
        QTRY_COMPARE(firstHost->property("item").value<QObject *>()->property("imageSource").toUrl(),
                     QUrl::fromLocalFile(replacementPath));
        QCOMPARE(secondHost->property("item").value<QObject *>(), secondVisual);
        QCOMPARE(secondVisual->property("imageSource").toUrl(), imageUrl);
        row["isVector"] = true;
        row["vectorSource"] = QUrl::fromLocalFile(vectorPath).toString();
        first->setVisualRow(row);
        row["entryId"] = "second";
        row["text"] = "second.svg";
        second->setVisualRow(row);
        auto *vectorFactory = factories->property("vectorThumbnail").value<QObject *>();
        QVERIFY(vectorFactory);
        QTRY_COMPARE(firstHost->property("sourceComponent").value<QObject *>(), vectorFactory);
        QTRY_COMPARE(secondHost->property("sourceComponent").value<QObject *>(), vectorFactory);
        auto *a = firstHost->property("item").value<QObject *>();
        auto *b = secondHost->property("item").value<QObject *>();
        QVERIFY(a && b && a != b);
        QCOMPARE(a->property("preview").value<QObject *>(), firstHost->parentItem());
        QCOMPARE(b->property("preview").value<QObject *>(), secondHost->parentItem());
        QPointer<QObject> retainedFactory(vectorFactory);
        delete first;
        QVERIFY(retainedFactory);
        QCOMPARE(QQmlProperty::read(b, "preview.entry.displayName").toString(), QString("second.svg"));
        root->setParentItem(nullptr);
        object.reset();
        QVERIFY(retainedFactory.isNull());
        runtime->shutdown();
#endif
    }

    void sourceColorFactoryUsesNativeStagingWithoutMovingItsLeaf() {
#ifndef Q_MOC_RUN
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QImage pixels(80, 40, QImage::Format_RGB32);
        pixels.fill(Qt::red);
        const QString iconPath = directory.filePath("source-color.png");
        QVERIFY(pixels.save(iconPath));
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QVERIFY(runtime);
        auto *session = runtime->createExternalSession("native-source-color-staging");
        QVERIFY(session);
        engine.rootContext()->setContextProperty("stagingTestSession", session);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 176; height: 128
                property alias entry: entry
                property alias panel: panel
                GalleryPanel { id: panel; width: 640; height: 360; visible: false; session: stagingTestSession }
                GalleryEntryDelegateBase {
                    id: entry; panelRoot: panel; viewIndex: 0; sourceIndex: 0
                    width: 160; height: 120; masonryGeometryReady: true
                }
            }
        )QML", QUrl("qrc:/staging-fixture/SourceColorFactory.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(root);
        auto *entry = qobject_cast<GalleryDelegateItem *>(root->property("entry").value<QObject *>());
        QVERIFY(entry);
        entry->setVisualRow({{"valid", true}, {"entryId", "source-color"}, {"text", "source-color.bin"},
            {"iconPath", QUrl::fromLocalFile(iconPath).toString()}});
        QQuickWindow window;
        window.resize(176, 128);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const auto dpr = window.devicePixelRatio();
        QCOMPARE(dpr, 1.75);
        root->property("panel").value<QObject *>()->setProperty("devicePixelRatio", dpr);
        for (int mode = 0; mode < 5; ++mode) {
            entry->setPresentationMode(mode);
            QQuickItem *leaf = nullptr;
            QTRY_VERIFY((leaf = entry->findChild<QQuickItem *>("gallerySourceColorIcon-0")));
            QTRY_COMPARE(leaf->property("status").toInt(), 1);
            QVERIFY(qobject_cast<GallerySceneItem *>(leaf->parentItem()));
            for (int frame = 0; frame < 3; ++frame) window.grabWindow();
            const auto origin = leaf->mapToItem(window.contentItem(), QPointF());
            for (const qreal coordinate : {origin.x(), origin.y()})
                QVERIFY2(qAbs(coordinate*dpr-qRound(coordinate*dpr)) < .001,
                    qPrintable(QString("%1 physical coordinate %2").arg(leaf->objectName())
                        .arg(coordinate*dpr, 0, 'f', 6)));
            QCOMPARE(leaf->mapToItem(window.contentItem(), {1, 0})-origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToItem(window.contentItem(), {0, 1})-origin, QPointF(0, 1));
            const auto rendered = window.grabWindow();
            QVERIFY(!rendered.isNull());
            const auto center = leaf->mapToItem(window.contentItem(), QPointF(leaf->width()/2, leaf->height()/2));
            QCOMPARE(rendered.pixelColor(qRound(center.x()*dpr), qRound(center.y()*dpr)), QColor(Qt::red));
            QVERIFY(rendered.save(QString("artifacts/source-color-staging-mode-%1-%2.png")
                .arg(mode).arg(qEnvironmentVariable("QSG_RHI_BACKEND", "default"))));
        }
        root->setParentItem(nullptr);
        object.reset();
        runtime->shutdown();
#endif
    }

    void layoutDebugZonesMaterializeOnlyWhenShown() {
#ifndef Q_MOC_RUN
        QQmlEngine engine;
        struct DebugUrlProbe final : QQmlAbstractUrlInterceptor {
            QQmlEngine &engine;
            int calls = 0;
            explicit DebugUrlProbe(QQmlEngine &engine) : engine(engine) {
                engine.addUrlInterceptor(this);
            }
            ~DebugUrlProbe() override { engine.removeUrlInterceptor(this); }
            QUrl intercept(const QUrl &url, DataType) override {
                if (QThread::currentThread() == engine.thread()
                    && url.path().endsWith("/GalleryLayoutDebugPaint.qml")) ++calls;
                return url;
            }
        } urlProbe(engine);
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::GalleryRuntime::install(&engine);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                id: root
                width: 160; height: 96
                property bool debugEnabled: false
                Item {
                    x: 0; y: 8; width: 48; height: 80
                    GalleryLayoutDebugZone { objectName: "testCellDebugZone"; zone: "cell"; visible: root.debugEnabled }
                }
                Item {
                    x: 56; y: 8; width: 48; height: 80
                    GalleryLayoutDebugZone { objectName: "testPreviewDebugZone"; zone: "preview"; color: "#447799"; visible: root.debugEnabled }
                }
                Item {
                    x: 112; y: 8; width: 48; height: 80
                    GalleryLayoutDebugZone { objectName: "testTextDebugZone"; visible: root.debugEnabled }
                }
            }
        )QML", QUrl("inline:LazyDebugZones.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        const auto pens = [root] {
            int count = 0;
            for (auto *child : root->findChildren<QObject *>())
                count += child->inherits("QQuickPen");
            return count;
        };
        QCOMPARE(pens(), 0);
        QCOMPARE(urlProbe.calls, 0);
        QQuickWindow window;
        window.resize(160, 96);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        root->setProperty("debugEnabled", true);
        QList<QPointer<QQuickItem>> paints;
        const qreal dpr = window.devicePixelRatio();
        if (qEnvironmentVariableIsSet("ZOIN_EXPECT_TEST_DPR"))
            QCOMPARE(dpr, qEnvironmentVariable("ZOIN_EXPECT_TEST_DPR").toDouble());
        for (const auto &name : {"testCellDebugZone", "testPreviewDebugZone", "testTextDebugZone"}) {
            QQuickItem *paint = nullptr;
            QTRY_VERIFY((paint = root->findChild<QQuickItem *>(QString::fromLatin1(name) + "Paint")));
            auto *zone = root->findChild<QQuickItem *>(QString::fromLatin1(name));
            QCOMPARE(paint->property("color"), zone->property("color"));
            QCOMPARE(QQmlProperty::read(paint, "border.color"), zone->property("borderColor"));
            const QPointF origin = paint->mapToScene({});
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001);
            QVERIFY(qAbs(paint->width() * dpr - qRound(paint->width() * dpr)) < .001);
            QVERIFY(qAbs(paint->height() * dpr - qRound(paint->height() * dpr)) < .001);
            QCOMPARE(paint->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(paint->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
            paints.append(paint);
        }
        QCOMPARE(pens(), 3);
        QVERIFY(urlProbe.calls >= 3);
        const QImage capture = window.grabWindow();
        QVERIFY(!capture.isNull());
        QCOMPARE(capture.pixelColor(qRound(80 * dpr), qRound(40 * dpr)), QColor("#447799"));
        QVERIFY(capture.save("lazy-layout-debug-175.png"));
        root->setProperty("debugEnabled", false);
        QTRY_COMPARE(pens(), 0);
        for (const auto &paint : paints) QTRY_VERIFY(paint.isNull());
        for (const auto &name : {"testCellDebugZone", "testPreviewDebugZone", "testTextDebugZone"})
            QVERIFY(root->findChild<QObject *>(name)->property("source").toUrl().isEmpty());
        urlProbe.calls = 0;
        root->setWidth(168);
        QCoreApplication::processEvents();
        QCOMPARE(urlProbe.calls, 0);
        root->setProperty("debugEnabled", true);
        QTRY_COMPARE(pens(), 3);
        QVERIFY(urlProbe.calls >= 3);
        root->setParentItem(nullptr);
#endif
    }

    void thumbnailDoesNotRequestHiddenFallback_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("masonry") << 0;
        QTest::newRow("columns") << 1;
        QTest::newRow("details") << 2;
        QTest::newRow("grid") << 3;
        QTest::newRow("icons") << 4;
    }

    void thumbnailDoesNotRequestHiddenFallback() {
        QFETCH(int, mode);
        QTemporaryDir directory;
        const QString photoPath = directory.filePath("photo.png");
        const QString iconPath = directory.filePath("icon.png");
        QImage image(80, 40, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(photoPath));
        image.fill(Qt::green);
        QVERIFY(image.save(iconPath));
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("hidden-fallback");
        engine.rootContext()->setContextProperty("fallbackTestSession", session);
        engine.rootContext()->setContextProperty("fallbackTestMode", mode);
        engine.rootContext()->setContextProperty("fallbackInitialRow", QVariantMap());
        CountingFallbackIconProvider icons(QUrl::fromLocalFile(iconPath));
        engine.rootContext()->setContextProperty("fallbackTestIcons", &icons);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 320; height: 240
                property alias slot: slot
                // Details derives the preview slot from the Name column.
                // A zero-width panel deliberately suppresses that slot.
                GalleryPanel {
                    id: panel
                    anchors.fill: parent
                    visible: false
                    session: fallbackTestSession
                    iconProvider: fallbackTestIcons
                }
                GalleryEntryDelegateBase {
                    id: slot; panelRoot: panel; viewIndex: 0; sourceIndex: 0
                    width: 160; height: 120; presentationMode: fallbackTestMode
                    masonryGeometryReady: true
                    visualRow: fallbackInitialRow
                }
            }
        )QML", QUrl("inline:HiddenFallbackRequests.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        auto *slot = qobject_cast<GalleryDelegateItem *>(root->property("slot").value<QObject *>());
        QVERIFY(slot);
        QQuickWindow window;
        window.resize(320, 240);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTest::qWait(30);
        icons.requests = 0;
        if (mode == 2)
            QVERIFY(slot->property("compactPreviewExtent").toReal() > 0);
        QVariantMap row{{"valid", true}, {"entryId", "photo"}, {"text", "photo.png"},
            {"iconKey", "file-image"}, {"isImage", true}, {"imageDimensionsKnown", true},
            {"imageIdUrl", QUrl::fromLocalFile(photoPath).toString()}};
        slot->setVisualRow(row);
        QQuickItem *pixels = nullptr;
        QTRY_VERIFY((pixels = slot->findChild<QQuickItem *>("galleryThumbnailImage-0")));
        QTRY_COMPARE(pixels->property("status").toInt(), 1);
        QQuickItem *icon = nullptr;
        QTRY_VERIFY((icon = slot->findChild<QQuickItem *>("galleryFallbackIcon-0")));
        QVERIFY2(icon->property("source").toUrl().isEmpty(),
                 qPrintable(QStringLiteral("Hidden fallback requested %1; provider calls %2")
                    .arg(icon->property("source").toUrl().toString())
                    .arg(icons.requests)));
        QCOMPARE(icons.requests, 0);
        session->setThumbnailsEnabled(false);
        QTRY_VERIFY(!icon->property("source").toUrl().isEmpty());
        QVERIFY(icons.requests > 0);
        QPointer<QQuickItem> retainedIcon(icon);
        session->setThumbnailsEnabled(true);
        QTRY_VERIFY(icon->property("source").toUrl().isEmpty());
        QCOMPARE(slot->findChild<QQuickItem *>("galleryFallbackIcon-0"), retainedIcon.data());
        row["imageIdUrl"] = QUrl::fromLocalFile(directory.filePath("missing.png")).toString();
        slot->setVisualRow(row);
        QTRY_COMPARE(pixels->property("status").toInt(), 3);
        QTRY_VERIFY(!icon->property("source").toUrl().isEmpty());
        root->setParentItem(nullptr);
        object.reset();
        // Metadata present at construction must avoid creating the unused
        // fallback primitive, in addition to suppressing provider requests.
        row["imageIdUrl"] = QUrl::fromLocalFile(photoPath).toString();
        engine.rootContext()->setContextProperty("fallbackInitialRow", row);
        icons.requests = 0;
        object.reset(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        root = qobject_cast<QQuickItem *>(object.data());
        slot = qobject_cast<GalleryDelegateItem *>(root->property("slot").value<QObject *>());
        root->setParentItem(window.contentItem());
        QTRY_VERIFY((pixels = slot->findChild<QQuickItem *>("galleryThumbnailImage-0")));
        QTRY_COMPARE(pixels->property("status").toInt(), 1);
        QVERIFY(!slot->findChild<QQuickItem *>("galleryFallbackIcon-0"));
        QCOMPARE(icons.requests, 0);
        root->setParentItem(nullptr);
        runtime->shutdown();
    }

    void recycledPreviewKeepsCompatibleLeaves() {
        QTemporaryDir directory;
        const QString redPath = directory.filePath("red.png");
        const QString bluePath = directory.filePath("blue.png");
        QImage image(80, 40, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(redPath));
        image.fill(Qt::blue);
        QVERIFY(image.save(bluePath));
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 320; height: 240
                property alias slot: slot
                GalleryPanel { id: panel; visible: false }
                GalleryEntryDelegateBase {
                    id: slot; panelRoot: panel; viewIndex: 0; sourceIndex: 0
                    width: 160; height: 40; presentationMode: 1
                }
            }
        )QML", QUrl("inline:RecycledPreviewTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        auto *slot = qobject_cast<GalleryDelegateItem *>(root->property("slot").value<QObject *>());
        QVERIFY(slot);
        QQuickWindow window;
        window.resize(320, 240);
        root->setParentItem(window.contentItem());
        window.show();
        QVariantMap row{{"valid", true}, {"entryId", "first"}, {"text", "first.txt"}, {"iconKey", "file"}};
        slot->setVisualRow(row);
        QQuickItem *icon = nullptr;
        QTRY_VERIFY((icon = slot->findChild<QQuickItem *>("galleryFallbackIcon-0")));
        QPointer<QQuickItem> originalIcon(icon);
        row["entryId"] = "second";
        row["text"] = "second.txt";
        slot->setVisualRow(row);
        QTest::qWait(10);
        QVERIFY2(originalIcon, "Identity reset must clear the source without destroying a compatible icon leaf");
        QCOMPARE(slot->findChild<QQuickItem *>("galleryFallbackIcon-0"), originalIcon.data());
        row["isImage"] = true;
        row["imageIdUrl"] = QUrl::fromLocalFile(redPath).toString();
        slot->setVisualRow(row);
        QQuickItem *pixels = nullptr;
        QTRY_VERIFY((pixels = slot->findChild<QQuickItem *>("galleryThumbnailImage-0")));
        QTRY_COMPARE(pixels->property("status").toInt(), 1);
        QPointer<QQuickItem> originalPixels(pixels);
        row["entryId"] = "third";
        row["imageIdUrl"] = QUrl::fromLocalFile(bluePath).toString();
        slot->setVisualRow(row);
        QTest::qWait(10);
        QVERIFY2(originalPixels, "Bitmap-to-bitmap recycling must preserve the preview leaf");
        QCOMPARE(slot->findChild<QQuickItem *>("galleryThumbnailImage-0"), originalPixels.data());
        QTRY_COMPARE(pixels->property("status").toInt(), 1);
        QCOMPARE(pixels->property("source").toUrl(), QUrl::fromLocalFile(bluePath));
        const auto bluePixels = [](const QImage &capture) {
            int count = 0;
            for (int y = 0; y < capture.height(); ++y)
                for (int x = 0; x < capture.width(); ++x)
                    count += capture.pixelColor(x, y) == QColor(Qt::blue);
            return count;
        };
        QTRY_VERIFY(bluePixels(window.grabWindow()) > 0);
        row["entryId"] = "missing";
        row["imageIdUrl"] = QUrl::fromLocalFile(directory.filePath("missing.png")).toString();
        slot->setVisualRow(row);
        QTRY_COMPARE(pixels->property("status").toInt(), 3); // Image.Error
        QVERIFY(!pixels->property("retainWhileLoading").toBool());
        QCOMPARE(bluePixels(window.grabWindow()), 0);
        QVERIFY(window.grabWindow().save("recycled-preview-cleared-175.png"));
        runtime->shutdown();
    }

    void recycledPreviewNeverLoadsVectorAsBitmap_data() {
        QTest::addColumn<int>("mode");
        QTest::newRow("masonry") << int(MasonryLayout::Masonry);
        QTest::newRow("compact") << int(MasonryLayout::Columns);
    }

    void recycledPreviewNeverLoadsVectorAsBitmap() {
        QFETCH(int, mode);
        QTemporaryDir directory;
        const QUrl photo = QUrl::fromLocalFile(directory.filePath("photo.png"));
        const QUrl vector = QUrl::fromLocalFile(directory.filePath("vector.svg"));
        QImage image(80, 40, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(photo.toLocalFile()));
        QFile svg(vector.toLocalFile());
        QVERIFY(svg.open(QIODevice::WriteOnly));
        svg.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><path d=\"M0 0H80V40H0Z\" fill=\"blue\"/></svg>");
        svg.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 320; height: 240
                property alias slot: slot
                GalleryPanel { id: panel; visible: false }
                GalleryInteractiveEntryDelegate {
                    id: slot; panelRoot: panel; viewIndex: 0; sourceIndex: 0
                    width: 160; height: 160; masonryGeometryReady: true
                }
            }
        )QML", QUrl("inline:RecycledVectorPreviewTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        auto *slot = qobject_cast<GalleryDelegateItem *>(root->property("slot").value<QObject *>());
        QVERIFY(slot);
        slot->setPresentationMode(mode);
        QQuickWindow window;
        window.resize(320, 240);
        root->setParentItem(window.contentItem());
        root->setX(13.2);
        slot->property("panelRoot").value<QObject *>()->setProperty(
            "devicePixelRatio", window.devicePixelRatio());
        window.show();
        QVariantMap row{{"valid", true}, {"entryId", "photo"}, {"text", "photo.png"},
                        {"isImage", true}, {"imageIdUrl", photo.toString()}};
        slot->setVisualRow(row);
        QQuickItem *pixels = nullptr;
        QTRY_VERIFY((pixels = slot->findChild<QQuickItem *>("galleryThumbnailImage-0")));
        QTRY_COMPARE(pixels->property("status").toInt(), 1);
        QSignalSpy sources(pixels, SIGNAL(sourceChanged(QUrl)));
        QVERIFY(sources.isValid());
        auto *preview = qobject_cast<QQuickItem *>(
            slot->property("previewContainerItem").value<QObject *>());
        QVERIFY(preview);
        // Raster Masonry surfaces already mask their own bounds. Additional
        // clip nodes split renderer batches; vector crops still need a clip.
        QCOMPARE(preview->clip(), mode != int(MasonryLayout::Masonry));
        QTRY_VERIFY(window.isExposed());
        auto *leaf = mode == int(MasonryLayout::Masonry)
            ? slot->findChild<QQuickItem *>("galleryThumbnailShader-0") : pixels;
        QVERIFY(leaf);
        qInfo() << "Recycled preview before next frame (physical)"
                << leaf->mapToScene(QPointF()) * window.devicePixelRatio();
        // Image.Ready may precede the GUI afterAnimating alignment flush.
        // Check the settled rendered frame, not the image-loader callback.
        QSignalSpy renderedFrames(&window, &QQuickWindow::frameSwapped);
        window.update();
        QTRY_VERIFY(!renderedFrames.isEmpty());
        const QPointF origin = leaf->mapToScene(QPointF());
        const qreal dpr = window.devicePixelRatio();
        QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01,
                 qPrintable(QString::number(origin.x() * dpr, 'g', 12)));
        QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01,
                 qPrintable(QString::number(origin.y() * dpr, 'g', 12)));
        QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        const QImage rendered = window.grabWindow();
        const QRectF bounds = leaf->mapRectToScene(leaf->boundingRect());
        int redPixels = 0;
        for (int y = 0; y < rendered.height(); ++y) {
            for (int x = 0; x < rendered.width(); ++x) {
                if (rendered.pixelColor(x, y) != QColor(Qt::red)) continue;
                ++redPixels;
                QVERIFY(bounds.adjusted(-1 / dpr, -1 / dpr, 1 / dpr, 1 / dpr)
                    .contains(QPointF((x + .5) / dpr, (y + .5) / dpr)));
            }
        }
        QVERIFY(redPixels > 1000);
        if (mode == int(MasonryLayout::Masonry))
            QVERIFY(rendered.save("masonry-unclipped-raster-175.png"));
        if (mode == int(MasonryLayout::Masonry)) {
            auto *actions = slot->findChild<QQuickItem *>("galleryEntryActions-0");
            QVERIFY(actions);
            slot->setSceneVisible(false);
            QVERIFY(!actions->isEnabled());
            slot->setViewSourceIndexes(-1, -1);
            QCOMPARE(pixels->property("source").toUrl(), QUrl{});
            QVERIFY(preview->isVisible());
            QVERIFY(!preview->property("sceneVisible").toBool());
            slot->setViewSourceIndexes(0, 0);
            slot->setSceneVisible(true);
            QCOMPARE(pixels->property("source").toUrl(), photo);
            QVERIFY(actions->isEnabled());
            sources.clear();
        }
        row["entryId"] = "vector";
        row["text"] = "vector.svg";
        row["imageIdUrl"] = "";
        row["isVector"] = true;
        row["vectorSource"] = vector.toString();
        slot->setVisualRow(row);
        QVERIFY(preview->clip());
        // Inspect synchronous source notifications before Qt.callLater replaces
        // the old renderer. A final vector-only scene misses this regression.
        for (const auto &change : sources)
            QVERIFY2(change.at(0).toUrl().isEmpty(),
                     qPrintable("Outgoing bitmap received " + change.at(0).toUrl().toString()));
        QTRY_VERIFY(root->findChild<QQuickItem *>("galleryVectorSurface"));
        row["entryId"] = "photo-again";
        row["text"] = "photo.png";
        row["isVector"] = false;
        row["vectorSource"] = "";
        row["imageIdUrl"] = photo.toString();
        slot->setVisualRow(row);
        QTRY_VERIFY((pixels = slot->findChild<QQuickItem *>("galleryThumbnailImage-0")));
        QTRY_COMPARE(pixels->property("source").toUrl(), photo);
        QTRY_COMPARE(pixels->property("status").toInt(), 1);
        QCOMPARE(preview->clip(), mode != int(MasonryLayout::Masonry));
        runtime->shutdown();
    }

    void vectorPanelSceneCacheReusesAndBoundsSurfaces() {
        QTemporaryDir directory;
        const auto source = [&](const QString &name, const QString &color) {
            const QString path = directory.filePath(name + ".svg");
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly)) return QUrl{};
            file.write(QString("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\" fill=\"%1\"/></svg>").arg(color).toUtf8());
            return QUrl::fromLocalFile(path);
        };
        const QUrl red = source("red", "red");
        const QUrl blue = source("blue", "blue");
        const QUrl green = source("green", "green");
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            Item {
                width: 320; height: 240
                property alias source: slot.source
                property alias status: slot.sourceStatus
                property alias surface: slot.surface
                property alias crop: slot.crop
                property alias checkerboard: slot.showCheckerboard
                property alias admissionEnabled: cache.enabled
                function invalidate() { cache.invalidate() }
                GalleryVectorSceneCache { id: cache; idleLimit: 1 }
                GalleryVectorPreview {
                    id: slot; x: 8; y: 8; width: 160; height: 80
                    sceneCache: cache
                    crop: true
                    showCheckerboard: true
                    devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1
                }
            }
        )QML", QUrl("inline:VectorCacheTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        QQuickWindow window;
        window.resize(320, 240);
        root->setParentItem(window.contentItem());
        window.show();
        root->setProperty("source", red);
        QTRY_COMPARE(root->property("status").toInt(), 1);
        QPointer<QObject> first = root->property("surface").value<QObject *>();
        QVERIFY(first);
        auto *leaf = first->findChild<QQuickItem *>("galleryVectorSurface");
        QVERIFY(leaf);
        const QImage redImage = window.grabWindow();
        auto *firstItem = qobject_cast<QQuickItem *>(first.data());
        QVERIFY(firstItem);
        const QSizeF cachedSize = firstItem->size();
        const qreal cachedDpr = firstItem->property("devicePixelRatio").toReal();
        QSignalSpy widthChanges(firstItem, &QQuickItem::widthChanged);
        QSignalSpy heightChanges(firstItem, &QQuickItem::heightChanged);
        root->setProperty("source", blue);
        QTRY_COMPARE(root->property("status").toInt(), 1);
        QPointer<QObject> second = root->property("surface").value<QObject *>();
        QVERIFY(second && second != first);
        QCOMPARE(firstItem->size(), cachedSize);
        QCOMPARE(firstItem->property("devicePixelRatio").toReal(), cachedDpr);
        QVERIFY(firstItem->property("crop").toBool());
        QVERIFY(firstItem->property("showCheckerboard").toBool());
        QCOMPARE(widthChanges.count(), 0);
        QCOMPARE(heightChanges.count(), 0);
        root->setProperty("source", red);
        QCOMPARE(root->property("surface").value<QObject *>(), first.data());
        QCOMPARE(root->property("status").toInt(), 1);
        QCOMPARE(first->findChild<QQuickItem *>("galleryVectorSurface"), leaf);
        QCOMPARE(window.grabWindow(), redImage);
        QCOMPARE(widthChanges.count(), 0);
        QCOMPARE(heightChanges.count(), 0);
        root->setProperty("crop", false);
        root->setProperty("checkerboard", false);
        QVERIFY(!firstItem->property("crop").toBool());
        QVERIFY(!firstItem->property("showCheckerboard").toBool());
        root->setProperty("crop", true);
        root->setProperty("checkerboard", true);
        const QPointF origin = leaf->mapToScene(QPointF());
        const qreal dpr = window.devicePixelRatio();
        QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001);
        QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001);
        QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        QVERIFY(redImage.save("vector-cache-reuse-175.png"));
        // Two idle scenes exceed the limit. The older blue revision is evicted.
        root->setProperty("source", green);
        QTRY_COMPARE(root->property("status").toInt(), 1);
        QTRY_VERIFY(second.isNull());
        QVERIFY(first);
        QVERIFY(QMetaObject::invokeMethod(root, "invalidate"));
        QTRY_VERIFY(first.isNull());
        // A consumer that disappears before admission must never build a scene.
        root->setProperty("source", QUrl{});
        root->setProperty("admissionEnabled", false);
        root->setProperty("source", red);
        QPointer<QObject> cancelled = root->property("surface").value<QObject *>();
        QVERIFY(cancelled);
        QCOMPARE(cancelled->property("source").toUrl(), QUrl{});
        root->setProperty("source", QUrl{});
        root->setProperty("admissionEnabled", true);
        QTRY_VERIFY(cancelled.isNull());
        // The same path with a changed revision must get a fresh scene.
        root->setProperty("source", red);
        QTRY_COMPARE(root->property("status").toInt(), 1);
        QPointer<QObject> oldRevision = root->property("surface").value<QObject *>();
        QUrl revised = red;
        revised.setQuery("revision=2");
        root->setProperty("source", revised);
        QTRY_COMPARE(root->property("status").toInt(), 1);
        QVERIFY(root->property("surface").value<QObject *>() != oldRevision.data());
        root->setProperty("source", QUrl{});
        QVERIFY(QMetaObject::invokeMethod(root, "invalidate"));
        ImageInfo info;
        info.path = red.toLocalFile();
        auto acquired = acquireVectorSource(info, {});
        QVERIFY(acquired);
        QWeakPointer<VectorSource> weak = acquired.toWeakRef();
        root->setProperty("admissionEnabled", false);
        root->setProperty("source", acquired->url);
        acquired.clear();
        QVERIFY(!weak.isNull()); // Pending admission pins the materialized revision.
        root->setProperty("source", QUrl{});
        QTRY_VERIFY(weak.isNull());
        root->setProperty("admissionEnabled", true);
        acquired = acquireVectorSource(info, {});
        weak = acquired.toWeakRef();
        root->setProperty("source", acquired->url);
        QTRY_COMPARE(root->property("status").toInt(), 1);
        acquired.clear();
        root->setProperty("source", QUrl{});
        QVERIFY(!weak.isNull()); // An idle reusable scene still needs its lease.
        QVERIFY(QMetaObject::invokeMethod(root, "invalidate"));
        QTRY_VERIFY(weak.isNull());
    }

    void vectorReadinessTraversesNativeItemsWithoutReplacingThem() {
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime::install(&engine);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import QtQuick.Shapes
            Item {
                width: 120; height: 80
                Text { objectName: "readinessText"; text: "small"; renderType: Text.NativeRendering }
                Item {
                    Text { objectName: "nestedReadinessText"; text: "nested"; renderType: Text.NativeRendering }
                }
                Shape {
                    objectName: "readinessShape"
                    asynchronous: true
                    ShapePath {
                        strokeWidth: 1; strokeColor: "red"; fillColor: "transparent"
                        startX: 0; startY: 0
                        PathLine { x: 100; y: 60 }
                    }
                }
                function curveTextReady() {
                    return children[0].renderType === Text.CurveRendering
                        && children[1].children[0].renderType === Text.CurveRendering
                }
            }
        )QML", QUrl("inline:NativeVectorReadiness.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *root = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(root);
        VectorSourcePin pin;
        const auto ready = [&pin](QQuickItem *item) {
            bool result = false;
            const bool invoked = QMetaObject::invokeMethod(&pin, "sceneReady",
                Q_RETURN_ARG(bool, result), Q_ARG(QQuickItem *, item));
            return qMakePair(invoked, result);
        };
        // The unpolished asynchronous Shape must not be published as ready.
        const auto initial = ready(root);
        QVERIFY(initial.first);
        QVERIFY(!initial.second);
        QVariant curves;
        QVERIFY(QMetaObject::invokeMethod(root, "curveTextReady", Q_RETURN_ARG(QVariant, curves)));
        QVERIFY(curves.toBool());
        QVERIFY(!ready(nullptr).second);
        QQuickWindow window;
        window.resize(120, 80);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_VERIFY(ready(root).second);
        auto *text = root->findChild<QQuickItem *>("readinessText");
        auto *shape = root->findChild<QQuickItem *>("readinessShape");
        QVERIFY(text);
        QVERIFY(shape);
        for (int i = 0; i < 100; ++i) QVERIFY(ready(root).second);
        QCOMPARE(root->findChild<QQuickItem *>("readinessText"), text);
        QCOMPARE(root->findChild<QQuickItem *>("readinessShape"), shape);
        QCOMPARE(pin.source(), QUrl());
        QVERIFY(!pin.component());
        root->setParentItem(nullptr);
    }

    void vectorComponentCancellationPinsPreparedFiles() {
        QTemporaryDir directory;
        const QString path = directory.filePath("cancel.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\" fill=\"red\"/></svg>");
        file.close();
        ImageInfo info;
        info.path = path;
        auto prepared = acquireVectorSource(info, {});
        QVERIFY(prepared);
        const QString preparedPath = prepared->componentUrl.toLocalFile();
        QWeakPointer<VectorSource> weak = prepared.toWeakRef();
        QQmlEngine engine;
        ZoinGallery::GalleryRuntime::install(&engine);
        engine.rootContext()->setContextProperty("preparedTestSource", prepared->url);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import ZoinGallery.Native 1.0
            VectorSourcePin { source: preparedTestSource; prepareComponent: true }
        )QML", QUrl("inline:PreparedLifetime.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        QVERIFY(object->property("loading").toBool());
        object.reset();
        prepared.clear();
        // The cancelled surface is gone, but the compiler may still read QML
        // and companion assets. Its independent request keeps the lease alive.
        QVERIFY(!weak.isNull());
        QVERIFY(QFile::exists(preparedPath));
        QTRY_VERIFY_WITH_TIMEOUT(weak.isNull(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!QFile::exists(preparedPath), 5000);
    }

    void vectorSurfaceKeepsGeometryAcrossResize() {
#if defined(Q_OS_WIN)
        const int fontId = QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf");
        QVERIFY(fontId >= 0);
#endif
        QTemporaryDir directory;
        const QString path = directory.filePath("surface.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"240\" height=\"120\"><rect x=\"1\" y=\"1\" width=\"238\" height=\"118\" fill=\"red\" stroke=\"blue\" stroke-width=\"1\"/><text x=\"10\" y=\"30\" font-family=\"Segoe UI\" font-size=\"12\">Small caption</text></svg>");
        file.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        engine.rootContext()->setContextProperty("vectorTestUrl", QUrl::fromLocalFile(path));
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryVectorImage { width: 320; height: 240; source: vectorTestUrl;
                devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1 }
        )QML", QUrl("inline:VectorSurfaceTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *surface = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(surface);
        QQuickWindow window;
        window.resize(640, 480);
        surface->setParentItem(window.contentItem());
        window.show();
        QTRY_COMPARE(surface->property("sourceStatus").toInt(), 1); // Image.Ready
        if (qEnvironmentVariableIsSet("ZOIN_EXPECT_TEST_DPR"))
            QCOMPARE(window.devicePixelRatio(), qEnvironmentVariable("ZOIN_EXPECT_TEST_DPR").toDouble());
        auto *vector = surface->findChild<QQuickItem *>("galleryVectorSurface");
        QVERIFY(vector);
        const auto assertAligned = [&window](QQuickItem *item) {
            const auto origin = item->mapToScene(QPointF());
            const qreal dpr = window.devicePixelRatio();
            QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001, qPrintable(QString::number(origin.x() * dpr)));
            QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001, qPrintable(QString::number(origin.y() * dpr)));
            QCOMPARE(item->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(item->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        };
        assertAligned(vector);
        QVERIFY(vector->property("asynchronous").toBool());
        int shapes = 0;
        for (auto *child : vector->findChildren<QObject *>()) {
            QVERIFY(!child->inherits("QQuickVectorImage"));
            if (child->inherits("QQuickShape")) {
                ++shapes;
                QCOMPARE(child->property("preferredRendererType").toInt(), 4); // Shape.CurveRenderer
                QVERIFY(child->property("asynchronous").toBool());
            }
        }
        QVERIFY(shapes > 0);
        qInfo() << "Vector scene preparation ms" << surface->property("sceneGenerationMs").toInt();
        surface->setWidth(371);
        surface->setHeight(253);
        QTest::qWait(100);
        QCOMPARE(surface->findChild<QQuickItem *>("galleryVectorSurface"), vector);
        assertAligned(vector);
        const QImage rendered = window.grabWindow();
        QVERIFY(!rendered.isNull());
        QVERIFY(rendered.save("vector-surface-175.png"));
    }

    void masonryVectorSceneSurvivesNativeVisibility() {
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
#endif
        QTemporaryDir directory;
        const QString path = directory.filePath("retained.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><path d=\"M1 1H79V39H1Z\" fill=\"orange\" stroke=\"blue\" stroke-width=\"1\"/></svg>");
        file.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("retained-vector-scene");
        auto first = entry("vector", 0, "retained.svg", true);
        first["localPath"] = path;
        first["size"] = QFileInfo(path).size();
        QVariantList catalog{first};
        for (int row = 1; row < 140; ++row)
            catalog.append(entry(QString::number(row), row, QString::number(row) + ".txt"));
        QVERIFY(session->applyExternalCatalog(catalog, 1));
        engine.rootContext()->setContextProperty("retainedVectorSession", session);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryPanel {
                width: 640; height: 480; session: retainedVectorSession
                devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1
                presentationMode: "masonry"; animateLayoutChanges: false; showCursor: false
                metrics.panelFontFamily: "Segoe UI"
            }
        )QML", QUrl("inline:RetainedVectorSceneTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        auto *panel = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(panel);
        QQuickWindow window;
        window.resize(640, 480);
        panel->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        auto *tile = layout->itemForIndex(0);
        QVERIFY(tile);
        QQuickItem *vector = nullptr;
        QTRY_VERIFY((vector = panel->findChild<QQuickItem *>("galleryVectorSurface")));
        QTRY_COMPARE(vector->parentItem()->property("sourceStatus").toInt(), 1);
        QPointer<QQuickItem> retained(vector);
        QTest::qWait(100);
        const auto orangePixels = [](const QImage &image) {
            int count = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    count += image.pixelColor(x, y) == QColor("orange");
            return count;
        };
        QTRY_VERIFY(orangePixels(window.grabWindow()) > 100);
        QSignalSpy enabledChanges(vector, SIGNAL(enabledChanged()));
        QVERIFY(enabledChanges.isValid());
        tile->setProperty("sceneVisible", false);
        QVERIFY(tile->isVisible());
        QCOMPARE(enabledChanges.count(), 0);
        QVERIFY(vector->isEnabled());
        QCOMPARE(orangePixels(window.grabWindow()), 0);
        tile->setProperty("sceneVisible", true);
        QTRY_VERIFY(orangePixels(window.grabWindow()) > 100);
        layout->setContentY(layout->indexGeometry(40).top());
        QCOMPARE(layout->itemForIndex(0), tile);
        QVERIFY(!layout->visibleIndexes().contains(0));
        QVERIFY(tile->isVisible());
        QVERIFY(!tile->property("sceneVisible").toBool());
        QVERIFY(tile->property("retainSceneWhenHidden").toBool());
        QCOMPARE(orangePixels(window.grabWindow()), 0);
        layout->setContentY(layout->indexGeometry(130).top());
        QTest::qWait(150);
        QCOMPARE(layout->itemForIndex(0), tile);
        QVERIFY(!tile->property("sceneVisible").toBool());
        QVERIFY(tile->property("retainSceneWhenHidden").toBool());
        QCOMPARE(orangePixels(window.grabWindow()), 0);
        layout->setContentY(0);
        QCOMPARE(layout->itemForIndex(0), tile);
        QVERIFY(tile->property("sceneVisible").toBool());
        QCOMPARE(panel->findChild<QQuickItem *>("galleryVectorSurface"), retained.data());
        QTest::qWait(50);
        const qreal dpr = window.devicePixelRatio();
        auto *caption = tile->findChild<QQuickItem *>("galleryMasonryLabel-0");
        QVERIFY(caption);
        for (auto *leaf : {vector, caption}) {
            const QPointF origin = leaf->mapToScene(QPointF());
            QVERIFY(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .01);
            QVERIFY(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .01);
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        }
        const QImage restored = window.grabWindow();
        QVERIFY(orangePixels(restored) > 100);
        QVERIFY(restored.save("masonry-retained-vector-175.png"));
        // A larger vector working set must evict old scenes at the same
        // sixteen-item bound, rather than retaining every SVG in the folder.
        for (int row = 1; row < 20; ++row) {
            const QString name = QStringLiteral("retained-%1.svg").arg(row);
            const QString copy = directory.filePath(name);
            QVERIFY(QFile::copy(path, copy));
            auto image = entry(QStringLiteral("vector-%1").arg(row), row, name, true);
            image["localPath"] = copy;
            image["size"] = QFileInfo(copy).size();
            catalog[row] = image;
        }
        QVERIFY(session->applyExternalCatalog(catalog, 2));
        for (int row = 0; row < 20; ++row) {
            layout->setContentY(layout->indexGeometry(row).top());
            QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(row).isEmpty(), 5000);
            layout->setContentY(layout->indexGeometry(row).top());
            QTRY_VERIFY(layout->visibleIndexes().contains(row));
            QTest::qWait(30);
        }
        layout->setContentY(layout->indexGeometry(130).top());
        const auto retainedRows = [&] {
            QSet<int> rows;
            for (int row=0;row<layout->count();++row) {
                auto *item = layout->itemForIndex(row);
                if (item && item->property("retainSceneWhenHidden").toBool())
                    rows.insert(item->property("viewIndex").toInt());
            }
            return rows;
        };
        QTRY_COMPARE(retainedRows().size(), 16);
        for (const int row : retainedRows()) {
            QVERIFY(row >= 4 && row < 20);
            auto *item = layout->itemForIndex(row);
            QVERIFY(item && !item->property("sceneVisible").toBool() && item->isVisible());
            QVERIFY(!layout->boundingRect().intersects(
                item->mapRectToItem(layout, item->boundingRect())));
        }
        QCOMPARE(orangePixels(window.grabWindow()), 0);
        QVariantList plain;
        for (int row = 0; row < 20; ++row)
            plain.append(entry(QStringLiteral("plain-%1").arg(row), row,
                               QString::number(row) + ".txt"));
        QVERIFY(session->applyExternalCatalog(plain, 3));
        layout->setContentY(0);
        QTRY_VERIFY(retainedRows().isEmpty());
        runtime->shutdown();
    }

    void vectorPanelModesStayAligned_data() {
        QTest::addColumn<QString>("mode");
        for (const QString &mode : {"details", "columns", "grid", "icons", "masonry"})
            QTest::newRow(qPrintable(mode)) << mode;
    }

    void vectorPanelModesStayAligned() {
        QFETCH(QString, mode);
#if defined(Q_OS_WIN)
        QVERIFY(QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf") >= 0);
#endif
        QTemporaryDir directory;
        const QString path = directory.filePath("panel.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><path d=\"M1 1H79V39H1Z\" fill=\"orange\" stroke=\"blue\" stroke-width=\"1\"/></svg>");
        file.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::RuntimeOptions options;
        options.persistentCache = false;
        auto *runtime = ZoinGallery::GalleryRuntime::install(&engine, options);
        auto *session = runtime->createExternalSession("vector-panel");
        QVariantMap row = entry("vector", 0, "panel.svg", true);
        row["localPath"] = path;
        row["size"] = QFileInfo(path).size();
        QVERIFY(session->applyExternalCatalog({row}, 1));
        engine.rootContext()->setContextProperty("vectorTestSession", session);
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryPanel { width: 640; height: 480; session: vectorTestSession;
                devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1 }
        )QML", QUrl("inline:VectorPanelTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *panel = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(panel);
        panel->setProperty("presentationMode", mode);
        panel->setProperty("showCursor", false);
        QQuickWindow window;
        window.resize(640, 480);
        panel->setParentItem(window.contentItem());
        window.show();
        QTRY_VERIFY_WITH_TIMEOUT(!session->vectorSourceAt(0).isEmpty(), 5000);
        QQuickItem *vector = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT((vector = panel->findChild<QQuickItem *>("galleryVectorSurface")), 5000);
        QTRY_COMPARE_WITH_TIMEOUT(vector->parentItem()->property("sourceStatus").toInt(), 1, 10000);
        auto *layout = panel->findChild<MasonryLayout *>("galleryViewportItem");
        QVERIFY(layout);
        QTRY_VERIFY(layout->itemForIndex(0));
        QTRY_VERIFY(!layout->itemForIndex(0)->property("geometryAnimationRunning").toBool());
        QTRY_VERIFY(!panel->property("cursorPixelAlignmentSuspended").toBool());
        const auto paintsOrange = [&window] {
            const QImage capture = window.grabWindow();
            int count = 0;
            for (int y = 0; y < capture.height(); ++y)
                for (int x = 0; x < capture.width(); ++x)
                    count += capture.pixelColor(x, y) == QColor("orange");
            return count > 10;
        };
        QTRY_VERIFY_WITH_TIMEOUT(paintsOrange(), 10000);
        if (mode == "grid") {
            auto *selection = panel->findChild<QQuickItem *>("gallerySelectionSurface-0");
            QVERIFY(selection);
            QCOMPARE(selection->property("baseColor").value<QColor>().alpha(), 0);
            auto *backdrop = panel->findChild<QQuickItem *>("galleryThumbnailBackdrop-0");
            QVERIFY(backdrop);
            QVERIFY(!backdrop->property("enabledForPresentation").toBool());
        }
        const auto origin = vector->mapToScene(QPointF());
        const qreal dpr = window.devicePixelRatio();
        QVERIFY2(qAbs(origin.x() * dpr - qRound(origin.x() * dpr)) < .001,
                 qPrintable(mode + " x=" + QString::number(origin.x() * dpr)));
        QVERIFY2(qAbs(origin.y() * dpr - qRound(origin.y() * dpr)) < .001,
                 qPrintable(mode + " y=" + QString::number(origin.y() * dpr)));
        QCOMPARE(vector->mapToScene(QPointF(1, 0)) - origin, QPointF(1, 0));
        QCOMPARE(vector->mapToScene(QPointF(0, 1)) - origin, QPointF(0, 1));
        const QImage rendered = window.grabWindow();
        QVERIFY(!rendered.isNull());
        int captionCount = 0;
        const auto leaves = panel->findChildren<QQuickItem *>();
        for (auto *leaf : leaves) {
            if (!leaf->isVisible() || leaf->property("text").toString().isEmpty()) continue;
            const QString name = leaf->objectName();
            if (!name.startsWith("galleryBaseName-") && !name.startsWith("galleryExtension-")
                && !name.startsWith("gallerySize-") && !name.startsWith("galleryFileField-")
                && !name.startsWith("galleryGridLabel-") && !name.startsWith("galleryIconsLabel-")
                && !name.startsWith("galleryMasonryLabel-")) continue;
            ++captionCount;
            const QPointF position = leaf->mapToScene(QPointF());
            QVERIFY2(qAbs(position.x() * dpr - qRound(position.x() * dpr)) < .001,
                     qPrintable(name + " x=" + QString::number(position.x() * dpr)));
            QVERIFY2(qAbs(position.y() * dpr - qRound(position.y() * dpr)) < .001,
                     qPrintable(name + " y=" + QString::number(position.y() * dpr)));
            QCOMPARE(leaf->mapToScene(QPointF(1, 0)) - position, QPointF(1, 0));
            QCOMPARE(leaf->mapToScene(QPointF(0, 1)) - position, QPointF(0, 1));
        }
        QVERIFY(captionCount > 0);
        QVERIFY(rendered.save("vector-panel-" + mode + "-175.png"));
        QCOMPARE(session->viewerSourcesAt(0).size(), 1);
        runtime->shutdown();
    }

    void vectorPreparedScenePreservesGradientAlphaAndEmbeddedImage() {
        QTemporaryDir directory;
        QImage pixels(2, 2, QImage::Format_ARGB32);
        pixels.fill(Qt::magenta);
        QByteArray png;
        QBuffer buffer(&png);
        QVERIFY(buffer.open(QIODevice::WriteOnly));
        QVERIFY(pixels.save(&buffer, "PNG"));
        const QString path = directory.filePath("assets.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"120\" height=\"60\"><defs><linearGradient id=\"g\"><stop stop-color=\"red\"/><stop offset=\"1\" stop-color=\"blue\"/></linearGradient></defs><rect width=\"120\" height=\"60\" fill=\"url(#g)\" opacity=\"0.5\"/><image x=\"45\" y=\"15\" width=\"30\" height=\"30\" xlink:href=\"data:image/png;base64," + png.toBase64() + "\"/></svg>");
        file.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        engine.rootContext()->setContextProperty("vectorTestUrl", QUrl::fromLocalFile(path));
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryVectorImage { width: 240; height: 120; source: vectorTestUrl;
                devicePixelRatio: Window.window ? Window.window.devicePixelRatio : 1 }
        )QML", QUrl("inline:VectorAssets.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *surface = qobject_cast<QQuickItem *>(object.data());
        QQuickWindow window;
        window.setColor(Qt::white);
        window.resize(240, 120);
        surface->setParentItem(window.contentItem());
        window.show();
        QTRY_COMPARE(surface->property("sourceStatus").toInt(), 1);
        const QImage rendered = window.grabWindow();
        QVERIFY(!rendered.isNull());
        QImage reference(rendered.size(), QImage::Format_ARGB32_Premultiplied);
        reference.fill(Qt::white);
        QSvgRenderer svg(path);
        QPainter painter(&reference);
        svg.render(&painter, QRectF(QPointF(), QSizeF(reference.size())));
        painter.end();
        for (const QPointF sample : {QPointF(.1, .7), QPointF(.5, .5), QPointF(.9, .7)}) {
            const QPoint at(qRound(sample.x() * (rendered.width() - 1)),
                            qRound(sample.y() * (rendered.height() - 1)));
            const QColor actual = rendered.pixelColor(at);
            const QColor expected = reference.pixelColor(at);
            QVERIFY2(qAbs(actual.red() - expected.red()) <= 3
                     && qAbs(actual.green() - expected.green()) <= 3
                     && qAbs(actual.blue() - expected.blue()) <= 3,
                     qPrintable(QStringLiteral("%1: %2 != %3")
                         .arg(at.x()).arg(actual.name(), expected.name())));
        }
        QVERIFY(rendered.save("vector-prepared-assets-175.png"));
    }

    void vectorFilterTexturesStayBoundedAtHighZoom() {
#ifndef Q_MOC_RUN
        QTemporaryDir directory;
        const QString path = directory.filePath("filtered.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"256\" height=\"256\" viewBox=\"0 0 32 32\">\n            <defs><filter id=\"shadow\"><feFlood flood-opacity=\".5\"/>\n            <feComposite operator=\"in\" in2=\"SourceGraphic\"/>\n            <feGaussianBlur stdDeviation=\".25\"/><feOffset dx=\"1\" dy=\"1\"/>\n            <feComposite operator=\"over\" in2=\"SourceGraphic\"/></filter></defs>\n            <rect width=\"30\" height=\"30\" fill=\"black\" filter=\"url(#shadow)\"/>\n            <rect x=\"2\" y=\"2\" width=\"24\" height=\"24\" fill=\"cyan\"/>\n            </svg>");
        file.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        VectorSourcePin pin;
        QQmlEngine::setContextForObject(&pin, engine.rootContext());
        pin.setPrepareComponent(true);
        pin.setSource(QUrl::fromLocalFile(path));
        QTRY_VERIFY_WITH_TIMEOUT(pin.component(), 10000);
        QTRY_COMPARE(pin.component()->status(), QQmlComponent::Ready);
        QScopedPointer<QObject> object(pin.component()->create());
        QVERIFY2(object, qPrintable(pin.component()->errorString()));
        auto *scene = qobject_cast<QQuickItem *>(object.data());
        QVERIFY(scene);
        QQuickWindow window;
        window.resize(256, 256);
        qInfo() << "SVG filter test DPR:" << window.devicePixelRatio();
        window.setColor(Qt::white);
        scene->setParentItem(window.contentItem());
        scene->setWidth(256 * 128);
        scene->setHeight(256 * 128);
        // Inspect before showing: a broken implementation would allocate many
        // gigabytes on the GPU just to execute this regression.
        qint64 pixels = 0;
        int textures = 0;
        for (auto *child : scene->findChildren<QQuickItem *>()) {
            if (!child->inherits("QQuickShaderEffectSource")) continue;
            const auto *context = qmlContext(child);
            if (!context || !context->nameForObject(child).startsWith("_qt_node")) continue;
            const QSize size = child->property("textureSize").toSize();
            QVERIFY2(size.width() > 0 && size.height() > 0, "missing explicit texture budget");
            QVERIFY2(size.width() <= 2048 && size.height() <= 2048,
                     qPrintable(QStringLiteral("unbounded texture: %1x%2")
                                    .arg(size.width()).arg(size.height())));
            pixels += qint64(size.width()) * size.height();
            ++textures;
        }
        QVERIFY(textures >= 7);
        QVERIFY(pixels <= 16 * 1024 * 1024);
        scene->setWidth(256);
        scene->setHeight(256);
        window.show();
        QTRY_VERIFY(window.isExposed());
        const auto paintsCyan = [&window] {
            const QImage image = window.grabWindow();
            return !image.isNull() && image.pixelColor(image.width() / 2,
                                                       image.height() / 2) == QColor(Qt::cyan);
        };
        QTRY_VERIFY(paintsCyan());
        const QImage normal = window.grabWindow();
        QVERIFY(normal.save("vector-filter-normal-175.png"));
        for (const int zoom : {4, 16, 128}) {
            scene->setWidth(256 * zoom);
            scene->setHeight(256 * zoom);
            // Keep the vector foreground in view while zooming and panning.
            scene->setX(-128 * zoom + 128);
            scene->setY(-128 * zoom + 128);
            QTRY_VERIFY(paintsCyan());
            scene->setX(128 - 8 * zoom);
            scene->setY(128 - 8 * zoom);
            QTRY_COMPARE(window.grabWindow().pixelColor(qRound(128 * window.devicePixelRatio()),
                                                       qRound(128 * window.devicePixelRatio())),
                         QColor(Qt::black));
        }
        scene->setWidth(256);
        scene->setHeight(256);
        scene->setPosition(QPointF());
        QTRY_VERIFY(paintsCyan());
        const QImage restored = window.grabWindow();
        QCOMPARE(restored, normal);
        QVERIFY(restored.save("vector-filter-return-175.png"));
#endif
    }

    void vectorAnimationHonorsVisibilityAndAuthoredLoops() {
        QTemporaryDir directory;
        const QString path = directory.filePath("animation.svg");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"80\" height=\"40\"><rect width=\"80\" height=\"40\" fill=\"red\"><animateColor attributeName=\"fill\" from=\"red\" to=\"blue\" dur=\"0.5s\" repeatCount=\"2\" fill=\"freeze\"/></rect></svg>");
        file.close();
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        engine.rootContext()->setContextProperty("vectorTestUrl", QUrl::fromLocalFile(path));
        QQmlComponent component(&engine);
        component.setData(R"QML(
            import QtQuick
            import ZoinGallery
            GalleryVectorImage { width: 320; height: 160; source: vectorTestUrl }
        )QML", QUrl("inline:VectorAnimationTest.qml"));
        QTRY_VERIFY(component.status() != QQmlComponent::Loading);
        QVERIFY2(component.isReady(), qPrintable(component.errorString()));
        QScopedPointer<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *surface = qobject_cast<QQuickItem *>(object.data());
        QQuickWindow window;
        window.resize(320, 160);
        surface->setParentItem(window.contentItem());
        window.show();
        QTRY_COMPARE(surface->property("sourceStatus").toInt(), 1);
        auto *vector = surface->findChild<QQuickItem *>("galleryVectorSurface");
        QVERIFY(vector);
        QVERIFY(QQmlProperty::read(vector, "animations.paused").toBool());
        const QImage initial = window.grabWindow();
        QTest::qWait(120);
        QCOMPARE(window.grabWindow(), initial);
        surface->setProperty("animate", true);
        QVERIFY(!QQmlProperty::read(vector, "animations.paused").toBool());
        QTest::qWait(180);
        QVERIFY(window.grabWindow() != initial);
        surface->setVisible(false);
        QVERIFY(QQmlProperty::read(vector, "animations.paused").toBool());
        surface->setVisible(true);
        QTest::qWait(1100);
        const QImage finished = window.grabWindow();
        QTest::qWait(120);
        QCOMPARE(window.grabWindow(), finished);
        QCOMPARE(finished.pixelColor(finished.width() / 2, finished.height() / 2), QColor(Qt::blue));
    }

    void loadsWindowlessQmlComponents() {
        QQmlEngine engine;
        engine.addImportPath(QStringLiteral(ZOIN_TEST_QML_IMPORT_PATH));
        ZoinGallery::GalleryRuntime *runtime =
            ZoinGallery::GalleryRuntime::install(&engine);
        ZoinGallery::GallerySession *session =
            runtime->createExternalSession(QStringLiteral("qml"));
        QVERIFY(session);
        QVERIFY(session->applyExternalCatalog(
            {entry(QStringLiteral("plain"), 1,
                   QStringLiteral("plain.txt"))}, 1));
        engine.rootContext()->setContextProperty(
            QStringLiteral("testGallerySession"), session);

        QQmlComponent panel(&engine);
        panel.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryPanel {
                width: 640
                height: 480
                session: testGallerySession
            }
        )QML", QUrl(QStringLiteral("inline:GalleryPanelTest.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(
            panel.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(panel.isReady(), qPrintable(panel.errorString()));
        QScopedPointer<QObject> panelObject(panel.create());
        QVERIFY2(panelObject, qPrintable(panel.errorString()));

        QQmlComponent viewer(&engine);
        viewer.setData(R"QML(
            import QtQuick
            import ZoinGallery 1.0
            GalleryViewer {
                width: 640
                height: 480
                session: testGallerySession
            }
        )QML", QUrl(QStringLiteral("inline:GalleryViewerTest.qml")));
        QTRY_VERIFY_WITH_TIMEOUT(
            viewer.status() != QQmlComponent::Loading, 5000);
        QVERIFY2(viewer.isReady(), qPrintable(viewer.errorString()));
        QScopedPointer<QObject> viewerObject(viewer.create());
        QVERIFY2(viewerObject, qPrintable(viewer.errorString()));

        runtime->shutdown();
    }
};

QTEST_MAIN(GallerySessionTest)
#include "GallerySessionTest.moc"
