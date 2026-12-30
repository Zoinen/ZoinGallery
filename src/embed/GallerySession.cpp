#include <ZoinGallery/GallerySession.h>
#include <ZoinGallery/MediaTimingTrace.h>

#include "DecodeManager.h"
#include "ExternalCatalogModel.h"
#include "FileListModel.h"
#include "GalleryPageController.h"
#include "GalleryViewModel.h"
#include "ImageFile.h"
#include "ImageModel.h"
#include "LocalFilesystemSource.h"
#include "SelectedImagesModel.h"
#include "ThumbnailMemoryCache.h"
#include "ThumbnailLoader.h"
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
#include "VideoPlaybackController.h"
#endif

#include <QAbstractItemModel>
#include <QHash>
#include <QSet>

#include <algorithm>

namespace ZoinGallery {

QStringList GallerySession::supportedImageExtensions() {
    auto formats = ThumbnailLoader::supportedFormats();
    for (auto &format : formats)
        format = format.sliced(2);
    formats.sort();
    return formats;
}

class GallerySession::Private {
public:
    struct FitEntry {
        int row;
        QString id;
        QString revision;
        bool operator==(const FitEntry &) const = default;
    };

    struct PanelViewportState {
        qreal scrollOffset = 0;
        QString cursorEntryId;
    };

    QString sessionId;
    SourceKind sourceKind = ExternalCatalogSource;
    QString thumbnailProviderName;
    ::DecodeManager *decodeManager = nullptr;
    QList<FitEntry> viewerFitPlan;
    QList<int> viewerFitPrefetchRows;
    QSharedPointer<ImageSourceProvider> imageSourceProvider;
    ExternalCatalogModel *external = nullptr;
    ImageModel *externalImageModel = nullptr;
    ::ZoinGallery::LocalFilesystemSource *local = nullptr;
    QString currentPath;
    QString stableCursorEntryId;
    qulonglong catalogRevision = 0;
    bool catalogUpdatedInPlace = false;
    qulonglong metadataRevision = 0;
    bool metadataDeferred = false;
    bool metadataCompleted = false;
    bool catalogStreaming = false;
    bool catalogReady = true;
    qulonglong highlightRevision = 0;
    qulonglong selectionRevision = 0;
    qreal panelScrollOffset = 0;
    QString panelViewportCursorEntryId;
    QHash<QString, PanelViewportState> panelViewportStates;
    QHash<QString, QStringList> collapsedGroupStates;
    bool panelViewportStateAvailable = false;
    bool thumbnailsEnabled = true;
    bool applyingPanelViewportState = false;
    int currentIndex = -1;
    bool viewerOpen = false;
    GalleryPageController *pageController = nullptr;
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    VideoPlaybackController *videoPlaybackController = nullptr;
#endif
    QString viewerPreviousEntryId;
    QString viewerPreviousReturnEntryId;
    bool viewerPreviousLocked = false;
    QVariantMap viewerPreviousViewport;
    bool shutdown = false;

    QAbstractItemModel *model() const {
        return external ? static_cast<QAbstractItemModel *>(external)
                        : local ? local->model() : nullptr;
    }

    void clearViewer() {
        if (external) {
            external->clearViewer();
        }
        else if (local) {
            local->clearViewer();
        }
    }
};

GallerySession::GallerySession(
    const QString &sessionId, SourceKind sourceKind,
    const QString &thumbnailProviderName,
    const QString &asyncProviderName,
    const QSharedPointer<::ProviderImageStore> &store,
    const QSharedPointer<ThumbnailMemoryCache> &thumbnailCache,
    ::DecodeManager *decodeManager,
    const QSharedPointer<ImageSourceProvider> &imageSourceProvider,
    bool enableVideoPlayback,
    VideoMutePreference *videoMutePreference,
    qint64 viewerFitCacheByteBudget,
    qint64 viewerNativeCacheByteBudget,
    QObject *parent)
    : QObject(parent), d(new Private) {
    connect(this, &GallerySession::viewerSourceAtChanged, this, &GallerySession::vectorSourceAtChanged);
    d->sessionId = sessionId;
    d->sourceKind = sourceKind;
    d->thumbnailProviderName = thumbnailProviderName;
    d->decodeManager = decodeManager;
    d->imageSourceProvider = imageSourceProvider;
    connect(this, &GallerySession::catalogRevisionChanged, this, &GallerySession::remapViewerFitPlan);
    connect(decodeManager, &DecodeManager::imageSourceAccessChanged, this, [this] { publishViewerFitPlan(false); });
    d->pageController = new GalleryPageController(
        sessionId, thumbnailProviderName, store, imageSourceProvider, viewerFitCacheByteBudget, this);
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    if (enableVideoPlayback) {
        d->videoPlaybackController = new VideoPlaybackController(
            imageSourceProvider, this, videoMutePreference);
        connect(d->videoPlaybackController,
                &VideoPlaybackController::availableChanged,
                this, &GallerySession::videoPlaybackAvailableChanged);
    }
#else
    Q_UNUSED(imageSourceProvider)
    Q_UNUSED(enableVideoPlayback)
    Q_UNUSED(videoMutePreference)
#endif

    if (sourceKind == ExternalCatalogSource) {
        d->external = new ExternalCatalogModel(
            sessionId, thumbnailProviderName, asyncProviderName,
            store, thumbnailCache, decodeManager,
            viewerFitCacheByteBudget, viewerNativeCacheByteBudget,
            this);
        connect(d->external,
                &ExternalCatalogModel::viewerImageUrlChanged,
                this, &GallerySession::viewerSourceChanged);
        connect(d->external,
                &ExternalCatalogModel::viewerSourceAtChanged,
                this, &GallerySession::viewerSourceAtChanged);
        connect(d->external,
                &ExternalCatalogModel::viewerRequestStateAtChanged,
                this, &GallerySession::viewerRequestStateAtChanged);
        connect(d->external, &ExternalCatalogModel::viewerFitPlanned, this, &GallerySession::setViewerFitPlan);
        connect(d->external, &ExternalCatalogModel::fileFieldsRead,
                this, &GallerySession::fileFieldsRead);
        connect(d->external, &ExternalCatalogModel::fileFieldsReadBatch,
                this, &GallerySession::fileFieldsReadBatch);
        return;
    }

    d->local = new ::ZoinGallery::LocalFilesystemSource(
        sessionId, thumbnailProviderName, asyncProviderName,
        store, thumbnailCache, decodeManager,
        viewerFitCacheByteBudget, viewerNativeCacheByteBudget,
        this);
    connect(d->local,
            &::ZoinGallery::LocalFilesystemSource::currentPathChanged,
            this, [this] {
                const QString path = d->local->currentPath();
                if (d->currentPath != path) {
                    d->currentPath = path;
                    clearViewerPreviousState(true);
                    restorePanelViewportStateForPath(path);
                    emit currentPathChanged();
                }
            });
    connect(d->local,
            &::ZoinGallery::LocalFilesystemSource::catalogChanged,
            this, [this] {
                if (d->shutdown) {
                    return;
                }
                ++d->catalogRevision;
                const int remapped =
                    d->local->rowForEntryId(d->stableCursorEntryId);
                setCurrentIndex(remapped >= 0 ? remapped : d->currentIndex);
                sanitizeViewerPreviousStateForCatalog();
                emit catalogRevisionChanged();
            });
    connect(d->local,
            &::ZoinGallery::LocalFilesystemSource::selectionChanged,
            this, [this] {
                if (!d->shutdown) {
                    ++d->selectionRevision;
                    emit selectionRevisionChanged();
                }
            });
    connect(d->local,
            &::ZoinGallery::LocalFilesystemSource::viewerSourceChanged,
            this, &GallerySession::viewerSourceChanged);
    connect(d->local,
            &::ZoinGallery::LocalFilesystemSource::viewerSourceAtChanged,
            this, &GallerySession::viewerSourceAtChanged);
    connect(d->local,
            &::ZoinGallery::LocalFilesystemSource::viewerRequestStateAtChanged,
            this, &GallerySession::viewerRequestStateAtChanged);
    connect(d->local, &::ZoinGallery::LocalFilesystemSource::viewerFitPlanned, this, &GallerySession::setViewerFitPlan);
}

GallerySession::~GallerySession() {
    shutdown();
    delete d;
}

void GallerySession::configureDirectoryPreviews(QSharedPointer<DirectoryPreviewProvider> provider, QSharedPointer<QThreadPool> pool,
    QSharedPointer<DirectoryPreviewCache> cache, QSharedPointer<DirectoryPreviewScheduler> scheduler) {
    if (d->external) d->external->configureDirectoryPreviews(std::move(provider), std::move(pool), std::move(cache), std::move(scheduler));
}
bool GallerySession::canPreviewDirectories() const { return d->external && d->external->canPreviewDirectories(); }
QAbstractItemModel *GallerySession::directoryPreviewModel(int index) const { return d->external ? d->external->directoryPreviewModel(index) : nullptr; }

QString GallerySession::sessionId() const {
    return d->sessionId;
}

GallerySession::SourceKind GallerySession::sourceKind() const {
    return d->sourceKind;
}

bool GallerySession::localSource() const {
    return d->sourceKind == LocalFilesystemSource;
}

QAbstractItemModel *GallerySession::model() const {
    return d->model();
}

QObject *GallerySession::fileListModel() const {
    return d->local ? d->local->fileListModel() : nullptr;
}

QObject *GallerySession::galleryViewModel() const {
    return d->local ? d->local->galleryViewModel() : nullptr;
}

QObject *GallerySession::selectedImagesModel() const {
    return d->local ? d->local->selectedImagesModel() : nullptr;
}

QObject *GallerySession::imageModel() const {
    if (d->local) return d->local->imageModel();
    // Create the filtering proxy only when viewer chrome is actually used.
    // Pixels and metadata remain owned by the existing source catalog.
    if (d->external && !d->externalImageModel)
        d->externalImageModel = new ImageModel(d->external);
    return d->externalImageModel;
}

QString GallerySession::currentPath() const {
    return d->currentPath;
}

int GallerySession::currentIndex() const {
    return d->currentIndex;
}

void GallerySession::setCurrentIndex(int index) {
    QAbstractItemModel *catalog = d->model();
    const int count = catalog ? catalog->rowCount() : 0;
    const int bounded = count == 0 ? -1 : qBound(0, index, count - 1);
    const QString nextEntryId = entryIdAt(bounded);
    if (d->currentIndex == bounded) {
        d->stableCursorEntryId = nextEntryId;
        return;
    }
    const bool entryChanged = d->stableCursorEntryId != nextEntryId;
    d->currentIndex = bounded;
    d->stableCursorEntryId = nextEntryId;
    if (d->viewerOpen && entryChanged) {
        if (d->external) {
            d->external->setViewerIndex(bounded);
        }
        else {
            d->clearViewer();
        }
    }
    emit currentIndexChanged();
    emit viewerSourceChanged();
}

QString GallerySession::cursorEntryId() const {
    return entryIdAt(d->currentIndex);
}

qulonglong GallerySession::catalogRevision() const {
    return d->catalogRevision;
}

bool GallerySession::catalogUpdatedInPlace() const {
    return d->catalogUpdatedInPlace;
}

bool GallerySession::catalogReady() const {
    return d->catalogReady;
}

qulonglong GallerySession::selectionRevision() const {
    return d->selectionRevision;
}

qreal GallerySession::panelScrollOffset() const {
    return d->panelScrollOffset;
}

void GallerySession::setPanelScrollOffset(qreal offset) {
    const qreal bounded = qMax<qreal>(0, offset);
    if (qFuzzyCompare(d->panelScrollOffset, bounded)) {
        return;
    }
    d->panelScrollOffset = bounded;
    emit panelScrollOffsetChanged();
    rememberPanelViewportStateForCurrentPath();
}

QString GallerySession::panelViewportCursorEntryId() const {
    return d->panelViewportCursorEntryId;
}

void GallerySession::setPanelViewportCursorEntryId(const QString &entryId) {
    if (d->panelViewportCursorEntryId == entryId) {
        return;
    }
    d->panelViewportCursorEntryId = entryId;
    emit panelViewportCursorEntryIdChanged();
    rememberPanelViewportStateForCurrentPath();
}

bool GallerySession::panelViewportStateAvailable() const {
    return d->panelViewportStateAvailable;
}

bool GallerySession::thumbnailsEnabled() const {
    return d->thumbnailsEnabled;
}

void GallerySession::setThumbnailsEnabled(bool enabled) {
    if (d->thumbnailsEnabled == enabled) {
        return;
    }
    d->thumbnailsEnabled = enabled;
    if (d->external) {
        d->external->setThumbnailsEnabled(enabled);
    }
    emit thumbnailsEnabledChanged();
}

QStringList GallerySession::collapsedGroupKeys(
    const QString &stateKey) const {
    return stateKey.isEmpty()
        ? QStringList()
        : d->collapsedGroupStates.value(stateKey);
}

void GallerySession::setCollapsedGroupKeys(
    const QString &stateKey, const QStringList &keys) {
    if (stateKey.isEmpty()) {
        return;
    }
    QStringList normalized = keys;
    normalized.removeDuplicates();
    normalized.sort();
    constexpr qsizetype MaxRememberedGroupStates = 512;
    if (!d->collapsedGroupStates.contains(stateKey)
        && d->collapsedGroupStates.size() >= MaxRememberedGroupStates) {
        d->collapsedGroupStates.erase(d->collapsedGroupStates.begin());
    }
    d->collapsedGroupStates.insert(stateKey, std::move(normalized));
}

void GallerySession::rememberPanelViewportStateForCurrentPath() {
    if (d->applyingPanelViewportState || d->currentPath.isEmpty()) {
        return;
    }
    constexpr qsizetype MaxRememberedPanelViewports = 512;
    if (!d->panelViewportStates.contains(d->currentPath)
        && d->panelViewportStates.size() >= MaxRememberedPanelViewports) {
        d->panelViewportStates.erase(d->panelViewportStates.begin());
    }
    d->panelViewportStates.insert(d->currentPath, {
        d->panelScrollOffset,
        d->panelViewportCursorEntryId,
    });
    if (!d->panelViewportStateAvailable) {
        d->panelViewportStateAvailable = true;
        emit panelViewportStateAvailableChanged();
    }
}

void GallerySession::restorePanelViewportStateForPath(const QString &path) {
    const auto state = d->panelViewportStates.constFind(path);
    const bool available = state != d->panelViewportStates.cend();
    const qreal nextOffset = available ? state->scrollOffset : 0;
    const QString nextCursor = available ? state->cursorEntryId : QString();

    d->applyingPanelViewportState = true;
    setPanelScrollOffset(nextOffset);
    setPanelViewportCursorEntryId(nextCursor);
    d->applyingPanelViewportState = false;
    if (d->panelViewportStateAvailable != available) {
        d->panelViewportStateAvailable = available;
        emit panelViewportStateAvailableChanged();
    }
}

QString GallerySession::thumbnailProviderName() const {
    return d->thumbnailProviderName;
}

bool GallerySession::videoPlaybackAvailable() const {
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    return d->videoPlaybackController
        && d->videoPlaybackController->available();
#else
    return false;
#endif
}

QObject *GallerySession::videoPlaybackController() const {
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    return d->videoPlaybackController;
#else
    return nullptr;
#endif
}

bool GallerySession::viewerOpen() const {
    return d->viewerOpen;
}

void GallerySession::setViewerOpen(bool open) {
    if (d->viewerOpen == open) {
        if (!open) {
            clearViewerPreviousState(false);
            d->clearViewer();
        }
        return;
    }
    d->viewerOpen = open;
    if (!open) {
        closePagedImage();
        clearViewerPreviousState(false);
        d->clearViewer();
        emit viewerSourceChanged();
    }
    emit viewerOpenChanged();
}

QObject *GallerySession::pageController() const {
    return d->pageController;
}

bool GallerySession::isPdfAt(int index) const {
    return isImageAt(index) && PagedImageDocument::isPdf(entryNameAt(index));
}

void GallerySession::presentPagedImageAt(int index, int width, int height, bool visible,
                                        int rotation, qreal pixelsPerPoint, const QPoint &origin) {
    if (d->shutdown || index < 0) {
        closePagedImage();
        return;
    }
    const auto sourceAt = [this](int row) {
        GalleryPageController::Source source;
        source.name = entryNameAt(row);
        if (!PagedImageDocument::canOpen(source.name))
            return source;
        source.path = localPathAt(row);
        if (d->external)
            source.descriptor = d->external->imageSourceAt(row);
        const QString revision = d->local ? d->local->sourceVersionAt(row)
                                           : QString::number(d->catalogRevision);
        if (source.descriptor.isValid()) {
            source.key = source.descriptor.accessKey();
            if (source.descriptor.contentVersion.isEmpty())
                source.key += u'\x1f' + revision;
        } else if (!source.path.isEmpty()) {
            source.key = source.path + u'\x1f' + revision;
        }
        return source;
    };
    QList<GalleryPageController::Source> neighbors;
    if (visible) {
        for (const int direction : {-1, 1}) {
            const int row = adjacentViewableIndex(index, direction);
            if (row < 0 || row == index || !isPdfAt(row))
                continue;
            auto source = sourceAt(row);
            if (!source.path.isEmpty())
                neighbors.append(std::move(source));
        }
    }
    d->pageController->present(isImageAt(index) ? sourceAt(index) : GalleryPageController::Source{},
        {QSize(width, height), pixelsPerPoint, (rotation % 4 + 4) % 4, origin},
        visible, std::move(neighbors));
}

void GallerySession::closePagedImage() {
    d->pageController->clear();
}

QUrl GallerySession::viewerSource() const {
    if (d->external) {
        return QUrl(d->external->viewerImageUrlAt(d->currentIndex));
    }
    return d->local ? d->local->viewerSource() : QUrl();
}

int GallerySession::viewerSourceLevel() const {
    if (d->local) {
        return d->local->viewerSourceLevel();
    }
    if (!d->external) {
        return -1;
    }
    if (!d->viewerOpen) {
        return viewerSource().isEmpty() ? -1 : 0;
    }
    const auto sources = d->external->viewerImageSourcesAt(d->currentIndex);
    return sources.isEmpty() ? -1 : sources.constLast().second;
}

QString GallerySession::viewerPreviousEntryId() const {
    return d->viewerPreviousEntryId;
}

QString GallerySession::viewerPreviousReturnEntryId() const {
    return d->viewerPreviousReturnEntryId;
}

bool GallerySession::viewerPreviousLocked() const {
    return d->viewerPreviousLocked;
}

QVariantMap GallerySession::viewerPreviousViewport() const {
    return d->viewerPreviousViewport;
}

bool GallerySession::shutdownComplete() const {
    return d->shutdown;
}

bool GallerySession::applyExternalCatalog(
    const QVariantList &entries, qulonglong revision,
    const QVariantMap &options) {
    const bool sourceIdentityChanged = options.value(
        QStringLiteral("sourceIdentityChanged")).toBool();
    if (d->shutdown || !d->external
        || (!sourceIdentityChanged && revision < d->catalogRevision)) {
        return false;
    }
    ExternalCatalogApplyContext context = externalCatalogContext(
        entries, options);
    if (MediaTimingTrace::enabled()) {
        if (options.contains(QStringLiteral("benchmarkTraceId")))
            d->external->setProperty("directoryTraceId", options.value(QStringLiteral("benchmarkTraceId")));
        d->external->setProperty("directoryTraceRevision", revision);
    }
    prepareExternalCatalogPath(context, entries, options);
    const QVariantMap delta = options.value(QStringLiteral("catalogDelta")).toMap();
    // A page of the current revision cannot make a complete catalog incomplete.
    if (!sourceIdentityChanged && !context.pathChanged && revision != 0
        && revision == d->catalogRevision && delta.isEmpty()
        && context.catalogRowsDeferred && !d->external->sparseCatalog()
        && context.totalCount == d->external->rowCount()
        && entries.size() < context.totalCount
        && std::all_of(entries.cbegin(), entries.cend(), [this](const QVariant &value) {
            const QVariantMap row = value.toMap();
            bool validIndex = false;
            const int index = row.value(QStringLiteral("index")).toInt(&validIndex);
            const QString id = row.value(QStringLiteral("entryId")).toString();
            return validIndex && !id.isEmpty() && d->external->entryIdAt(index) == id;
        })) {
        context.catalogRowsDeferred = false;
    }
    if (applySameExternalCatalogRevision(context, revision)) {
        return true;
    }
    const bool wantsSparseCatalog = context.catalogRowsDeferred
        && context.totalCount != entries.size();
    // Reconcile identities first, then leave sparse storage without resetting
    // surviving facades. Dense storage restores natural image dimensions.
    const bool densePromotion = !wantsSparseCatalog && d->external->sparseCatalog();
    if (densePromotion) {
        MediaTimingTrace::event(QStringLiteral("qt.gallery.catalog.dense_promotion"), {
            {QStringLiteral("fix"), QStringLiteral("[FIX:masonry-dense-promotion]")},
            {QStringLiteral("sessionId"), sessionId()},
            {QStringLiteral("rows"), entries.size()},
            {QStringLiteral("hasDelta"), !delta.isEmpty()},
        });
    }
    const bool canReconcile = !sourceIdentityChanged && !context.pathChanged
        && revision > d->catalogRevision
        && !delta.isEmpty()
        && delta.value(QStringLiteral("baseCatalogRevision")).toULongLong() == d->catalogRevision;
    bool updatedInPlace = false;
    bool applied = canReconcile
        ? d->external->reconcileCatalog(entries, context.metadataDeferred,
              context.catalogRowsDeferred ? context.totalCount : entries.size(), delta, &updatedInPlace)
        : d->external->applyCatalog(entries, context.metadataDeferred, !context.pathChanged && d->catalogRevision > 0, context.totalCount);
    if (applied && canReconcile && densePromotion) {
        applied = d->external->promoteSparseCatalog();
    }
    if (!applied) {
        return false;
    }
    d->catalogUpdatedInPlace = updatedInPlace && !densePromotion;
    commitExternalCatalogState(context, revision, options);
    reconcileExternalCatalogCursor(context);
    finishExternalCatalogApply(context);
    return true;
}

GallerySession::ExternalCatalogApplyContext
GallerySession::externalCatalogContext(
    const QVariantList &entries, const QVariantMap &options) const {
    ExternalCatalogApplyContext context;
    context.sourceIdentityChanged = options.value(
        QStringLiteral("sourceIdentityChanged")).toBool();
    context.requestedCatalogReady =
        !options.value(QStringLiteral("catalogProvisional")).toBool()
        && !options.value(QStringLiteral("deferCatalogReady")).toBool();
    context.metadataDeferred = options.value(
        QStringLiteral("metadataDeferred")).toBool();
    context.catalogRowsDeferred = options.value(
        QStringLiteral("catalogRowsDeferred")).toBool();
    context.totalCount = context.catalogRowsDeferred
        ? options.value(QStringLiteral("totalCount"), entries.size()).toInt()
        : -1;
    context.metadataRevision = options.value(
        QStringLiteral("metadataRevision"), qulonglong(0)).toULongLong();
    context.previousCursorId = cursorEntryId();
    context.previousIndex = d->currentIndex;
    context.carriesCursor = options.contains(QStringLiteral("cursorIndex"));
    context.requestedCursorIndex = options.value(
        QStringLiteral("cursorIndex"), context.previousIndex).toInt();
    context.requestedCursorId = options.value(
        QStringLiteral("cursorEntryId")).toString();
    context.carriesPath = options.contains(QStringLiteral("currentPath"))
        || options.contains(QStringLiteral("path"));
    return context;
}

void GallerySession::prepareExternalCatalogPath(
    ExternalCatalogApplyContext &context, const QVariantList &entries,
    const QVariantMap &options) {
    if (!context.carriesPath) {
        return;
    }
    const QString path = options.value(
        QStringLiteral("currentPath"), options.value(QStringLiteral("path")))
        .toString();
    const bool actualPathChanged = d->currentPath != path;
    if (!actualPathChanged && !context.sourceIdentityChanged) {
        return;
    }
    context.pathChanged = true;
    if (d->catalogReady) {
        d->catalogReady = false;
        emit catalogReadyChanged();
    }
    d->currentPath = path;
    clearViewerPreviousState(true);
    if (context.sourceIdentityChanged) {
        d->panelViewportStates.clear();
    }
    restorePanelViewportStateForPath(path);
    if (context.carriesCursor) {
        const int logicalCount = context.catalogRowsDeferred
            ? qMax(context.totalCount, entries.size()) : entries.size();
        d->currentIndex = logicalCount > 0
            ? qBound(0, context.requestedCursorIndex, logicalCount - 1) : -1;
        d->stableCursorEntryId = context.requestedCursorId;
    }
    if (actualPathChanged) {
        emit currentPathChanged();
    }
}

bool GallerySession::applySameExternalCatalogRevision(
    const ExternalCatalogApplyContext &context, qulonglong revision) {
    if (context.pathChanged || revision != d->catalogRevision
        || revision == 0) {
        return false;
    }
    if (context.catalogRowsDeferred != d->external->sparseCatalog()
        || (context.catalogRowsDeferred
            && context.totalCount != d->external->rowCount())) return false;
    const bool alreadyCompleted = context.metadataDeferred
        && context.metadataRevision == d->metadataRevision
        && d->metadataCompleted;
    d->metadataRevision = context.metadataRevision;
    if (!alreadyCompleted) {
        d->metadataDeferred = context.metadataDeferred;
        d->metadataCompleted = false;
    }
    if (d->catalogReady != context.requestedCatalogReady) {
        d->catalogReady = context.requestedCatalogReady;
        emit catalogReadyChanged();
    }
    return true;
}

void GallerySession::commitExternalCatalogState(
    const ExternalCatalogApplyContext &context, qulonglong revision,
    const QVariantMap &options) {
    d->catalogRevision = revision;
    d->metadataRevision = context.metadataRevision;
    d->metadataDeferred = context.metadataDeferred;
    d->metadataCompleted = false;
    d->catalogStreaming = options.value(
        QStringLiteral("catalogStreaming")).toBool();
}

void GallerySession::reconcileExternalCatalogCursor(
    const ExternalCatalogApplyContext &context) {
    if (!context.pathChanged || !context.carriesCursor) {
        const int remapped = d->external->rowForEntryId(
            context.previousCursorId);
        setCurrentIndex(remapped >= 0 ? remapped : context.previousIndex);
        return;
    }
    const int rowCount = d->external->rowCount();
    const int remapped = d->external->rowForEntryId(
        context.requestedCursorId);
    const int target = rowCount > 0
        ? qBound(0, remapped >= 0 ? remapped
                                 : context.requestedCursorIndex,
                 rowCount - 1)
        : -1;
    const QString materializedId = entryIdAt(target);
    const QString targetId = materializedId.isEmpty()
        ? context.requestedCursorId : materializedId;
    const bool changed = context.previousIndex != target
        || context.previousCursorId != targetId;
    d->currentIndex = target;
    d->stableCursorEntryId = targetId;
    if (d->viewerOpen && changed) {
        d->external->setViewerIndex(target);
    }
    if (changed) {
        emit currentIndexChanged();
        emit viewerSourceChanged();
    }
}

void GallerySession::finishExternalCatalogApply(
    const ExternalCatalogApplyContext &context) {
    sanitizeViewerPreviousStateForCatalog();
    const bool readyChanged =
        d->catalogReady != context.requestedCatalogReady;
    d->catalogReady = context.requestedCatalogReady;
    emit catalogRevisionChanged();
    if (readyChanged) {
        emit catalogReadyChanged();
    }
}

bool GallerySession::appendExternalCatalog(
    const QVariantList &entries, qulonglong revision, int offset, bool final) {
    if (d->shutdown || !d->external || !d->catalogStreaming
        || revision != d->catalogRevision || entries.isEmpty()
        || offset != d->external->rowCount()) {
        return false;
    }
    if (!d->external->appendCatalog(entries, d->metadataDeferred)) {
        return false;
    }
    if (final) {
        d->catalogStreaming = false;
        if (!d->catalogReady) {
            d->catalogReady = true;
            emit catalogReadyChanged();
        }
    }
    return true;
}

bool GallerySession::applyExternalCatalogRows(
    const QVariantList &entries, qulonglong revision) {
    if (d->shutdown || !d->external || entries.isEmpty()
        || revision != d->catalogRevision) {
        return false;
    }
    const bool applied = d->external->applyCatalogRows(entries, d->metadataDeferred);
    if (applied) remapViewerFitPlan();
    return applied;
}

void GallerySession::setExternalCatalogReady(bool ready) {
    if (d->shutdown || !d->external || d->catalogReady == ready) {
        return;
    }
    d->catalogReady = ready;
    emit catalogReadyChanged();
}

bool GallerySession::applyExternalState(
    const QString &entryId, int cursorIndex,
    const QStringList &selectedEntryIds, qulonglong revision) {
    if (d->shutdown || !d->external ||
        revision < d->selectionRevision) {
        return false;
    }
    const bool selectionChanged = revision == 0
        || d->selectionRevision != revision;
    if (!d->external->applyState(
            entryId, cursorIndex, selectedEntryIds, selectionChanged)) {
        return false;
    }
    setCurrentIndex(d->external->cursorRow());
    if (d->selectionRevision != revision) {
        d->selectionRevision = revision;
        emit selectionRevisionChanged();
    }
    return true;
}

bool GallerySession::applyExternalAppearance(
    const QVariantList &entries, qulonglong revision) {
    // highlightRevision is a content fingerprint, not a monotonic sequence;
    // a valid replacement can therefore be numerically smaller.
    if (d->shutdown || !d->external) {
        return false;
    }
    if (!d->external->applyAppearance(entries)) {
        return false;
    }
    d->highlightRevision = revision;
    return true;
}

bool GallerySession::applyExternalMetadata(
    const QVariantList &entries, qulonglong catalogRevision,
    qulonglong metadataRevision, bool final) {
    if (d->shutdown || !d->external || !d->metadataDeferred
        || catalogRevision != d->catalogRevision
        || metadataRevision != d->metadataRevision) {
        return false;
    }
    if (!d->external->applyMetadata(entries)) {
        return false;
    }
    if (final) {
        d->metadataDeferred = false;
        d->metadataCompleted = true;
    }
    return true;
}

bool GallerySession::applyExternalStateDelta(
    const QString &entryId, int cursorIndex,
    const QVariantList &selectionChanges,
    qulonglong baseSelectionRevision, qulonglong revision) {
    if (d->shutdown || !d->external
        || baseSelectionRevision != d->selectionRevision
        || revision < baseSelectionRevision
        || (!selectionChanges.isEmpty()
            && revision == baseSelectionRevision)) {
        return false;
    }
    if (!d->external->applyStateDelta(entryId, cursorIndex,
                                      selectionChanges)) {
        return false;
    }
    setCurrentIndex(d->external->cursorRow());
    if (d->selectionRevision != revision) {
        d->selectionRevision = revision;
        emit selectionRevisionChanged();
    }
    return true;
}

bool GallerySession::applySnapshot(
    const QString &path, const QVariantList &entries,
    qulonglong catalogRevision, qulonglong selectionRevision) {
    QVariantMap options;
    options.insert(QStringLiteral("currentPath"), path);
    if (!applyExternalCatalog(entries, catalogRevision, options)) {
        return false;
    }
    QStringList selectedIds;
    QString cursorId;
    int cursorIndex = d->currentIndex;
    for (int row = 0; row < entries.size(); ++row) {
        const QVariantMap entry = entries.at(row).toMap();
        if (entry.value(QStringLiteral("selected")).toBool()) {
            selectedIds.append(
                entry.value(QStringLiteral("entryId")).toString());
        }
        if (entry.value(QStringLiteral("cursor")).toBool()) {
            cursorId =
                entry.value(QStringLiteral("entryId")).toString();
            cursorIndex = row;
        }
    }
    return applyExternalState(cursorId, cursorIndex, selectedIds,
                              selectionRevision);
}

bool GallerySession::applySelection(
    const QVariantList &selectedEntryIds, const QString &entryId,
    qulonglong revision) {
    QStringList ids;
    ids.reserve(selectedEntryIds.size());
    for (const QVariant &id : selectedEntryIds) {
        ids.append(id.toString());
    }
    return applyExternalState(entryId, d->currentIndex, ids, revision);
}

int GallerySession::cd(
    const QString &path, const QString &itemToSelect) {
    if (d->shutdown || !d->local) {
        return -1;
    }
    const int index = d->local->cd(path, itemToSelect);
    setCurrentIndex(index);
    return d->currentIndex;
}

QString GallerySession::entryIdAt(int index) const {
    return d->external ? d->external->entryIdAt(index)
                       : d->local ? d->local->entryIdAt(index) : QString();
}

int GallerySession::indexForEntryId(const QString &entryId) const {
    if (entryId.isEmpty()) {
        return -1;
    }
    return d->external ? d->external->rowForEntryId(entryId)
                       : d->local ? d->local->rowForEntryId(entryId) : -1;
}

QString GallerySession::entryNameAt(int index) const {
    return d->external ? d->external->entryNameAt(index)
                       : d->local ? d->local->entryNameAt(index) : QString();
}

QString GallerySession::localPathAt(int index) const {
    return d->external ? d->external->localPathAt(index)
                       : d->local ? d->local->localPathAt(index) : QString();
}

ImageSourceDescriptor GallerySession::imageSourceDescriptorAt(int index) const {
    return d->external ? d->external->imageSourceAt(index) : ImageSourceDescriptor{};
}

QString GallerySession::imageSourceRevisionAt(int index) const {
    if (entryIdAt(index).isEmpty()) return {};
    const QString revision = d->local ? d->local->sourceVersionAt(index)
                                      : imageSourceDescriptorAt(index).contentVersion;
    return revision.isEmpty() ? QString::number(d->catalogRevision) : revision;
}

QSharedPointer<ImageSourceProvider> GallerySession::imageSourceProvider() const {
    return d->imageSourceProvider;
}

bool GallerySession::isImageAt(int index) const {
    return d->external ? d->external->isImageAt(index)
                       : d->local && d->local->isImageAt(index);
}

bool GallerySession::isVideoAt(int index) const {
    return d->external ? d->external->isVideoAt(index)
                       : d->local && d->local->isVideoAt(index);
}

bool GallerySession::isViewableAt(int index) const {
    return isImageAt(index) || (videoPlaybackAvailable() && isVideoAt(index));
}

bool GallerySession::isDirectoryAt(int index) const {
    return d->external ? d->external->isDirectoryAt(index)
                       : d->local && d->local->isDirectoryAt(index);
}

bool GallerySession::isSelectedAt(int index) const {
    QAbstractItemModel *catalog = d->model();
    if (!catalog || index < 0 || index >= catalog->rowCount()) {
        return false;
    }
    const int selectedRole = catalog->roleNames().key(
        QByteArrayLiteral("selectedRole"), -1);
    return selectedRole >= 0
        && catalog->data(catalog->index(index, 0), selectedRole).toBool();
}

QVariantMap GallerySession::highlightStyleAt(int index) const {
    if (d->external) {
        return d->external->highlightStyleAt(index);
    }
    QAbstractItemModel *catalog = d->model();
    if (!catalog || index < 0 || index >= catalog->rowCount()) {
        return {};
    }
    const int imageFileRole = catalog->roleNames().key(
        QByteArrayLiteral("imageFileRole"), -1);
    if (imageFileRole < 0) {
        return {};
    }
    ImageFile *image = qvariant_cast<ImageFile *>(
        catalog->data(catalog->index(index, 0), imageFileRole));
    return image ? image->highlightStyle() : QVariantMap();
}

int GallerySession::sourceIndexAt(int index) const {
    return d->external ? d->external->sourceIndexAt(index)
                       : d->local ? d->local->sourceIndexAt(index) : -1;
}

QSize GallerySession::imageOriginalSizeAt(int index) const {
    return d->external ? d->external->imageOriginalSizeAt(index)
                       : d->local ? d->local->imageOriginalSizeAt(index)
                                  : QSize();
}

QVariantList GallerySession::imageExifAt(int row) const {
    const auto *catalog = d->model();
    if (!catalog || row < 0 || row >= catalog->rowCount()) return {};
    const auto *image = catalog->index(row, 0)
        .data(FileListModel::ImageFileRole).value<ImageFile *>();
    return image ? image->exifList() : QVariantList{};
}

void GallerySession::requestOsdThumbnailAt(int row, int width, int height) {
    if (d->shutdown || !isImageAt(row) || width <= 0 || height <= 0) return;
    auto *catalog = d->model();
    auto *source = dynamic_cast<GalleryCatalogSource *>(catalog);
    if (!source) return;
    auto *image = catalog->index(row, 0)
        .data(FileListModel::ImageFileRole).value<ImageFile *>();
    if (!image) return;
    ImageDecodeRequest request;
    request.info = image->info();
    const QSize bounds(width, height);
    const QSize original = image->fullSize();
    request.targetSize = original.isValid()
        ? original.scaled(bounds, Qt::KeepAspectRatio) : bounds;
    request.checkCache = true;
    request.highPriority = true;
    source->decodeImages({request});
}

int GallerySession::adjacentImageIndex(
    int fromIndex, int direction) const {
    QAbstractItemModel *catalog = d->model();
    const int count = catalog ? catalog->rowCount() : 0;
    if (fromIndex < 0 || fromIndex >= count || direction == 0) {
        return -1;
    }
    const int step = direction < 0 ? -1 : 1;
    for (int row = fromIndex + step; row >= 0 && row < count; row += step) {
        if (isImageAt(row) && !viewerDecodeFailedAt(row)) {
            return row;
        }
    }
    return fromIndex;
}

int GallerySession::adjacentViewableIndex(
    int fromIndex, int direction) const {
    QAbstractItemModel *catalog = d->model();
    const int count = catalog ? catalog->rowCount() : 0;
    if (fromIndex < 0 || fromIndex >= count || direction == 0) {
        return -1;
    }
    const int step = direction < 0 ? -1 : 1;
    for (int row = fromIndex + step; row >= 0 && row < count; row += step) {
        if (isViewableAt(row) && !viewerDecodeFailedAt(row)) {
            return row;
        }
    }
    return fromIndex;
}

QVariantMap GallerySession::videoSourceAt(int index) const {
    if (!videoPlaybackAvailable() || !isVideoAt(index)) {
        return {};
    }
    QVariantMap source;
    source.insert(QStringLiteral("entryId"), entryIdAt(index));
    source.insert(QStringLiteral("catalogRevision"), catalogRevision());
    source.insert(QStringLiteral("path"), localPathAt(index));
    source.insert(QStringLiteral("displayName"), entryNameAt(index));
    const QUrl thumbnailSource = d->external
        ? QUrl(d->external->videoThumbnailUrlAt(index))
        : d->local ? d->local->videoThumbnailSourceAt(index) : QUrl();
    if (!thumbnailSource.isEmpty()) {
        source.insert(QStringLiteral("thumbnailSource"), thumbnailSource);
    }
    const QUrl posterSource = d->external
        ? QUrl(d->external->videoPosterUrlAt(index))
        : d->local ? d->local->videoPosterSourceAt(index) : QUrl();
    if (!posterSource.isEmpty()) {
        source.insert(QStringLiteral("posterSource"), posterSource);
    }

    ImageSourceDescriptor descriptor;
    if (d->external) {
        descriptor = d->external->imageSourceAt(index);
    }
    const QString contentVersion = descriptor.isValid()
        ? descriptor.contentVersion
        : d->local ? d->local->sourceVersionAt(index) : QString();
    if (descriptor.isValid()) {
        source.insert(QStringLiteral("resourceId"), descriptor.resourceId);
        source.insert(QStringLiteral("sourceKey"), descriptor.sourceKey);
        source.insert(QStringLiteral("versionStrength"), descriptor.versionStrength);
        source.insert(QStringLiteral("storageClass"), descriptor.storageClass);
        source.insert(QStringLiteral("accessProfile"), descriptor.accessProfile);
        source.insert(QStringLiteral("displayName"), descriptor.displayName);
        source.insert(QStringLiteral("mimeType"), descriptor.mimeType);
        source.insert(QStringLiteral("size"), descriptor.size);
        source.insert(QStringLiteral("catalogGeneration"),
                      QVariant::fromValue<qulonglong>(descriptor.catalogGeneration));
    }
    if (!contentVersion.isEmpty()) {
        source.insert(QStringLiteral("contentVersion"), contentVersion);
    }
    source.insert(QStringLiteral("sourceKind"),
                  d->external && descriptor.storageClass
                          != QStringLiteral("local")
                      ? QStringLiteral("external")
                      : QStringLiteral("local"));
    QString stableVersion = descriptor.versionStrength
            == QStringLiteral("strong")
        || descriptor.versionStrength == QStringLiteral("local-stat")
        ? descriptor.contentVersion
        : descriptor.contentVersion + QChar(0x1e)
            + QString::number(descriptor.catalogGeneration);
    if (!descriptor.isValid()) {
        stableVersion = contentVersion.isEmpty()
            ? QString::number(catalogRevision())
            : QStringLiteral("local-stat:") + contentVersion;
    }
    const QString identity = entryIdAt(index) + QChar(0x1f)
        + (descriptor.sourceKey.isEmpty() ? localPathAt(index)
                                          : descriptor.sourceKey)
        + QChar(0x1f) + stableVersion;
    source.insert(QStringLiteral("identity"), identity);
    return source;
}

QUrl GallerySession::viewerSourceAt(int index) const {
    return d->external ? QUrl(d->external->bestViewerImageUrlAt(index))
                       : d->local ? d->local->viewerSourceAt(index)
                                  : QUrl();
}

QVariantList GallerySession::viewerSourcesAt(int index) const {
    const QList<QPair<QString, int>> sources = d->external
        ? d->external->viewerImageSourcesAt(index)
        : d->local ? d->local->viewerImageSourcesAt(index)
                   : QList<QPair<QString, int>>();
    QVariantList result;
    result.reserve(sources.size());
    for (const auto &[source, level] : sources) {
        result.append(QVariantMap{
            {QStringLiteral("source"), QUrl(source)},
            {QStringLiteral("level"), level},
        });
    }
    return result;
}

void GallerySession::activateIndex(int index) {
    setCurrentIndex(index);
}

void GallerySession::ensurePreviews() {
    if (d->shutdown) {
        return;
    }
    if (d->external) {
        d->external->ensurePreviews();
    }
    else if (d->local) {
        d->local->ensurePreviews();
    }
}

void GallerySession::requestViewer(int width, int height) {
    if (d->shutdown || !d->viewerOpen) {
        return;
    }
    const QSize size(qMax(0, width), qMax(0, height));
    if (d->external) {
        d->external->requestViewer(d->currentIndex, size);
    }
    else if (d->local) {
        d->local->requestViewer(d->currentIndex, size);
    }
}

QList<int> GallerySession::viewerFitPrefetchRows() const {
    return d->viewerFitPrefetchRows;
}

qint64 GallerySession::viewerFitByteBudget() const {
    return d->external ? d->external->viewerFitByteBudget()
                       : d->local ? d->local->fileListModel()->viewerFitByteBudget() : 0;
}

void GallerySession::setViewerFitPlan(const QList<int> &rows) {
    QList<Private::FitEntry> plan;
    if (d->viewerOpen && !d->shutdown) {
        plan.reserve(rows.size());
        for (int row : rows) plan.append({row, entryIdAt(row), imageSourceRevisionAt(row)});
    }
    if (plan == d->viewerFitPlan) return;
    d->viewerFitPlan = std::move(plan);
    publishViewerFitPlan(true);
}

void GallerySession::remapViewerFitPlan() {
    // An equivalent catalog can keep its in-flight decode requests through
    // a reorder. Their stable identities survive a change of row coordinates.
    if (d->viewerFitPlan.isEmpty()) return;
    QList<int> rows;
    for (const auto &entry : std::as_const(d->viewerFitPlan)) {
        const int row = entryIdAt(entry.row) == entry.id ? entry.row : indexForEntryId(entry.id);
        if (row >= 0 && (isImageAt(row) || (rows.isEmpty() && isVideoAt(row)))) {
            rows.append(row);
        } else if (rows.isEmpty()) {
            break;
        }
    }
    setViewerFitPlan(rows);
}

void GallerySession::publishViewerFitPlan(bool identityChanged) {
    QList<int> rows;
    const bool neighbors = sourceReadsEnabled(d->decodeManager->imageCacheMode()) && viewerFitByteBudget() > 0;
    for (const auto &item : std::as_const(d->viewerFitPlan)) {
        rows.append(item.row);
        if (!neighbors) break;
    }
    if (d->viewerFitPrefetchRows == rows && (!identityChanged || rows.isEmpty())) return;
    d->viewerFitPrefetchRows = std::move(rows);
    emit viewerFitPrefetchRowsChanged();
}

void GallerySession::requestViewerAt(int index, int width, int height) {
    if (d->shutdown || !d->viewerOpen || !isImageAt(index)) {
        return;
    }
    const QSize size(qMax(0, width), qMax(0, height));
    if (d->external) {
        d->external->requestViewerAt(index, size);
    }
    else if (d->local) {
        d->local->requestViewerAt(index, size);
    }
}

void GallerySession::requestPresentedViewerAt(int index, int width, int height) {
    if (d->shutdown || !d->viewerOpen || !isViewableAt(index)) return;
    if (d->external) {
        d->external->requestViewer(index, QSize(qMax(0, width), qMax(0, height)));
    } else if (d->local && isVideoAt(index)) {
        d->local->requestViewer(index, QSize(qMax(0, width), qMax(0, height)));
    } else {
        requestViewerAt(index, width, height);
    }
}

void GallerySession::setViewerPreviousState(
    const QString &previousEntryId,
    const QString &returnEntryId,
    bool locked,
    const QVariantMap &pendingViewport) {
    const QString normalizedReturn = locked ? returnEntryId : QString();
    if (d->viewerPreviousEntryId == previousEntryId
        && d->viewerPreviousReturnEntryId == normalizedReturn
        && d->viewerPreviousLocked == locked
        && d->viewerPreviousViewport == pendingViewport) {
        return;
    }
    d->viewerPreviousEntryId = previousEntryId;
    d->viewerPreviousReturnEntryId = normalizedReturn;
    d->viewerPreviousLocked = locked;
    d->viewerPreviousViewport = pendingViewport;
    emit viewerPreviousStateChanged();
}

void GallerySession::clearViewerPreviousState(bool includeLocked) {
    if (d->viewerPreviousLocked && !includeLocked) {
        return;
    }
    setViewerPreviousState(QString(), QString(), false, QVariantMap());
}

void GallerySession::sanitizeViewerPreviousStateForCatalog() {
    QString previousEntryId = d->viewerPreviousEntryId;
    QString returnEntryId = d->viewerPreviousReturnEntryId;
    QVariantMap pendingViewport = d->viewerPreviousViewport;

    // The baseline forgets a missing ordinary previous image, but a locked
    // identity remains locked and can become valid again after another model
    // refresh.  Stable IDs provide the same behavior without stale indexes.
    if (!d->viewerPreviousLocked && !previousEntryId.isEmpty()
        && indexForEntryId(previousEntryId) < 0) {
        previousEntryId.clear();
    }

    const QString viewportTarget = pendingViewport
        .value(QStringLiteral("targetEntryId")).toString();
    if (!viewportTarget.isEmpty() && indexForEntryId(viewportTarget) < 0) {
        pendingViewport.clear();
    }

    setViewerPreviousState(previousEntryId, returnEntryId,
                           d->viewerPreviousLocked, pendingViewport);
}

namespace {
QVariantMap actionPayload(const GallerySession *session, int index) {
    return {
        {QStringLiteral("entryId"), session->entryIdAt(index)},
        {QStringLiteral("index"), session->sourceIndexAt(index)},
        {QStringLiteral("catalogRevision"), session->catalogRevision()},
    };
}
}

void GallerySession::requestCursor(int index) {
    activateIndex(index);
    if (d->external) {
        emit actionRequested(QStringLiteral("panel.cursor"),
                             actionPayload(this, d->currentIndex));
    }
}

void GallerySession::requestOpen(int index) {
    activateIndex(index);
    if (isImageAt(d->currentIndex)) {
        setViewerOpen(true);
        emit viewerRequested(d->currentIndex, viewerSource());
        return;
    }
    if (d->local && isDirectoryAt(d->currentIndex)) {
        cd(localPathAt(d->currentIndex));
        return;
    }
    if (d->external) {
        emit actionRequested(QStringLiteral("panel.open"),
                             actionPayload(this, d->currentIndex));
    }
}

void GallerySession::requestToggleSelection(int index) {
    activateIndex(index);
    if (d->local) {
        d->local->toggleSelection(d->currentIndex);
        return;
    }
    emit actionRequested(QStringLiteral("panel.toggleSelection"),
                         actionPayload(this, d->currentIndex));
}

bool GallerySession::viewerDecodeFailedAt(int index) const {
    return d->external ? d->external->viewerDecodeFailedAt(index)
        : d->local && d->local->viewerDecodeFailedAt(index);
}

QString GallerySession::viewerRequestStateAt(int index) const {
    if (d->shutdown) {
        return QStringLiteral("idle");
    }
    return d->external ? d->external->viewerRequestStateAt(index)
                       : d->local ? d->local->viewerRequestStateAt(index)
                                  : QStringLiteral("idle");
}

void GallerySession::applySelectionIntent(
    const QStringList &selectedEntryIds,
    const QStringList &deselectedEntryIds) {
    if (d->shutdown || !d->local) {
        return;
    }
    for (const QString &entryId : selectedEntryIds) {
        const int index = indexForEntryId(entryId);
        if (index >= 0 && !isSelectedAt(index)) {
            d->local->setSelection(index, true);
        }
    }
    for (const QString &entryId : deselectedEntryIds) {
        const int index = indexForEntryId(entryId);
        if (index >= 0 && isSelectedAt(index)) {
            d->local->setSelection(index, false);
        }
    }
}

void GallerySession::resetExternalSource() {
    if (d->shutdown || !d->external) {
        return;
    }

    const bool hadPath = !d->currentPath.isEmpty();
    const bool hadCursor = d->currentIndex != -1;
    const bool hadCatalogRevision = d->catalogRevision != 0;
    const bool hadSelectionRevision = d->selectionRevision != 0;

    d->external->resetExternalSource();
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    if (d->videoPlaybackController) {
        d->videoPlaybackController->stop();
    }
#endif
    d->currentPath.clear();
    d->currentIndex = -1;
    d->stableCursorEntryId.clear();
    d->catalogRevision = 0;
    d->catalogUpdatedInPlace = false;
    d->metadataRevision = 0;
    d->metadataDeferred = false;
    d->metadataCompleted = false;
    const bool catalogWasReady = d->catalogReady;
    d->catalogReady = true;
    d->highlightRevision = 0;
    d->selectionRevision = 0;
    clearViewerPreviousState(true);
    d->panelViewportStates.clear();
    restorePanelViewportStateForPath(QString());
    setViewerOpen(false);

    if (hadPath) emit currentPathChanged();
    if (hadCursor) emit currentIndexChanged();
    if (hadCatalogRevision) emit catalogRevisionChanged();
    if (!catalogWasReady) emit catalogReadyChanged();
    if (hadSelectionRevision) emit selectionRevisionChanged();
}

void GallerySession::shutdown() {
    if (d->shutdown) {
        return;
    }
    setViewerOpen(false);
    d->shutdown = true;
#if defined(ZOIN_ENABLE_VIDEO_PLAYBACK)
    if (d->videoPlaybackController) {
        d->videoPlaybackController->stop();
    }
#endif
    if (d->external) {
        d->external->shutdown();
    }
    else if (d->local) {
        d->local->shutdown();
    }
    emit shutdownCompleteChanged();
}

} // namespace ZoinGallery

namespace ZoinGallery {
bool GallerySession::isVectorAt(int index) const {
    return d->external ? d->external->isVectorAt(index) : d->local && d->local->isVectorAt(index);
}
QUrl GallerySession::vectorSourceAt(int index) const {
    return d->external ? d->external->vectorSourceAt(index) : d->local ? d->local->vectorSourceAt(index) : QUrl{};
}
}

namespace ZoinGallery {
void GallerySession::reportVectorFailure(int row, const QUrl &source) {
    if (d->shutdown) return;
    if (d->external) d->external->reportVectorFailure(row, source);
    else if (d->local) d->local->reportVectorFailure(row, source);
}
}
