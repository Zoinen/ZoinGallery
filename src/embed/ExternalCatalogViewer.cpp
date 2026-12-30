#include "ExternalCatalogModelPrivate.h"
#include "ExternalDirectoryPreviews.h"
#include "ExternalCatalogThumbnailPlanner.h"

namespace ZoinGallery {

QString ExternalCatalogModel::viewerImageUrlAt(int row) const {
    if (!validRow(row)) {
        return {};
    }
    const Entry &entry = loadedEntry(row);
    if (!entry.image || entry.thumbnailKind == QStringLiteral("video")) {
        return {};
    }
    if (entry.id == _viewerEntryId) {
        const auto sources = viewerImageSourcesAt(row);
        return sources.isEmpty() ? QString() : sources.constLast().first;
    }
    ImageFile *item = ensureItem(row);
    return item ? item->imageIdUrl() : QString();
}

QString ExternalCatalogModel::bestViewerImageUrlAt(int row) const {
    const auto sources = viewerImageSourcesAt(row);
    return sources.isEmpty() ? QString() : sources.constLast().first;
}

QString ExternalCatalogModel::videoThumbnailUrlAt(int row) const {
    if (!validRow(row) || !isVideoAt(row)) {
        return {};
    }
    const Entry &entry = loadedEntry(row);
    if (!entry.thumbnailProviderId.isEmpty()) {
        return QStringLiteral("image://") + _thumbnailProviderName
            + QLatin1Char('/') + entry.thumbnailProviderId;
    }
    ImageFile *item = ensureItem(row);
    return item ? item->imageIdUrl() : QString();
}

QString ExternalCatalogModel::videoPosterUrlAt(int row) const {
    constexpr auto VideoPosterTransform =
        "video-first-frame-poster-1024-display-v5";
    if (!validRow(row) || !isVideoAt(row) || !_thumbnailCache) {
        return {};
    }
    const Entry &entry = loadedEntry(row);
    const ThumbnailMemoryCache::Handle poster = _thumbnailCache->lookup(
        entry.sourceIdentity, entry.contentVersion, entry.size, QSize(1, 1),
        QString::fromLatin1(VideoPosterTransform));
    if (!poster.isValid() && !_shutdown) {
        ImageDecodeRequest request;
        request.info = ensureItem(row)->info();
        request.info.source = entry.source;
        request.info.path = entry.sourceIdentity;
        request.info.sourceVersionToken = entry.contentVersion;
        request.requestNamespace = _sessionId;
        request.info.requestNamespace = _sessionId;
        _decodeManager->restoreCachedVideoPoster(request);
    }
    return poster.isValid()
        ? QStringLiteral("image://") + _thumbnailProviderName
            + QLatin1Char('/') + poster.providerId
        : QString();
}

QList<QPair<QString, int>> ExternalCatalogModel::viewerImageSourcesAt(
    int row) const {
    if (!validRow(row)) {
        return {};
    }

    QSize viewerSize = _viewerViewportSize;
    const Entry &entry = loadedEntry(row);
    if (!entry.image || entry.thumbnailKind == QStringLiteral("video")) {
        return {};
    }
    const auto plan = _viewerPlans.constFind(entry.id);
    if (plan != _viewerPlans.constEnd()) {
        viewerSize = plan->viewportSize;
    }
    if (isVectorSource(entry.imageInfo)) {
        return entry.vectorSource ? QList<QPair<QString, int>>{{entry.vectorSource->url.toString(), 1}} : QList<QPair<QString, int>>{};
    }
    auto sources = _viewerImageCache.imageSources(
        ensureItem(row), viewerSize,
        [this](ImageDecodeRequest &request) {
            stabilizeViewerFitRequest(request);
        });
    if (std::none_of(sources.cbegin(), sources.cend(),
            [](const auto &source) { return source.second == 0; })) {
        QString providerId = entry.thumbnailProviderId;
        if (providerId.isEmpty() && _thumbnailCache) {
            providerId = _thumbnailCache->lookup(
                entry.sourceIdentity, entry.contentVersion, entry.size,
                QSize(1, 1)).providerId;
        }
        if (!providerId.isEmpty()) {
            sources.prepend({QStringLiteral("image://") + _thumbnailProviderName
                + QLatin1Char('/') + providerId, 0});
        }
    }
    return sources;
}

void ExternalCatalogModel::restoreViewerThumbnail(int row) {
    const Entry &entry = loadedEntry(row);
    if (isVectorSource(entry.imageInfo) || !viewerImageSourcesAt(row).isEmpty()) return;

    ImageDecodeRequest request;
    request.info = ensureItem(row)->info();
    request.info.source = entry.source;
    request.info.path = entry.sourceIdentity;
    request.info.sourceVersionToken = entry.contentVersion;
    request.info.requestNamespace = _sessionId;
    request.requestNamespace = _sessionId;
    request.targetSize = QSize(1, 1);
    request.thumbnailTransformKey =
        QString::fromLatin1(ThumbnailMemoryCache::DefaultTransformKey);
    request.viewerThumbnailRequest = true;
    request.highPriority = true;
    const QString key = thumbnailRequestKey(request);
    if (_viewerThumbnailLookupKey == key) return;
    _viewerThumbnailLookupKey = key;
    _decodeManager->restoreCachedViewerThumbnail(request);
}

bool ExternalCatalogModel::viewerDecodeFailedAt(int row) const {
    if (!validRow(row)) return false;
    const Entry &entry = loadedEntry(row);
    const auto failed = _viewerDecodeFailedVersions.constFind(entry.sourceIdentity);
    return failed != _viewerDecodeFailedVersions.cend()
        && failed.value() == entry.contentVersion;
}

void ExternalCatalogModel::pruneViewerDecodeFailures() {
    for (auto failed = _viewerDecodeFailedVersions.begin();
         failed != _viewerDecodeFailedVersions.end();) {
        const QList<int> rows = sourceRows(failed.key());
        const bool retained = std::any_of(rows.cbegin(), rows.cend(),
            [this, &failed](int row) {
                return loadedEntry(row).contentVersion == failed.value();
            });
        if (retained) ++failed;
        else failed = _viewerDecodeFailedVersions.erase(failed);
    }
}

void ExternalCatalogModel::markViewerDecodeFailed(const QList<int> &rows) {
    bool changed = false;
    QList<int> failedRows;
    QList<int> readyRows;
    for (const int row : rows) {
        if (!validRow(row)
            || loadedEntry(row).thumbnailKind == QStringLiteral("video")) continue;
        const auto sources = viewerImageSourcesAt(row);
        if (std::any_of(sources.cbegin(), sources.cend(),
                        [](const auto &source) { return source.second >= 1; })) {
            // A native/alternate-tier failure cannot invalidate already
            // decoded Fit pixels (including a usable embedded-preview frame).
            readyRows.append(row);
            continue;
        }
        failedRows.append(row);
        if (viewerDecodeFailedAt(row)) continue;
        const Entry &entry = loadedEntry(row);
        _viewerDecodeFailedVersions.insert(entry.sourceIdentity, entry.contentVersion);
        MediaTimingTrace::event(QStringLiteral("qt.gallery.viewer.decode_failed"), {
            {QStringLiteral("message"), QStringLiteral("[FIX:viewer-decode] Excluding undecodable source revision")},
            {QStringLiteral("sourceIdentity"), entry.sourceIdentity},
            {QStringLiteral("contentVersion"), entry.contentVersion},
            {QStringLiteral("row"), row},
        });
        changed = true;
    }
    setViewerRequestState(readyRows, QStringLiteral("ready"));
    setViewerRequestState(failedRows, QStringLiteral("failed"));
    if (changed && !_viewerDecodeReplanScheduled) {
        // One refill for the batch, after callbacks finish, without recursively
        // submitting metadata from inside its own batch publication.
        _viewerDecodeReplanScheduled = true;
        QTimer::singleShot(0, this, [this] {
            _viewerDecodeReplanScheduled = false;
            if (!_shutdown) scheduleViewerDecode();
        });
    }
}

QString ExternalCatalogModel::viewerRequestStateAt(int row) const {
    if (!validRow(row) || !loadedEntry(row).image
        || loadedEntry(row).thumbnailKind == QStringLiteral("video")) {
        return QStringLiteral("idle");
    }
    if (viewerDecodeFailedAt(row)) return QStringLiteral("failed");
    return _viewerRequestStates.value(loadedEntry(row).id,
                                      QStringLiteral("idle"));
}

void ExternalCatalogModel::setViewerRequestState(
    const QList<int> &rows, const QString &state) {
    for (const int row : rows) {
        if (!validRow(row)) {
            continue;
        }
        const QString entryId = loadedEntry(row).id;
        const QString previous = _viewerRequestStates.value(
            entryId, QStringLiteral("idle"));
        if (entryId == _viewerEntryId) {
            _decodeManager->setInteractiveSource(_sessionId,
                state == QStringLiteral("pending")
                    ? loadedEntry(row).sourceIdentity : QString(),
                state == QStringLiteral("pending")
                    ? loadedEntry(row).source.resourceId : QString());
        }
        if (previous == state) {
            continue;
        }
        if (state == QStringLiteral("idle")) {
            _viewerRequestStates.remove(entryId);
        } else {
            _viewerRequestStates.insert(entryId, state);
        }
        emit viewerRequestStateAtChanged(row);
    }
}

void ExternalCatalogModel::clearViewerRequestStates() {
    if (_viewerRequestStates.isEmpty()) {
        return;
    }
    const QStringList entryIds = _viewerRequestStates.keys();
    _viewerRequestStates.clear();
    for (const QString &entryId : entryIds) {
        const int row = rowForEntryId(entryId);
        if (validRow(row)) {
            emit viewerRequestStateAtChanged(row);
        }
    }
}

void ExternalCatalogModel::requestViewer(
    int row, const QSize &requestedViewportSize) {
    if (_shutdown || !validRow(row)
        || (!loadedEntry(row).image && !isVideoAt(row))
        || !requestedViewportSize.isValid()) {
        clearViewer();
        return;
    }

    const bool videoAnchor = isVideoAt(row);
    const QSize viewportSize = videoAnchor && requestedViewportSize.isEmpty()
        ? _lastViewerFitViewportSize : requestedViewportSize;
    const QString entryId = loadedEntry(row).id;
    const bool entryChanged = _viewerEntryId != entryId;
    const bool viewportChanged = _viewerViewportSize != viewportSize;
    if (entryChanged || viewportChanged) {
        invalidateNativeDwell();
    }
    _viewerViewportSize = viewportSize;
    const bool nativeRequest = viewportSize.isEmpty();
    if (!nativeRequest) {
        _lastViewerFitViewportSize = viewportSize;
        _deferredNativeEntryId.clear();
    }
    if (entryChanged || viewportChanged) {
        // Supplemental swipe plans are meaningful only for the viewport and
        // presentation mode which created them.  In particular, a native
        // 0x0 plan must never make a later Fit swipe select level 2, and an
        // older Fit size must not advertise an undersized transition frame.
        _viewerPlans.clear();
    }
    if (entryChanged) {
        _viewerEntryId = entryId;
        _viewerThumbnailLookupKey.clear();
        notifyViewerImageUrlChanged();
    }
    if (!videoAnchor && viewerDecodeFailedAt(row)) {
        setViewerRequestState({row}, QStringLiteral("failed"));
        emit viewerFitPlanned({});
        return;
    }
    const int prefetchCount = nativeRequest ? 5
        : 16;
    // Metadata/retry callbacks replay this retained plan. Until the Fit window
    // has completed its dwell, keep native replay restricted to the selected
    // frame; finishDeferredNativeDwell() widens it to the +/-2 window.
    _viewerPlans.insert(
        entryId, {viewportSize, nativeRequest ? 1 : prefetchCount});
    if (videoAnchor) {
        _decodeManager->setInteractiveSource(_sessionId, {});
        scheduleViewerDecodeAt(row, viewportSize, 16);
        return;
    }
    const int requiredLevel = nativeRequest ? 2 : 1;
    const auto currentSources = viewerImageSourcesAt(row);
    const bool requestedTierReady = std::any_of(
        currentSources.cbegin(), currentSources.cend(),
        [requiredLevel](const auto &source) {
            return source.second == requiredLevel;
        });
    setViewerRequestState(
        {row}, requestedTierReady ? QStringLiteral("ready")
                                  : QStringLiteral("pending"));
    if (nativeRequest) {
        // Native pixels for the active image are presentation-critical: at
        // 100% the Fit fallback is stretched and visibly soft. Decode that one
        // immediately, while retaining the Fit-first dwell for neighbor native
        // prefetch below.
        _deferredNativeEntryId = entryId;
        scheduleViewerDecodeAt(
            row, _lastViewerFitViewportSize, prefetchCount);
        // Submit this after Fit so its newer decode generation remains first
        // in the priority queue when the workers are saturated.
        scheduleViewerDecodeAt(row, viewportSize, 1);
        tryScheduleDeferredNative();
        return;
    }
    scheduleViewerDecodeAt(row, viewportSize, prefetchCount);
}

void ExternalCatalogModel::requestViewerAt(
    int row, const QSize &viewportSize) {
    if (_shutdown || !validRow(row) || !loadedEntry(row).image
        || loadedEntry(row).thumbnailKind == QStringLiteral("video") ||
        !viewportSize.isValid()) {
        return;
    }

    const QString entryId = loadedEntry(row).id;
    const bool nativeRequest = viewportSize.isEmpty();
    const int prefetchCount = entryId == _viewerEntryId
        ? (nativeRequest ? 5 : 16) : 1;
    if (!_viewerPlans.contains(entryId) &&
        _viewerPlans.size() >= 3) {
        const ViewerPlan activePlan = _viewerPlans.value(_viewerEntryId);
        _viewerPlans.clear();
        if (!_viewerEntryId.isEmpty() &&
            activePlan.viewportSize.isValid()) {
            _viewerPlans.insert(_viewerEntryId, activePlan);
        }
    }
    _viewerPlans.insert(
        entryId, {viewportSize,
                  nativeRequest && entryId == _viewerEntryId
                      ? 1 : prefetchCount});
    const int requiredLevel = nativeRequest ? 2 : 1;
    const auto currentSources = viewerImageSourcesAt(row);
    const bool requestedTierReady = std::any_of(
        currentSources.cbegin(), currentSources.cend(),
        [requiredLevel](const auto &source) {
            return source.second == requiredLevel;
        });
    setViewerRequestState(
        {row}, requestedTierReady ? QStringLiteral("ready")
                                  : QStringLiteral("pending"));
    if (nativeRequest && entryId == _viewerEntryId) {
        if (_deferredNativeEntryId != entryId) {
            invalidateNativeDwell();
        }
        _deferredNativeEntryId = entryId;
        scheduleViewerDecodeAt(
            row, _lastViewerFitViewportSize, prefetchCount);
        scheduleViewerDecodeAt(row, viewportSize, 1);
        tryScheduleDeferredNative();
    }
    else {
        scheduleViewerDecodeAt(row, viewportSize, prefetchCount);
    }
}

void ExternalCatalogModel::setViewerIndex(int row) {
    if (_shutdown || !validRow(row)
        || (!loadedEntry(row).image && !isVideoAt(row))) {
        clearViewer();
        return;
    }

    const QString entryId = loadedEntry(row).id;
    if (_viewerEntryId == entryId) {
        scheduleViewerDecode();
        return;
    }

    invalidateNativeDwell();
    _viewerEntryId = entryId;
    _viewerThumbnailLookupKey.clear();
    _viewerPlans.clear();
    if (isVideoAt(row)) {
        _deferredNativeEntryId.clear();
        _decodeManager->setInteractiveSource(_sessionId, {});
        if (_viewerViewportSize.isEmpty())
            _viewerViewportSize = _lastViewerFitViewportSize;
    }
    if (_viewerViewportSize.isValid()) {
        const int prefetchCount = _viewerViewportSize.isEmpty() ? 1 : 16;
        _viewerPlans.insert(
            entryId, {_viewerViewportSize, prefetchCount});
    }
    notifyViewerImageUrlChanged();
    scheduleViewerDecode();
}

void ExternalCatalogModel::clearViewer() {
    const bool hadViewer = !_viewerEntryId.isEmpty();
    _decodeManager->cancelViewerRequests(_sessionId);
    _pendingViewerRequests.clear();
    _deferredNativeEntryId.clear();
    invalidateNativeDwell();
    _viewerEntryId.clear();
    _viewerThumbnailLookupKey.clear();
    _decodeManager->setViewerDemand(_sessionId, {});
    _decodeManager->setInteractiveSource(_sessionId, {});
    _viewerViewportSize = {};
    _viewerPlans.clear();
    emit viewerFitPlanned({});
    clearViewerRequestStates();
    if (hadViewer) {
        notifyViewerImageUrlChanged();
    }
}

qsizetype ExternalCatalogModel::viewerFitFrameCount() const {
    return _viewerImageCache.viewerImageCount();
}

qsizetype ExternalCatalogModel::viewerNativeFrameCount() const {
    return _viewerImageCache.fullSizeImageCount();
}

qint64 ExternalCatalogModel::viewerFitRetainedBytes() const {
    return _viewerImageCache.fitRetainedBytes();
}

qint64 ExternalCatalogModel::viewerNativeRetainedBytes() const {
    return _viewerImageCache.nativeRetainedBytes();
}

qint64 ExternalCatalogModel::viewerFitByteBudget() const {
    return _viewerImageCache.fitByteBudget();
}

qint64 ExternalCatalogModel::viewerNativeByteBudget() const {
    return _viewerImageCache.nativeByteBudget();
}

qsizetype ExternalCatalogModel::metadataPendingRequestCount() const {
    return _metadataPendingVersions.size();
}

qsizetype ExternalCatalogModel::metadataPeakPendingRequestCount() const {
    return _metadataPeakPending;
}

quint64 ExternalCatalogModel::metadataSubmittedBatchCount() const {
    return _metadataSubmittedBatches;
}

void ExternalCatalogModel::decodeImages(
    const QList<ImageDecodeRequest> &requests) {
    if (_shutdown || !_thumbnailsEnabled) return;
    if (_previewReadsSuspended) {
        // Geometry-ready visible cells may use existing RAM pixels while a
        // retained snapshot has no read authority. Never enqueue a miss.
        for (const auto &request : requests) {
            for (int row : sourceRows(request.info.path)) adoptCachedThumbnail(row);
        }
        return;
    }
    ExternalCatalogThumbnailPlanner planner(*this, requests);
    planner.run();
}

void ExternalCatalogModel::requestImageMetadata(
    const QList<int> &rows, bool highPriority, bool catalogWide) {
    if (_shutdown || _previewReadsSuspended || !_thumbnailsEnabled) {
        return;
    }

    const auto normalizedRows = [this](const QList<int> &requested) {
        QList<int> result;
        result.reserve(requested.size());
        QSet<int> seen;
        for (const int row : requested) {
            if (!validRow(row) || seen.contains(row)) {
                continue;
            }
            seen.insert(row);
            result.append(row);
        }
        return result;
    };

    const QList<int> normalized = normalizedRows(rows);

    // Masonry sends an additional empty catalogWide request after its
    // visible and overscan requests. Do not let that marker erase the active
    // overscan window.
    if (!catalogWide || !rows.isEmpty()) {
        if (highPriority) {
            _hasViewportDemand = true;
            _metadataVisibleRows = normalized;
            _metadataLastVisibleRows = QSet<int>(
                _metadataVisibleRows.cbegin(),
                _metadataVisibleRows.cend());
            QSet<QString> visibleSources;
            for (const int row : normalized)
                visibleSources.insert(loadedEntry(row).sourceIdentity);
            _decodeManager->setViewportDemand(_sessionId, visibleSources);
            _probeVisibleRows = normalized;
        }
        else {
            _metadataOverscanRows = normalized;
            _metadataLastOverscanRows = QSet<int>(normalized.cbegin(), normalized.cend());
            _probeOverscanRows = normalized;
        }
        enqueueProbeRows(normalized, highPriority);
    }
    // Every renderer pass starts with its visible request. Fixed modes never
    // send the trailing catalogWide marker, so this pauses (without losing
    // the scan cursor) any Masonry background walk after a mode switch.
    // Masonry sends catalogWide synchronously before the zero-delay pump and
    // therefore re-enables the same generation without churn.
    _catalogMetadataRequested = catalogWide;
    if (catalogWide) {
        // A direct-local catalog keeps the historical viewport-first
        // metadata pipeline.  Starting an otherwise empty probe pass here
        // would call beginCatalogFitPass(), emit a catalog-wide dataChanged,
        // and let that follow-up layout pass revoke the Masonry metadata
        // lease.  The embedded-first barrier is exclusively a policy for
        // sources whose bytes are expensive to obtain.
        _catalogProbeRequested = std::any_of(
            _entries.cbegin(), _entries.cend(), [](const Entry &entry) {
                return entry.image && entry.thumbnailKind != QStringLiteral("video") && entry.source.isValid() &&
                    expensiveSource(entry.source);
            });
    }
    scheduleProbePump();
    const bool hasProbeEligibleRow = std::any_of(
        normalized.cbegin(), normalized.cend(), [this](int row) {
            return validRow(row) && probeResolvedFor(loadedEntry(row));
        });
    if (!_catalogProbeRequested || _probePassComplete ||
        hasProbeEligibleRow) {
        scheduleMetadataPump();
    }
}

void ExternalCatalogModel::cancelAllRunners() {
    _decodeManager->cancelRequests(_sessionId);
    if (_thumbnailCache) {
        _thumbnailCache->cancelRequests(_sessionId);
    }
    resetMetadataPlanner();
    resetProgressivePipeline();
    _pendingViewerRequests.clear();
    _pendingThumbnailRequests.clear();
    _sourceDecodeRetryAttempts.clear();
    _sourceDecodeRetryScheduled.clear();
    _backgroundDecodeRetries.clear();
    _backgroundMetadataRetries.clear();
    _backgroundRetryTimer.stop();
    invalidateNativeDwell();
}

void ExternalCatalogModel::cancelAllDecodeRunners() {
    // MasonryLayout calls this before replacing DPR/geometry-specific tiles.
    // Expensive source reads/materializations remain reusable across a small
    // layout or DPR change. Their stale presentation subscriber is forgotten
    // below, while completion may still populate a covering tier.
    const bool hasExpensiveSource = std::any_of(
        _entries.cbegin(), _entries.cend(), [](const Entry &entry) {
            return entry.image && entry.thumbnailKind != QStringLiteral("video") && expensiveSource(entry.source);
        });
    if (!hasExpensiveSource) {
        // A local read/decode already running is also useful cache work.
        // Canceling it on every layout lease can starve large PNGs forever.
        // Drop obsolete queued work to keep the queue bounded, but let the
        // configured worker count finish its existing immutable tiers.
        const auto canceled =
            _decodeManager->cancelQueuedPanelThumbnailRequests(_sessionId);
        for (const auto &request : canceled) {
            releaseFailedThumbnailRequest(request, true);
        }
    }
    // When running work remains alive, its shared-cache Owner admission must
    // remain alive with it. Dropping only that admission would let the same
    // stable tier become Owner again and launch a duplicate decode after every
    // geometry/DPR lease change. This map is merely the stale local waiter;
    // the completing owner will still publish into ThumbnailMemoryCache.
    _pendingThumbnailRequests.clear();
}

bool ExternalCatalogModel::preserveViewStateOnReset() const {
    return true;
}

void ExternalCatalogModel::shutdown() {
    if (_shutdown) {
        return;
    }
    _shutdown = true;
    if (_directoryPreviews) _directoryPreviews->clear();
    _decodeManager->cancelRequests(_sessionId);
    if (_thumbnailCache) {
        _thumbnailCache->cancelRequests(_sessionId);
    }
    resetMetadataPlanner();
    resetProgressivePipeline();
    _pendingViewerRequests.clear();
    _pendingThumbnailRequests.clear();
    _sourceDecodeRetryAttempts.clear();
    _sourceDecodeRetryScheduled.clear();
    _backgroundDecodeRetries.clear();
    _backgroundMetadataRetries.clear();
    _backgroundRetryTimer.stop();
    _viewerPlans.clear();
    clearViewer();
    _viewerImageCache.clear();
    deleteRetiredItems();
    for (Entry &entry : _entries) {
        clearPublishedImage(entry);
    }
}


} // namespace ZoinGallery

namespace ZoinGallery {
bool ExternalCatalogModel::isVectorAt(int row) const {
    return validRow(row) && isVectorSource(loadedEntry(row).imageInfo);
}
QUrl ExternalCatalogModel::vectorSourceAt(int row) const {
    return validRow(row) && loadedEntry(row).vectorSource
        ? loadedEntry(row).vectorSource->url : QUrl{};
}
} // namespace ZoinGallery
