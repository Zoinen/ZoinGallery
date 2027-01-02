#ifndef MASONRYLAYOUT_H
#define MASONRYLAYOUT_H

#include <QQuickItem>
#include <QAbstractItemModel>
#include <QCache>
#include <QHash>
#include <QFont>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QVariantList>
#include <QVariantMap>
#include <QVector>

#include <atomic>
#include <memory>
#include <utility>

#include "GalleryDelegateItem.h"
#include "GalleryDelegatePool.h"
#include "GalleryGeometryIndex.h"
#include "GalleryGroupIndex.h"
#include "GalleryLayoutEngine.h"
#include "GalleryViewportMaterializer.h"
#include "GalleryThumbnailPlanner.h"
#include "MasonryLayoutQuickSearch.h"
#include "ImageFile.h"

#include <ZoinGallery/GallerySession.h>

struct GalleryViewportMotionState;

class MasonryLayout : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(PresentationMode presentationMode READ presentationMode WRITE setPresentationMode NOTIFY presentationModeChanged)
    Q_PROPERTY(int columnCount READ columnCount WRITE setColumnCount NOTIFY columnCountChanged)
    Q_PROPERTY(qreal density READ density WRITE setDensity NOTIFY densityChanged)
    Q_PROPERTY(int targetExtent READ targetExtent WRITE setTargetExtent NOTIFY targetExtentChanged)
    Q_PROPERTY(int windowTopIndex READ windowTopIndex WRITE setWindowTopIndex NOTIFY windowTopIndexChanged)
    Q_PROPERTY(QVariantList visibleIndexes READ visibleIndexes NOTIFY visibleIndexesChanged)
    Q_PROPERTY(QVariantList overscanIndexes READ overscanIndexes NOTIFY overscanIndexesChanged)
    Q_PROPERTY(QVariantList layoutBands READ layoutBands NOTIFY layoutBandsChanged)
    Q_PROPERTY(QVariantList groupRanges READ groupRanges WRITE setGroupRanges NOTIFY groupRangesChanged)
    Q_PROPERTY(QVariantList groupHeaderGeometries READ groupHeaderGeometries NOTIFY groupHeaderGeometriesChanged)
    Q_PROPERTY(QVariantList visibleGroupHeaderGeometries READ visibleGroupHeaderGeometries NOTIFY groupHeaderGeometriesChanged)
    Q_PROPERTY(qreal groupHeaderHeight READ groupHeaderHeight WRITE setGroupHeaderHeight NOTIFY groupHeaderHeightChanged)
    Q_PROPERTY(qreal groupHeaderTopSpacing READ groupHeaderTopSpacing NOTIFY devicePixelRatioChanged)
    Q_PROPERTY(QVariantList groups READ groups WRITE setGroups NOTIFY groupsChanged)
    Q_PROPERTY(QString groupStateKey READ groupStateKey WRITE setGroupStateKey
               NOTIFY groupStateKeyChanged)
    Q_PROPERTY(ZoinGallery::GallerySession *groupSession
               READ groupSession WRITE setGroupSession
               NOTIFY groupSessionChanged)
    Q_PROPERTY(bool thumbnailsEnabled READ thumbnailsEnabled
               WRITE setThumbnailsEnabled NOTIFY thumbnailsEnabledChanged)
    Q_PROPERTY(QVariantList visibleGroupHeaders READ visibleGroupHeaders
               NOTIFY groupHeadersChanged)
    Q_PROPERTY(quint64 layoutRevision READ layoutRevision NOTIFY layoutRevisionChanged)
    // A lightweight diagnostic counter also gives tests a deterministic way
    // to reject presentation changes which populate a disposable viewport
    // before committing the final anchored one.
    Q_PROPERTY(quint64 delegateCommitRevision READ delegateCommitRevision)
    Q_PROPERTY(quint64 iconCaptionMeasurementCount READ iconCaptionMeasurementCount)
    Q_PROPERTY(int targetHeight READ targetHeight WRITE setTargetHeight NOTIFY targetHeightChanged)
    Q_PROPERTY(qreal contentY READ contentY WRITE setContentY NOTIFY contentYChanged)
    Q_PROPERTY(qreal overscrollLimit READ overscrollLimit WRITE setOverscrollLimit NOTIFY overscrollLimitChanged)
    Q_PROPERTY(bool scrollAnimationRunning READ scrollAnimationRunning
               WRITE setScrollAnimationRunning NOTIFY scrollAnimationRunningChanged)
    Q_PROPERTY(qreal contentHeight READ contentHeight NOTIFY contentHeightChanged)
    Q_PROPERTY(QAbstractItemModel *model READ model WRITE setModel NOTIFY modelChanged)
    Q_PROPERTY(QQmlComponent *delegate MEMBER _delegate)
    Q_PROPERTY(QQmlComponent *masonryDelegate MEMBER _masonryDelegate)
    Q_PROPERTY(QQmlComponent *columnsDelegate MEMBER _columnsDelegate)
    Q_PROPERTY(QQmlComponent *detailsDelegate MEMBER _detailsDelegate)
    Q_PROPERTY(QQmlComponent *gridDelegate MEMBER _gridDelegate)
    Q_PROPERTY(QQmlComponent *iconsDelegate MEMBER _iconsDelegate)
    Q_PROPERTY(int currentIndex READ currentIndex WRITE setCurrentIndex NOTIFY currentIndexChanged)
    Q_PROPERTY(int currentImageIndex READ currentImageIndex WRITE setCurrentImageIndex NOTIFY currentImageIndexChanged)
    Q_PROPERTY(QQuickItem *currentItem READ currentItem NOTIFY currentIndexChanged)
    Q_PROPERTY(int spacing READ spacing WRITE setSpacing NOTIFY spacingChanged)
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(int imageCount READ imageCount NOTIFY imageCountChanged)
    Q_PROPERTY(MasonryLayoutQuickSearch *quickSearch READ quickSearch NOTIFY quickSearchChanged)
    Q_PROPERTY(bool needScroll READ needScroll NOTIFY needScrollChanged)
    Q_PROPERTY(bool listView READ listView WRITE setListView NOTIFY listViewChanged)
    Q_PROPERTY(bool showTransparentGrid READ showTransparentGrid WRITE setShowTransparentGrid NOTIFY showTransparentGridChanged)
    Q_PROPERTY(bool animateResizing READ animateResizing WRITE setAnimateResizing NOTIFY animateResizingChanged)
    Q_PROPERTY(int listRowHeight READ listRowHeight NOTIFY listRowHeightChanged)
    Q_PROPERTY(QVariantList currentImageExif READ currentImageExif NOTIFY currentIndexChanged)
    Q_PROPERTY(QQuickItem *viewport READ viewport NOTIFY viewportChanged)
    Q_PROPERTY(QPointF parentPixelGridOffset READ parentPixelGridOffset NOTIFY parentPixelGridOffsetChanged)
    Q_PROPERTY(QPointF viewportSceneOrigin READ viewportSceneOrigin NOTIFY viewportSceneOriginChanged)
    Q_PROPERTY(bool persistSettings MEMBER _persistSettings)
    Q_PROPERTY(bool containedPreview READ containedPreview WRITE setContainedPreview NOTIFY containedPreviewChanged)
    Q_PROPERTY(qreal devicePixelRatio READ devicePixelRatio WRITE setDevicePixelRatio NOTIFY devicePixelRatioChanged)
    Q_PROPERTY(QFont iconLabelFont READ iconLabelFont WRITE setIconLabelFont NOTIFY iconLabelFontChanged)
    Q_PROPERTY(qreal cellHorizontalPadding READ cellHorizontalPadding WRITE setCellHorizontalPadding NOTIFY cellHorizontalPaddingChanged)
    Q_PROPERTY(qreal cellVerticalPadding READ cellVerticalPadding WRITE setCellVerticalPadding NOTIFY cellVerticalPaddingChanged)
    Q_PROPERTY(qreal cellCaptionSpacing READ cellCaptionSpacing WRITE setCellCaptionSpacing NOTIFY cellCaptionSpacingChanged)
    // Embedders which hide a path-replacement transaction may stage delegate
    // rebinding in the polish pass. Geometry, hit testing and the current model
    // still change synchronously; only QML visual-slot population moves to the
    // guaranteed pre-render phase.
    Q_PROPERTY(bool deferDelegateRefreshOnReset
               READ deferDelegateRefreshOnReset
               WRITE setDeferDelegateRefreshOnReset
               NOTIFY deferDelegateRefreshOnResetChanged)

    Q_PROPERTY(qreal paddingLeft READ paddingLeft WRITE setPaddingLeft NOTIFY paddingLeftChanged)
    Q_PROPERTY(qreal paddingRight READ paddingRight WRITE setPaddingRight NOTIFY paddingRightChanged)
    Q_PROPERTY(qreal paddingTop READ paddingTop WRITE setPaddingTop NOTIFY paddingTopChanged)
    Q_PROPERTY(qreal paddingBottom READ paddingBottom WRITE setPaddingBottom NOTIFY paddingBottomChanged)

public:
    bool rewrapInProgress() const { return _rewrapDepth > 0; }
    void setViewportMotionState(std::shared_ptr<GalleryViewportMotionState> state) {
        _viewportMotionState = std::move(state);
    }
    void clearViewportMotionState(const std::shared_ptr<GalleryViewportMotionState> &owner) {
        if (_viewportMotionState == owner) _viewportMotionState.reset();
    }
    enum PresentationMode {
        Masonry = 0,
        Columns,
        Details,
        Grid,
        Icons,
    };
    Q_ENUM(PresentationMode)

    enum NavigationDirection {
        NavigateLeft = 0,
        NavigateRight,
        NavigateUp,
        NavigateDown,
    };
    Q_ENUM(NavigationDirection)

    explicit MasonryLayout(QQuickItem *parent = nullptr);
    ~MasonryLayout() override;
    void componentComplete() override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;
    QPointF parentPixelGridOffset() const { return _parentPixelGridOffset; }
    QPointF viewportSceneOrigin() const { return _viewportSceneOrigin; }
    bool containedPreview() const { return _containedPreview; }
    void setContainedPreview(bool value);

    Q_INVOKABLE QQuickItem *itemAt(qreal x, qreal y) const;
    Q_INVOKABLE QQuickItem *itemForIndex(int index) const;
    Q_INVOKABLE int indexAt(qreal x, qreal y) const;
    Q_INVOKABLE int indexAtViewport(qreal x, qreal y) const;
    Q_INVOKABLE QVariantList indexesInViewportRect(qreal x, qreal y, qreal width, qreal height) const;
    Q_INVOKABLE QRectF indexGeometry(int index) const;
    // Content coordinates, without the active camera correction used by hit
    // testing. The layout index bounds work to this synchronization window.
    QList<int> viewportMotionCandidates(const QRectF &contentRect) const;
    bool isMotionDelegatePrepared(int index) const;
    void prepareViewportMotionTarget(qreal targetY);
    Q_INVOKABLE bool indexIntersectsViewport(int index) const;
    Q_INVOKABLE QVariantList metadataDemandIndexes() const;
    Q_INVOKABLE QPoint missingScrollRows(qreal offset) const;
    Q_INVOKABLE QRectF indexPreviewGeometry(int index) const;
    Q_INVOKABLE QString indexImageIdUrl(int index) const;
    Q_INVOKABLE QString indexText(int index) const;
    Q_INVOKABLE QString indexFullPath(int index) const;
    Q_INVOKABLE QSize indexOriginalSize(int index) const;
    Q_INVOKABLE QVariantMap indexExif(int index) const;
    Q_INVOKABLE int nextImageIndex(bool forward, bool moveToEnd);
    Q_INVOKABLE int neighborIndex(int index, NavigationDirection direction) const;
    Q_INVOKABLE int groupBoundaryIndex(
        int index, qreal anchorX, bool forward) const;
    Q_INVOKABLE bool toggleGroup(const QString &key);
    Q_INVOKABLE bool setGroupCollapsed(const QString &key, bool collapsed);
    Q_INVOKABLE bool isGroupCollapsed(const QString &key) const;
    Q_INVOKABLE int groupForIndex(int index) const;
    Q_INVOKABLE int nearestVisibleIndexOutsideGroup(
        int index, const QString &key, bool forward) const;
    Q_INVOKABLE int nearestVisibleIndex(int index, bool forward) const;
    Q_INVOKABLE QVariantList visibleIndexesInRange(int first, int last) const;
    Q_INVOKABLE int pageIndex(int index, NavigationDirection direction) const;
    Q_INVOKABLE QVariantMap navigationTarget(
        int index, NavigationDirection direction, bool page = false) const;
    Q_INVOKABLE QVariantMap masonryPagePlan(
        int currentIndex, qreal anchorX, qreal itemViewportY,
        qreal plannedContentY, qreal rowViewportY, int direction,
        qreal preferredDistance) const;
    Q_INVOKABLE int windowTopIndexForIndex(int index) const;
    // Exact logical-pixel pitch used by the fixed Columns strip. Exposing
    // the layout-owned value keeps keyboard viewport quantization on the same
    // device-pixel lattice as delegate geometry.
    Q_INVOKABLE qreal columnStride() const;
    Q_INVOKABLE qreal columnViewportWidth() const;
    Q_INVOKABLE qreal alignedDetailsOffset(qreal offset, int direction) const;
    Q_INVOKABLE qreal pathViewportOffset(qreal offset, int cursorIndex) const;

    Q_INVOKABLE void preserveCurrentItemPositionForNextModelReset();
    Q_INVOKABLE void reReadAndDecodeThumbnails();
    Q_INVOKABLE void zoomIn();
    Q_INVOKABLE void zoomOut();

    Q_INVOKABLE void setScrollingMode(bool scrollingMode, int direction = 0);
    // A presentation switch changes the native strategy, density, insets and
    // often the anchored viewport geometry in one semantic operation.  Hosts
    // can bracket those declarative writes so every setter is committed by
    // one final rewrap instead of exposing intermediate layouts.
    Q_INVOKABLE void beginLayoutUpdate();
    Q_INVOKABLE void endLayoutUpdate();
    // Stage the destination cursor and viewport before an external model
    // reset. The reset then lays out only the final visible/overscan window
    // instead of first populating delegates at the previous path's offset.
    Q_INVOKABLE void prepareViewportForModelReset(
        int cursorIndex, qreal savedOffset, bool restoreSavedOffset);
    PresentationMode presentationMode() const;
    void setPresentationMode(PresentationMode mode);

    int columnCount() const;
    void setColumnCount(int columnCount);

    qreal density() const;
    void setDensity(qreal density);

    int targetExtent() const;
    void setTargetExtent(int targetExtent);

    int windowTopIndex() const;
    void setWindowTopIndex(int index);

    QVariantList visibleIndexes() const;
    QVariantList overscanIndexes() const;
    QVariantList layoutBands() const;
    QVariantList groupRanges() const;
    void setGroupRanges(const QVariantList &ranges);
    QVariantList groupHeaderGeometries() const;
    QVariantList visibleGroupHeaderGeometries() const;
    qreal groupHeaderHeight() const;
    qreal groupHeaderTopSpacing() const;
    void setGroupHeaderHeight(qreal height);
    QVariantList groups() const;
    void setGroups(const QVariantList &groups);
    QString groupStateKey() const;
    void setGroupStateKey(const QString &key);
    ZoinGallery::GallerySession *groupSession() const;
    void setGroupSession(ZoinGallery::GallerySession *session);
    bool thumbnailsEnabled() const;
    void setThumbnailsEnabled(bool enabled);
    QVariantList visibleGroupHeaders() const;
    quint64 layoutRevision() const;
    quint64 delegateCommitRevision() const;

    int targetHeight() const;
    void setTargetHeight(int newTargetHeight);

    qreal contentY() const;
    void setContentY(qreal newContentY);
    qreal overscrollLimit() const;
    void setOverscrollLimit(qreal limit);
    bool scrollAnimationRunning() const { return _scrollAnimationRunning; }
    void setScrollAnimationRunning(bool running);

    qreal contentHeight() const;

    QAbstractItemModel *model() const;
    void setModel(QAbstractItemModel *newModel);

    int currentIndex() const;
    void setCurrentIndex(int newCurrentIndex);

    int spacing() const;
    void setSpacing(int newSpacing);

    QQuickItem *currentItem() const;

    int count() const;

    MasonryLayoutQuickSearch *quickSearch() const;

    bool needScroll() const;

    bool listView() const;
    void setListView(bool isListView);

    int imageCount() const;

    int currentImageIndex() const;
    void setCurrentImageIndex(int newCurrentImageIndex);

    bool showTransparentGrid() const;
    void setShowTransparentGrid(bool newShowTransparentGrid);

    bool animateResizing() const;
    void setAnimateResizing(bool newAnimateResizing);

    qreal paddingLeft() const;
    void setPaddingLeft(qreal newPaddingLeft);

    qreal paddingRight() const;
    void setPaddingRight(qreal newPaddingRight);

    qreal paddingTop() const;
    void setPaddingTop(qreal newPaddingTop);

    qreal paddingBottom() const;
    void setPaddingBottom(qreal newPaddingBottom);

    qreal width() const;
    int listRowHeight() const;
    QVariantList currentImageExif() const;

    QQuickItem *viewport() const;

    qreal devicePixelRatio() const;
    void setDevicePixelRatio(qreal value);
    QFont iconLabelFont() const;
    qreal cellHorizontalPadding() const { return _cellHorizontalPadding; }
    void setCellHorizontalPadding(qreal padding);
    qreal cellVerticalPadding() const { return _cellVerticalPadding; }
    void setCellVerticalPadding(qreal padding);
    qreal cellCaptionSpacing() const { return _cellCaptionSpacing; }
    void setCellCaptionSpacing(qreal spacing);
    void setIconLabelFont(const QFont &font);
    quint64 iconCaptionMeasurementCount() const { return _iconCaptionMeasurementCount; }
    bool deferDelegateRefreshOnReset() const;
    void setDeferDelegateRefreshOnReset(bool defer);

signals:
    void containedPreviewChanged();
    void presentationModeChanged();
    void columnCountChanged();
    void densityChanged();
    void targetExtentChanged();
    void windowTopIndexChanged();
    void visibleIndexesChanged();
    void overscanIndexesChanged();
    void layoutBandsChanged();
    // Bracket the complete geometry/extent/viewport-anchor transaction.
    void rewrapAboutToBegin();
    void rewrapFinished();
    void metadataDemandChanged();
    void groupRangesChanged();
    void groupHeaderGeometriesChanged();
    void groupHeaderHeightChanged();
    void groupsChanged();
    void groupStateKeyChanged();
    void groupSessionChanged();
    void thumbnailsEnabledChanged();
    void groupHeadersChanged();
    void layoutRevisionChanged();
    void targetHeightChanged();
    void contentYChanged();
    void overscrollLimitChanged();
    void scrollAnimationRunningChanged();
    void contentHeightChanged();
    void modelChanged();

    void currentIndexChanged();

    void spacingChanged();

    void countChanged();

    void layoutReset();

    void quickSearchChanged();

    void needScrollChanged();

    void listViewChanged();

    void imageCountChanged();

    void currentImageIndexChanged();

    void showTransparentGridChanged();

    void animateResizingChanged();

    void paddingLeftChanged();

    void paddingRightChanged();

    void paddingTopChanged();

    void paddingBottomChanged();

    void listRowHeightChanged();

    void viewportChanged();
    void devicePixelRatioChanged();
    void parentPixelGridOffsetChanged();
    void viewportSceneOriginChanged();
    void iconLabelFontChanged();
    void cellHorizontalPaddingChanged();
    void cellVerticalPaddingChanged();
    void cellCaptionSpacingChanged();
    void deferDelegateRefreshOnResetChanged();

private slots:
    // ZZ: This should be done in embedded view every time
    void onThumbnailReadFinished(bool animate = true);

private:
    friend class MasonryLayoutQuickSearch;
    friend class MasonryLayoutModesTest;

    void updatePolish() override;

    struct MasonryBrick {
        QSizeF originalSize;
        bool temporaryLineBreakAfter = false;
        bool lineBreakAfter = false;

        QSizeF normalizedSize;
        qreal x = 0;
        qreal y = 0;
        int row = 0;
        int column = 0;
        BrickItem *item = nullptr;
        // Catalog resets can retire a facade before the next viewport commit.
        QPointer<ImageFile> image;
        int globalIndex = -1;
        QRectF previewGeometry;
        QString iconLabelText;
        quint64 iconLabelStyleRevision = 0;
        size_t iconLabelNameHash = 0;
        qreal iconLabelWidth = 0;
        int iconLabelPresentationMode = -1;
        QSize lastPlannedTargetSize;
        QString lastPlannedTransformKey;
        QString lastPlannedSourcePath;
        QDateTime lastPlannedModified;
        qint64 lastPlannedFileSize = -1;
        QString lastPlannedVersionToken;
        // External catalogs expose these values as cheap model roles. Keep
        // them with the geometry so no presentation mode has to construct one
        // ImageFile QObject per catalog row during a reset.
        QString modelIdentity;
        QString modelPath;
        QString modelText;
        QSize modelKnownSize;
        bool modelMetadataSettled = false;
        // Publication state, not metadata availability: opened by a row commit.
        bool masonryGeometryReady = true;
        int modelSourceIndex = -1;
        bool modelIsImage = false;
        bool modelIsFolder = false;
        quint64 modelVisualRevision = 1;

        QRectF geometry() const;
        QSize thumbnailSize(int spacing) const;
    };

    struct DelegateCommitContext;
    struct DelegateRowCommit;
    struct IncrementalModelChangeContext;
    struct MasonryPageState;
    struct ModelDelta;
    struct ModelResetTrace;
    struct RewrapTrace;
    struct ViewportAnchor;

    using LayoutBand = ZoinGallery::GalleryLayoutBand;

    BrickItem *createComponent(
        PresentationMode mode,
        const QVariantMap &initialProperties = {});
    QQmlComponent *delegateComponent(PresentationMode mode) const;

    bool isEmbedded() const;
    void requestRewrap(bool animate = true);
    void capturePresentationViewportAnchor(qreal *viewportY,
                                           bool *wasVisible) const;
    void completePresentationModeChange(qreal previousCurrentViewportY,
                                        bool previousCurrentWasVisible);
    void rewrap(bool animate = true);
    void rewrapFixed(bool animate, RewrapTrace *trace);
    void rewrapSparseMasonry(bool animate, qreal currentIndexOffset);
    void rewrapMasonry(bool animate, qreal currentIndexOffset);
    void rewrapGroupedMasonry(bool animate, qreal currentIndexOffset);
    ViewportAnchor fixedViewportAnchor(bool preserve) const;
    void updateFixedContentExtent(
        const ZoinGallery::GalleryFixedLayoutPlan &plan);
    void restoreFixedViewportAnchor(const ViewportAnchor &anchor);
    void commitFixedViewport(qreal oldContentY, bool animate,
                             RewrapTrace *trace);
    void traceFixedRewrap(const RewrapTrace &trace) const;
    bool applyPreparedResetViewport();
    void calcFixedLayout();
    void prepareIconCaptionMetrics();
    QString fittedCaption(const QString &text, qreal width) const;
    void updateGridCaption(MasonryBrick &brick, BrickItem *item);
    void invalidateIconCaptionMetrics();
    ZoinGallery::GalleryLayoutRequest layoutRequest() const;
    ZoinGallery::GalleryFixedLayoutPlan fixedLayoutPlan() const;
    bool sparseMasonryLayout() const;
    struct SparseMasonryBlock {
        int first = 0;
        int rowBase = 0;
        qreal top = 0;
        ZoinGallery::GalleryLayoutResult layout;
        qreal previousRowHeight = -1;
        bool endsRange = false;
        bool dirty = false;

        int end() const { return first + layout.cells.size(); }
        qreal bottom() const { return top + layout.contentExtent; }
    };
    void rebuildSparseMasonryGeometry();
    void invalidateSparseMasonryGeometry(int first, int last);
    const SparseMasonryBlock *sparseMasonryBlockForIndex(int index) const;
    ZoinGallery::GalleryLayoutCell sparseMasonryCell(int index) const;
    QList<int> sparseMasonryIndexesForRange(qreal top, qreal bottom) const;
    int sparseMasonryIndexInBand(const SparseMasonryBlock &block,
                                const ZoinGallery::GalleryLayoutBand &band,
                                qreal x) const;
    int sparseMasonryIndexNear(qreal x, qreal y) const;
    int sparseMasonryNeighbor(int index, NavigationDirection direction) const;
    QVector<ZoinGallery::GalleryGroupHeader> groupHeaderGeometryVector() const;
    int virtualGridColumnCount() const;
    qreal virtualGridRowHeight() const;
    QRectF virtualGridGeometry(int index) const;
    void applyVirtualGridGeometry(MasonryBrick &brick, int index) const;
    void applyIconCaptionGeometry(MasonryBrick &brick, const QRectF &geometry) const;
    qreal cellCaptionWidth(const QRectF &geometry) const;
    bool groupingActive() const;
    void rebuildGroupSections(
        const ZoinGallery::GalleryFixedLayoutPlan &plan);
    QRectF groupedFixedGeometry(int index) const;
    QRectF groupedFixedPreviewGeometry(int index) const;

    void saveGroupState();
    void restoreGroupState();
    int logicalBrickCount() const;
    MasonryBrick *brickAt(int index);
    const MasonryBrick *brickAt(int index) const;
    MasonryBrick &ensureBrickAt(int index);
    void discardSparseBrick(int index);
    QRectF analyticFixedGeometry(int index) const;
    void applyAnalyticFixedGeometry(MasonryBrick &brick, int index) const;
    QList<int> indexesForHorizontalRange(qreal left, qreal right) const;
    QList<int> materializedModelRows() const;
    void rebuildLayoutBands();
    QList<int> indexesForVerticalRange(qreal top, qreal bottom) const;
    void positionViewport();
    void observePixelGridAncestors();
    qreal maximumContentOffset() const;
    qreal viewportExtent() const;
    int bandIndexAt(qreal y) const;
    int effectiveColumnCount() const;
    int rowsPerColumn() const;
    qreal effectiveTargetExtent() const;
    int maximumWindowTopIndex() const;
    qreal contentYForWindowTopIndex(int index) const;
    int windowTopIndexForContentY(qreal contentY) const;
    int columnsNavigationIndex(int index, NavigationDirection direction,
                               bool page, int lastIndex) const;
    int fixedNavigationIndex(int index, NavigationDirection direction,
                             bool page, int lastIndex) const;
    int masonryNavigationIndex(int index, NavigationDirection direction,
                               int lastIndex) const;
    QVariantMap initialMasonryPageResult(
        const MasonryPageState &state) const;
    QVariantMap sparseMasonryPagePlan(
        MasonryPageState state, QVariantMap result) const;
    QVariantMap denseMasonryPagePlan(
        MasonryPageState state, QVariantMap result) const;
    int closestLayoutBand(qreal target, int first, int last,
                          bool preferHigherOnTie = false) const;
    bool prepareDenseMasonryPage(MasonryPageState *state) const;
    void resolveDenseMasonryPageTarget(MasonryPageState *state) const;
    QVariantMap commitDenseMasonryPage(
        const MasonryPageState &state, QVariantMap result) const;
    void updateWindowTopFromContentY();
    ZoinGallery::GalleryViewportWindow viewportMaterializationPlan() const;
    bool preparingViewportMotion() const;
    bool commitPreparedMotionViewport(const QSet<int> &previousVisible);
    void updateViewportIndexSets();
    QList<int> edgeThumbnailIndexes() const;
    void planViewportThumbnails(const QSet<int> &candidateIndexes,
                                bool force = false);
    void planThumbnailForIndex(int index, bool highPriority,
                               QList<ImageDecodeRequest> &requests,
                               bool force = false);
    QSize previewDecodeTargetSize(const MasonryBrick &brick,
                                  const QSizeF &previewBounds);
    QString previewTransformKey() const;
    static QString presentationModeSettingsName(PresentationMode mode);
    static qreal normalizedDensity(PresentationMode mode, qreal density);
    enum CalcLayoutMode {
        CalcLayoutMasonry,
        CalcLayoutSingleRow,
        CalcLayoutGrid
    };
    CalcLayoutMode layoutMode() const;
    void calcGroupedMasonryLayout(qreal canvasWidth, int targetHeight,
                                  int spacing, qreal paddingTop,
                                  CalcLayoutMode layoutMode);
    static void calcGridLayout(QList<MasonryBrick> &bricks, int canvasWidth, int rowTargetHeight, int spacing,
                           bool lastRowMatchesPrevious, qreal paddingTop);
    void calcLayout(QList<MasonryBrick> &bricks, int canvasWidth,
                           int rowTargetHeight, int spacing,
                           bool lastRowMatchesPrevious, qreal paddingTop,
                           CalcLayoutMode layoutMode);
    void updateProperties(bool animate = false);
    QList<int> delegateIndexesForCurrentViewport() const;
    QList<int> motionLeadIndexes(const ZoinGallery::GalleryViewportWindow &plan) const;
    void retireInactiveDelegates(const QSet<int> &retainedIndexes,
                                 DelegateCommitContext *context);
    bool prepareDelegateRow(int index, DelegateRowCommit *row,
                            DelegateCommitContext *context);
    void bindDelegateRowIdentity(DelegateRowCommit *row,
                                 DelegateCommitContext *context);
    void bindDelegateRowVisual(DelegateRowCommit *row,
                               DelegateCommitContext *context);
    void applyDelegateRowLayout(DelegateRowCommit *row, bool animate,
                                DelegateCommitContext *context);
    void finalizeDelegateRow(DelegateRowCommit *row,
                             DelegateCommitContext *context);
    void setDelegateVisible(BrickItem *item, bool visible);
    QSet<int> retainedVectorSceneIndexes() const;
    void updateRetainedVectorScenes();
    void watchSceneBranchChanges(BrickItem *item);
    void updateSceneBranchParent(BrickItem *item);
    void updateSceneBranchParents();
    void updateSceneBranchBounds();
    void releaseUnclaimedDelegates(DelegateCommitContext *context);
    void traceDeferredDelegateCommit(
        const QList<int> &delegateIndexes,
        const DelegateCommitContext &context) const;
    void traceDelegateCommit(const QList<int> &delegateIndexes,
                             const DelegateCommitContext &context) const;
    void setContentYInternal(qreal newContentY);
    void restorePreservedCurrentItemPosition();
    void preservePendingThumbnailRequestsForModelReset();
    void restorePendingThumbnailRequestsAfterModelReset();

    void setContentHeight(qreal newContentHeight);
    void updateCurrentImageIndex();

    void onDataChanged(const QModelIndex &topLeft, const QModelIndex &bottomRight, const QVector<int> &roles = QVector<int>());
    void applySparseModelDelta(const ModelDelta &delta);
    void applyMaterializedModelDelta(const ModelDelta &delta);
    void updateMaterializedBrickState(const ModelDelta &delta);
    void refreshImageCountFromCatalog();
    void updateVisualRowsForDelta(const ModelDelta &delta);
    bool handleLightweightMasonryDelta(const ModelDelta &delta);
    bool handleFixedLayoutDelta(const ModelDelta &delta);
    void handleMasonryDelta(const ModelDelta &delta);
    void applyMasonryImageSizeDelta(const ModelDelta &delta);
    void planDeltaThumbnails(const ModelDelta &delta);
    void pushToCurrentRow(int index, bool animate = true);
    MasonryBrick brickForImage(ImageFile *imageFile) const;
    void prepareForIncrementalModelChange(int insertedFirst = -1,
                                          int insertedLast = -1);
    void applyIncrementalModelChange();
    bool applySparseTailInsert();
    IncrementalModelChangeContext beginIncrementalModelRebuild();
    void rebuildIncrementalBricks(
        IncrementalModelChangeContext *context);
    void retireRemovedIncrementalBricks(
        IncrementalModelChangeContext *context);
    void remapIncrementalLoadingRows();
    void restoreIncrementalViewport(
        const IncrementalModelChangeContext &context);
    void finishIncrementalModelChange(
        const IncrementalModelChangeContext &context);
    void onModelAboutToBeReset();
    void onModelReset();
    void rebuildBricksAfterModelReset();
    void restoreCursorAfterModelReset();
    bool commitModelResetLayout();
    void finishModelResetViewport();
    void refreshImageCountAfterModelReset();
    void finishModelResetSignals(int previousCurrentIndex,
                                 const QString &preservedCurrentPath);
    void traceModelReset(const ModelResetTrace &trace) const;
    void updateModelRoleCache();
    bool canUseLightweightRows() const;
    MasonryBrick lightweightBrickForModelRow(int row) const;
    void populateBrickModelState(MasonryBrick &brick, int row) const;
    ImageFile *materializeImageForIndex(int index);
    bool brickIsImage(int index) const;
    bool brickIsFolder(int index) const;
    QString brickPath(int index) const;
    bool resetSlotLayoutMatches() const;
    void releaseResetSlotItems(bool keepVisualSnapshots = false, bool useSceneCulling = false);
    void scheduleDeferredDelegateRefresh();
    void flushDeferredDelegateRefresh();
    void cancelDeferredDelegateMaterialization();
    void scheduleDeferredDelegateMaterialization();
    void enqueueDeferredDelegateMaterialization(int row);
    void beginDeferredDelegateMaterialization(quint64 generation);
    void materializeDeferredDelegateBatch(quint64 generation);
    QVariantMap visualSnapshotForIndex(int index) const;
    void updateVisualSnapshotForIndex(int index);
    void scheduleLightweightRewrap();
    bool commitReadyMasonryRows(bool allowPartial = false);
    static int diagnosticMasonryDelayMs();
    void flushLightweightRewrap();
    void zoom(bool in);
    void updateNeedScroll();

    void pushBrickItem(BrickItem *item);
    static constexpr int ResetSpareLimit = 64;
    static constexpr int MaxViewportSpares = 3 * ResetSpareLimit;
    int _viewportSpareLimit = ResetSpareLimit;
    bool keepsResetSpares() const;
    void trimFreeDelegatePool();
    bool keepsNearbyDelegates() const;
    void scheduleNearbyPreparation();
    void prepareNearbyDelegates();

    QSize dp(QSizeF value);
    qreal dp(qreal value);
    qreal dpValue();

    ZoinGallery::GalleryDelegatePool _delegatePool;
    quint64 _delegateCatalogGeneration = 1;
    QSet<int> _activeBrickIndexes;
    bool _nearbyPreparationScheduled = false;
    // A model reset is synchronous on the GUI thread. Keep the currently
    // painted delegate assigned to its visual row until endResetModel(), so
    // a directory replacement performs one old->new binding change instead
    // of old->null->new and does not scramble stable row geometry through an
    // unordered free pool. This map exists only for the active reset.
    QHash<int, BrickItem *> _resetSlotItems;
    QHash<int, QPointer<ImageFile>> _resetSlotModels;
    PresentationMode _resetSlotPresentationMode = Masonry;
    qreal _resetSlotWidth = 0;
    qreal _resetSlotHeight = 0;
    qreal _resetSlotDensity = 0;
    QQmlComponent *_resetSlotDelegate = nullptr;
    QQuickItem *_resetSlotViewport = nullptr;
    bool _resetSlotReusePending = false;
    bool _deferDelegateRefreshOnReset = false;
    bool _delegateRefreshPending = false;
    quint64 _delegateRefreshGeneration = 0;
    bool _visualSnapshotRefresh = false;
    bool _delegateMaterializationPending = false;
    QMetaObject::Connection _delegateFrameSwappedConnection;
    QMetaObject::Connection _delegateAfterSynchronizingConnection;
    std::atomic<quint64> _delegateSynchronizedGeneration{0};
    QList<QString> _delegateMaterializationRows;
    QHash<QString, int> _delegateMaterializationEntries;
    qsizetype _delegateMaterializationCursor = 0;

    QAbstractItemModel *_model;
    // Role numbers are properties of the current model, not retained catalog
    // contents. A model advertising this contract supports lightweight rows
    // and stable identity/path lookup without ImageFile materialization.
    int _entryIdRole = -1;
    int _sourceIndexRole = -1;
    int _localPathRole = -1;
    int _entryNameRole = -1;
    int _knownImageSizeRole = -1;
    int _metadataSettledRole = -1;
    int _visualSnapshotRole = -1;
    bool _lightweightRewrapPending = false;
    QTimer _rowMetadataDeadline;
    quint64 _lightweightRewrapGeneration = 0;
    bool _sparseCatalogRows = false;
    QVector<ZoinGallery::GalleryLayoutGroup> _groupRanges;
    QVector<ZoinGallery::GalleryGroupHeader> _masonryGroupHeaders;
    qreal _groupHeaderHeight = 26;
    mutable bool _fixedLayoutPlanCached = false;
    mutable ZoinGallery::GalleryFixedLayoutPlan _cachedFixedLayoutPlan;

    QList<MasonryBrick> _bricks;
    // A paged external catalog has a large logical row count but only a
    // viewport-sized materialized window.  Never mirror that logical count
    // with empty MasonryBrick objects: sparse rows exist only while they own
    // an active/overscan delegate.  The model remains the source of row data.
    QHash<int, MasonryBrick> _sparseBricks;
    QVector<SparseMasonryBlock> _sparseMasonryBlocks;
    ZoinGallery::GalleryLayoutRequest _sparseMasonryRequest;
    bool _sparseMasonryThumbnailsEnabled = false;
    bool _sparseMasonryRewrapPending = false;
    QList<MasonryBrick> _currentLoadingRow;
    ZoinGallery::GalleryGeometryIndex _geometryIndex;
    ZoinGallery::GalleryGroupIndex _groupIndex;
    struct GroupSection {
        qreal offset = 0;
        qreal extent = 0;
        int columns = 1;
        int rowsPerColumn = 1;
    };
    QVector<GroupSection> _groupSections;
    QVariantList _groupDescriptors;
    QString _groupStateKey;
    QHash<QString, QSet<QString>> _groupCollapsedState;
    QPointer<ZoinGallery::GallerySession> _groupSession;
    QMetaObject::Connection _groupSessionThumbnailsConnection;
    bool _thumbnailsEnabled = true;
    // Eight pixels above the separator plus the 28-pixel header content.
    qreal _groupHeaderExtent = 36;
    const QVector<LayoutBand> &_layoutBands;
    quint64 _layoutRevision = 0;
    quint64 _delegateCommitRevision = 0;
    quint64 _delegateLayoutRevision = 0;
    quint64 _vectorSceneUseSerial = 0;
    QSet<int> _visibleIndexSet;
    QSet<int> _overscanIndexSet;
    ZoinGallery::GalleryThumbnailPlanner _thumbnailPlanner;
    bool _cancelingThumbnailPlan = false;
    int _visibleStart;
    int _visibleEnd;
    int _topItem;
    qreal _topItemOffset;
    qreal _currentIndexOffsetOverride;
    QQuickItem *_viewport;
    QQuickItem *_masonryVectorBranch = nullptr;
    QQuickItem *_masonryRasterBranch = nullptr;
    bool _sceneBranchesSuspended = false;
    QPointF _parentPixelGridOffset;
    QPointF _viewportPixelGridOffset;
    QPointF _viewportSceneOrigin;
    std::shared_ptr<GalleryViewportMotionState> _viewportMotionState;
    int _rewrapDepth = 0;
    QVector<QMetaObject::Connection> _pixelGridConnections;
    void updatePixelGridOrigin();

    const QSizeF GridView_Folder = QSizeF(1, 1);

    int _targetHeight;
    PresentationMode _presentationMode = Masonry;
    int _columnCount = 2;
    qreal _density = 150.0;
    int _windowTopIndex = 0;
    bool _preserveViewportAnchorForNextRewrap = false;
    int _layoutUpdateDepth = 0;
    bool _layoutUpdateNeedsRewrap = false;
    bool _layoutUpdateAnimate = true;
    bool _layoutUpdateNeedsPositionViewport = false;
    bool _layoutUpdateNeedsScrollRefresh = false;
    bool _layoutUpdatePresentationModeChanged = false;
    bool _layoutUpdateModelResetSnapshotRefresh = false;
    qreal _layoutUpdateCurrentViewportY = 0;
    bool _layoutUpdateCurrentWasVisible = false;
    bool _deferDelegateWindowCommit = false;
    bool _presentationModeCommitInProgress = false;
    bool _preparedResetViewportPending = false;
    bool _resetChangesPath = false;
    bool _preparedResetViewportRestoresOffset = false;
    int _preparedResetCursorIndex = 0;
    qreal _preparedResetScrollOffset = 0;
    qreal _modeDensities[5] = {150.0, 30.0, 30.0, 160.0, 128.0};
    qreal _contentY;
    qreal _overscrollLimit = 0;
    qreal _contentHeight;
    QRect _lastViewportGeometry;
    QQmlComponent *_delegate = nullptr;
    QQmlComponent *_masonryDelegate = nullptr;
    QQmlComponent *_columnsDelegate = nullptr;
    QQmlComponent *_detailsDelegate = nullptr;
    QQmlComponent *_gridDelegate = nullptr;
    QQmlComponent *_iconsDelegate = nullptr;
    int _currentIndex;
    int _spacing;

    bool _currentScrollingMode;
    int _currentScrollingDirection;

    MasonryLayoutQuickSearch *_quickSearch;
    bool _needScroll;

    qreal _dp;
    qreal _devicePixelRatioOverride = 0;
    QFont _iconLabelFont;
    struct FittedCaption {
        qreal width;
        bool grid;
        char sourceLines;
        QString text;
    };
    mutable QCache<QString, FittedCaption> _fittedCaptions{512};
    qreal _cellHorizontalPadding = -1;
    qreal _cellVerticalPadding = -1;
    qreal _cellCaptionSpacing = 3;
    QFont _measuredIconFont;
    qreal _measuredIconCellWidth = 0;
    qreal _measuredIconDpr = 0;
    QByteArray _iconCaptionLineCounts;
    QVector<size_t> _iconCaptionNameHashes;
    bool _iconCaptionMetricsDirty = true;
    quint64 _iconCaptionGeneration = 0;
    quint64 _iconCaptionStyleRevision = 1;
    quint64 _iconCaptionMeasurementCount = 0;
    std::shared_ptr<std::atomic_bool> _iconCaptionCancelled;
    bool _listView;
    int _imageCount;
    int _currentImageIndex;
    bool _showTransparentGrid;
    bool _animateResizing;
    bool _persistSettings = true;
    bool _containedPreview = false;
    int _listRowHeight;

    qreal _paddingLeft;
    qreal _paddingRight;
    qreal _paddingTop;
    qreal _paddingBottom;

    bool _preserveCurrentItemPositionOnNextModelReset;
    QString _preservedCurrentItemFullPath;
    int _preservedCurrentFallbackIndex;
    QString _preservedViewportAnchorFullPath;
    int _preservedViewportAnchorFallbackIndex;
    qreal _preservedViewportAnchorOffset;
    QHash<QString, ImageInfo> _preservedPendingThumbnailInfo;
    bool _preserveDecodeQueueForCurrentRebuild = false;
    bool _skipThumbnailBackfillUntilFlush = false;
    int _incrementalModelChangeDepth = 0;
    int _incrementalModelPreviousCount = 0;
    int _incrementalInsertedFirst = -1;
    int _incrementalInsertedLast = -1;
    bool _scrollAnimationRunning = false;
};

#endif // MASONRYLAYOUT_H
