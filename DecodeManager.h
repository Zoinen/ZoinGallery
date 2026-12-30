#ifndef DECODEMANAGER_H
#define DECODEMANAGER_H

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <QQueue>
#include <QSet>
#include <QThreadPool>
#include <QTimer>

#include <atomic>

#include "CacheUsageMode.h"
#include "ImageFile.h"
#include "VectorSource.h"
#include "ImageProbe.h"

enum class RunnerType {
    ImageProbe,
    ImageInfoRead,
    ImageRead,
    FolderListRead,
    ImageDecode,
    CachedImageStore,
    CachedImageInfo,
    CachedImageRetrieve,
    RecursiveFolderScanner
};
QDebug operator<<(QDebug dbg, const RunnerType &myEnum);

class QThread;

class Runner : public QObject {
    Q_OBJECT

public:
    virtual RunnerType type() = 0;
    virtual void run() {} // =0

    virtual QString path() const { return QString(); }
    virtual bool isViewerRequest() const { return false; }
    virtual bool isViewerFitRequest() const { return false; }
    virtual bool isPanelThumbnailRequest() const { return false; }
    virtual bool isHighPriority() const { return false; }
    virtual QString requestNamespace() const { return QString(); }
    virtual quint64 viewerGeneration() const { return 0; }
    virtual int viewerPriorityOrdinal() const { return -1; }
    virtual QSharedPointer<ZoinGallery::ImageSourceCancellation>
    sourceCancellation() const { return {}; }

    void cancel();
    bool isCanceled() const {
        return _isCanceled.load(std::memory_order_acquire);
    }


    QList<QMetaObject::Connection> connections;

signals:
    // Cancellation is requested from the DecodeManager thread while a runner
    // may be blocked in a nested event loop on its worker thread.  Consumers
    // can connect this signal with a queued connection to wake that loop.
    void cancelRequested();
    void finished(Runner *runner);

private:
    std::atomic_bool _isCanceled{false};
};


class DecodeManager : public QObject {
    Q_OBJECT

public:
    struct VersionedImageInfoRequest {
        QString path;
        QString sourceVersionToken;
        ZoinGallery::ImageSourceDescriptor source;
        // Cache lookup is catalog-wide, while only a visible miss should
        // enter the urgent source-I/O lane. The method-level flag remains an
        // override for callers whose entire batch is urgent.
        bool highPriority = false;
        bool panelThumbnailRequest = false;
    };

    enum class ImageInfoCachePolicy {
        UseRuntimePolicy,
        ForceSource,
    };

    explicit DecodeManager(
        QObject *parent = nullptr, int maxThreads = 0,
        QSharedPointer<ZoinGallery::ImageSourceProvider> imageSourceProvider = {},
        bool expandViewerFitWorkers = false);
    ~DecodeManager() override;
    int workerCount() const;
    void readImagesInfo(const QList<QString> &paths, bool isFromEmbeddedView,
                        int directOpenGeneration = 0,
                        bool highPriority = false,
                        const QString &requestNamespace = QString(),
                        const QString &sourceVersionToken = QString(),
                        ImageInfoCachePolicy cachePolicy =
                            ImageInfoCachePolicy::UseRuntimePolicy);
    // External catalogs need one metadata batch (and therefore one final
    // TimeToFlush marker) while retaining a different opaque version token
    // for every path.
    void readVersionedImagesInfo(
        const QList<VersionedImageInfoRequest> &requests,
        bool isFromEmbeddedView, bool highPriority = false,
        const QString &requestNamespace = QString());
    // Bounded pass-1 requests never materialize or fully decode a source.
    // The caller orders the list visible -> overscan -> catalog; high-priority
    // probes may preempt queued background probes without invalidating them.
    void probeImages(
        const QList<ZoinGallery::ImageProbeRequest> &requests);
    void decodeImages(const QList<ImageDecodeRequest> &requests);
    // Demand is separate from immutable runner requests: changing visibility
    // promotes an existing owner without duplicating or mutating worker data.
    void setViewportDemand(const QString &requestNamespace,
                           const QSet<QString> &visibleSources);
    void setViewerDemand(const QString &requestNamespace,
                         const QStringList &orderedSources);
    void setInteractiveSource(const QString &requestNamespace,
                             const QString &sourceIdentity,
                             const QString &resourceId = {});
    void restoreCachedVideoPoster(const ImageDecodeRequest &thumbnailRequest);
    void restoreCachedViewerThumbnail(const ImageDecodeRequest &request);
    void readFolderList(const QStringList &paths, int totalImages = -1,
                        quint64 requestGeneration = 0,
                        const QString &requestNamespace = QString());

    void scan(const QString &root,
              const QString &requestNamespace = QString());
    void scanImages(const QList<QString> &imagePaths,
                    const QString &requestNamespace = QString());

    void cancelAllDecodeRunners();
    void cancelAllRunners();
    void cancelAllDecodeViewerRunners();
    void cancelThumbnailRequests(const QString &requestNamespace);
    void cancelPanelThumbnailRequests(const QString &requestNamespace);
    // Relayout discards queued presentation work, while bounded running work
    // can still populate its immutable cache tier. Return the exact discarded
    // requests so their shared-cache owner admissions can be released.
    QList<ImageDecodeRequest> cancelQueuedPanelThumbnailRequests(
        const QString &requestNamespace);
    void cancelViewerRequests(const QString &requestNamespace);
    void cancelRequests(const QString &requestNamespace);
    void cancelSourceRequests(const QString &requestNamespace,
                              const QSet<QString> &sourceIdentities);

    void prepareToClose();

    CacheUsageMode imageCacheMode() const;
    void setImageCacheMode(CacheUsageMode mode);
    CacheUsageMode fileListCacheMode() const;
    void setFileListCacheMode(CacheUsageMode mode);

    bool runningTasksDebug() const;
    void setRunningTasksDebug(bool isRunningTasksDebug);

signals:
    void imageProbeReady(const ZoinGallery::ImageProbeResult &result);
    void imageInfoReady(const ImageInfo &result);
    void imageSourceAccessChanged();
    void imagesInfoReady(const QList<ImageInfo> &result);
    void vectorSourceReady(const ImageDecodeRequest &request, const VectorSourcePtr &source);
    void imageReady(const ImageDecodeRequest &request, const QImage &image, const DecodedImageInfo &decodedInfo);
    void imageReadFailed(const ImageDecodeRequest &request);
    void folderListReady(const QString &path, const QList<FileInfo> &subfiles,
                         bool isFromCache, quint64 requestGeneration);
    void folderListFailed(const QString &path, const QString &errorText,
                          quint64 requestGeneration);

    void runningTasksChanged(const QString &runningTasks, const QStringList &tasksInfo);
    void viewerRunnerCanceled(const QString &path,
                              const QString &requestNamespace);
    void viewerDemandRequestCanceled(const ImageDecodeRequest &request);

protected:
    void processQueue();
    void onRunnerFinished(QObject *runner);

private:
    QHash<QString, QWeakPointer<VectorSource>> _vectorSources;
    void onImageInfoReady(const ImageInfo &result);
    void onImageReadReady(const ImageData &result);
    void onImageReadFailed(const ImageDecodeRequest &request);
    void onImageReady(const ImageDecodeRequest &request, const QImage &image, const DecodedImageInfo &decodedInfo);
    void onFolderListReady(const QString &path, const QList<FileInfo> &subfiles,
                           quint64 requestGeneration);
    void onFolderListFailed(const QString &path, const QString &errorText,
                            quint64 requestGeneration);
    void onScannerInfoReady(const ImageInfo &result);

    void onStoreInCache(const ImageDecodeRequest &request, const QByteArray &imageData);
    void onStoreViewerFit(const ImageDecodeRequest &request, const QImage &image);
    void onCachedImageInfoRetrieved(const QList<ImageInfo> &results,
                                    const QStringList &notFound,
                                    bool isFromEmbeddedView,
                                    const QString &lastPath,
                                    int directOpenGeneration,
                                    bool highPriority,
                                    const QString &requestNamespace,
                                    const QString &sourceVersionToken);
    void onInfoNotFoundInCache(const QList<QString> &paths,
                               bool isFromEmbeddedView,
                               int directOpenGeneration = 0,
                               bool highPriority = false,
                               const QString &requestNamespace = QString(),
                               const QString &sourceVersionToken = QString());
    void finishVersionedImageInfoLookup(QList<ImageInfo> hits, QList<ImageInfo> misses);
    void queueVersionedImageInfoSourceReads(
        const QList<ImageInfo> &requests);
    void cancelDecodeRequests(const QString &requestNamespace,
                              bool viewerRequests);
    void cancelObsoleteViewerRequests(const QString &requestNamespace,
                                      const QHash<QString, int> &ranks);
    bool canStartRunner(Runner *runner, int compressedPayloadCount,
                        qint64 compressedPayloadByteCount) const;
    int compressedPayloadRunnerCount() const;
    qint64 compressedPayloadBytes() const;
    int viewerCompressedPayloadRunnerCount() const;
    qint64 viewerCompressedPayloadBytes() const;
    int compressedPayloadRunnerLimit() const;
    bool isRunnerTypeMatchesThreadType(Runner *runner, int threadType);
    void updateRunningTasksCount();
    int priorityForRunner(Runner *runner) const;
    bool isInteractiveFitDecode(Runner *runner) const;
    void preemptSourceReads(const QString &requestNamespace,
                            bool interactiveDemand = false);
    QString runnerToString(Runner *task);

    struct WorkerInfo {
        QThread *thread;
        Runner *runner;
    };

    QQueue<Runner *> _taskQueue;
    QHash<QString, QSet<QString>> _visibleSources;
    QHash<QString, QHash<QString, int>> _viewerSourceRanks;
    QString _interactiveNamespace;
    QString _interactiveSource;
    QSet<QString> _pendingVideoPosterLookups;
    QList<WorkerInfo> _workers;
    int _sharedWorkerCount = 0;
    QThreadPool _viewerFitCachePool;
    QThreadPool _foregroundFitResizePool;

    enum class SpecialThreads {
        Read,
        Cache,
        Probe,
        Last = Probe
    };


    QElapsedTimer _timer;
    QTimer _runningTasksUpdateTimer;

    int _runningTasks = 0;

    CacheUsageMode _imageCacheMode = CacheUsageMode::On;
    CacheUsageMode _fileListCacheMode = CacheUsageMode::On;
    bool _imageCacheNeedsDump = false;
    bool _fileListCacheNeedsDump = false;
    bool _runningTasksDebug = false;
    bool _isClosing = false;
    quint64 _nextViewerGeneration = 0;
    QSharedPointer<ZoinGallery::ImageSourceProvider> _imageSourceProvider;

    // Source reads retain the complete compressed file until their decode
    // runner completes. A count limit keeps that stage proportional to the
    // available consumers; the byte limit prevents machines with many cores
    // from retaining several gigabytes of large source files at once. A
    // single oversized file is always admitted when the stage is otherwise
    // empty so progress remains possible.
    static constexpr qint64 MaxCompressedPayloadBytes =
        256LL * 1024LL * 1024LL;
    // A shared runtime can have its global payload allowance occupied by
    // masonry/selection work exactly when the viewer asks for its current and
    // adjacent Fit frames.  Reserve a tiny priority lane so those three reads
    // cannot be held behind background thumbnails.  The lane has its own byte
    // ceiling and therefore does not restore the old unbounded read-ahead.
    static constexpr int ViewerCompressedPayloadReserve = 3;
};

#endif // DECODEMANAGER_H
