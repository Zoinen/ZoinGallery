cmake_minimum_required(VERSION 3.21)

# Set CMake policy CMP0091 to NEW for Conan 2 compatibility
if(POLICY CMP0091)
  cmake_policy(SET CMP0091 NEW)
endif()

option(ZOIN_BUILD_STANDALONE "Build the standalone ZoinGallery application" ON)
if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND
   CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    # Qt 6.11 raises its own deployment target to macOS 13.0. Advertising a
    # lower target here produces a mixed-ABI link while the resulting bundle
    # still cannot run below the Qt dylibs' LC_BUILD_VERSION minimum.
    set(_zoin_default_macos_target "13.0")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "${_zoin_default_macos_target}"
        CACHE STRING "Minimum macOS deployment target")
endif()

project(ZoinGallery VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "13.0")
    message(FATAL_ERROR
        "Qt 6.11 requires macOS 13.0 or newer; "
        "CMAKE_OSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET} would "
        "produce a mixed-ABI bundle that cannot run on its advertised target.")
endif()

set(ZOIN_BUILD_NUMBER "$ENV{GITHUB_RUN_NUMBER}" CACHE STRING "CI build number embedded into the app.")
if(ZOIN_BUILD_NUMBER STREQUAL "")
    set(ZOIN_BUILD_NUMBER "0")
endif()
set(ZOIN_VERSION_DISPLAY "${PROJECT_VERSION} (build ${ZOIN_BUILD_NUMBER})")

if(APPLE)
    enable_language(OBJCXX)
endif()

option(USE_QWK "Use QWindowKit" ON)
option(USE_EXIV2 "Use Exiv2 for metadata extraction" OFF)
option(ZOIN_ENABLE_PDF "Render PDF pages with Qt PDF" OFF)
option(ZOIN_ENABLE_VIDEO_THUMBNAILS
    "Enable video thumbnails through Qt Multimedia" ON)
option(ZOIN_ENABLE_FFMPEG_BACKEND
    "Use the Qt Multimedia FFmpeg backend for video thumbnails"
    ON)
option(ZOIN_ENABLE_VIDEO_PLAYBACK
    "Enable embedded gallery video playback through Qt Multimedia/FFmpeg"
    ON)
if(NOT ZOIN_ENABLE_VIDEO_THUMBNAILS AND ZOIN_ENABLE_FFMPEG_BACKEND)
    message(STATUS
        "ZOIN_ENABLE_VIDEO_THUMBNAILS=OFF disables the FFmpeg backend as well")
    set(ZOIN_ENABLE_FFMPEG_BACKEND OFF CACHE BOOL
        "Use the Qt Multimedia FFmpeg backend for video thumbnails" FORCE)
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK AND
   (NOT ZOIN_ENABLE_VIDEO_THUMBNAILS OR NOT ZOIN_ENABLE_FFMPEG_BACKEND))
    message(STATUS
        "ZOIN_ENABLE_VIDEO_PLAYBACK requires Qt Multimedia and the FFmpeg backend")
    set(ZOIN_ENABLE_VIDEO_PLAYBACK OFF CACHE BOOL
        "Enable embedded gallery video playback through Qt Multimedia/FFmpeg" FORCE)
endif()
option(ZOIN_BUILD_BENCHMARKS
    "Build standalone decode/performance audit tools" OFF)

# Conan 2 integration - make sure this comes BEFORE any find_package calls
if(NOT CMAKE_TOOLCHAIN_FILE AND
   NOT EXISTS "${CMAKE_BINARY_DIR}/conan_toolchain.cmake")
    message(FATAL_ERROR "The file conan_toolchain.cmake doesn't exist. Please run 'conan install . --build=missing -s build_type=RelWithDebInfo -o '&:build_standalone=True'' first")
endif()

configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/BuildInfo.h.in"
    "${CMAKE_CURRENT_BINARY_DIR}/BuildInfo.h"
    @ONLY)
find_package(QT NAMES Qt6)
set(ZOIN_QT_COMPONENTS Core Quick QuickPrivate Gui Qml Concurrent Svg QuickShapesPrivate QuickVectorImage QuickVectorImageGeneratorPrivate QuickControls2 QuickControls2ImplPrivate)
if(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    list(APPEND ZOIN_QT_COMPONENTS Multimedia)
endif()
find_package(Qt${QT_VERSION_MAJOR} COMPONENTS ${ZOIN_QT_COMPONENTS} REQUIRED)
if(ZOIN_ENABLE_PDF AND NOT TARGET Qt6::Pdf)
    find_package(Qt6Pdf ${Qt6_VERSION} EXACT CONFIG REQUIRED)
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    find_package(Qt${QT_VERSION_MAJOR} COMPONENTS MultimediaPrivate REQUIRED)
endif()
find_package(Qt${QT_VERSION_MAJOR}GuiPrivate ${Qt6_VERSION} CONFIG QUIET)
if(NOT TARGET Qt${QT_VERSION_MAJOR}::GuiPrivate)
    get_filename_component(_zoin_qt_prefix "${Qt6_DIR}/../../../" ABSOLUTE)
    set(_zoin_qt_private_include "${_zoin_qt_prefix}/include")
    set(_zoin_qt_core_private_include "${_zoin_qt_private_include}/QtCore/${Qt6_VERSION}")
    set(_zoin_qt_gui_private_include "${_zoin_qt_private_include}/QtGui/${Qt6_VERSION}")
    if(NOT EXISTS "${_zoin_qt_core_private_include}/QtCore/private/qglobal_p.h" OR
       NOT EXISTS "${_zoin_qt_gui_private_include}/QtGui/private/qguiapplication_p.h")
        message(FATAL_ERROR
            "Qt${QT_VERSION_MAJOR}GuiPrivate is unavailable and its private headers are not installed")
    endif()
    if(NOT TARGET Qt${QT_VERSION_MAJOR}::CorePrivate)
        add_library(Qt${QT_VERSION_MAJOR}::CorePrivate INTERFACE IMPORTED GLOBAL)
        set_target_properties(Qt${QT_VERSION_MAJOR}::CorePrivate PROPERTIES
            INTERFACE_INCLUDE_DIRECTORIES
                "${_zoin_qt_core_private_include};${_zoin_qt_core_private_include}/QtCore"
            INTERFACE_LINK_LIBRARIES Qt${QT_VERSION_MAJOR}::Core)
    endif()
    add_library(Qt${QT_VERSION_MAJOR}::GuiPrivate INTERFACE IMPORTED GLOBAL)
    set_target_properties(Qt${QT_VERSION_MAJOR}::GuiPrivate PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES
            "${_zoin_qt_gui_private_include};${_zoin_qt_gui_private_include}/QtGui"
        INTERFACE_LINK_LIBRARIES
            "Qt${QT_VERSION_MAJOR}::CorePrivate;Qt${QT_VERSION_MAJOR}::Gui")
    set(Qt${QT_VERSION_MAJOR}GuiPrivate_FOUND TRUE)
    message(STATUS
        "Qt${QT_VERSION_MAJOR}GuiPrivate CMake package missing; using installed private headers")
endif()
find_package(Qt6 COMPONENTS ShaderTools REQUIRED)
if(ZOIN_BUILD_STANDALONE)
    find_package(Qt${QT_VERSION_MAJOR} COMPONENTS Widgets REQUIRED)
endif()
include(CTest)
if(BUILD_TESTING)
    find_package(Qt${QT_VERSION_MAJOR} COMPONENTS Test REQUIRED)
endif()

# Find Conan-provided packages - use the correct package names as generated by Conan 2
if (USE_EXIV2)
    find_package(exiv2 REQUIRED)
endif()
find_package(TIFF REQUIRED)
find_package(libraw REQUIRED)
find_package(PNG REQUIRED)
find_package(JPEG REQUIRED)
find_package(libjpeg-turbo REQUIRED)
find_package(libheif REQUIRED)
find_package(libavif REQUIRED)
if(ZOIN_REQUIRE_CONAN_PSD)
    find_package(F4Psd CONFIG REQUIRED)
else()
    find_package(F4Psd CONFIG QUIET)
endif()
find_package(WebP REQUIRED)

if (NOT DEFINED WEBP_INCLUDE_DIR)
    find_path(WEBP_INCLUDE_DIR "webp/decode.h"
        PATHS
            "${libwebp_PACKAGE_FOLDER_RELWITHDEBINFO}/include"
            "${libwebp_PACKAGE_FOLDER_RELEASE}/include"
            "${libwebp_PACKAGE_FOLDER_DEBUG}/include"
        NO_DEFAULT_PATH
    )
endif()

if (WEBP_INCLUDE_DIR)
    message(STATUS "Found webp/decode.h in: ${WEBP_INCLUDE_DIR}")
else()
    message(FATAL_ERROR "Could not find webp/decode.h header. Make sure libwebp is properly installed.")
endif()

# Explicitly add the libjpeg-turbo include path (fix for missing turbojpeg.h)
find_path(TURBOJPEG_INCLUDE_DIR "turbojpeg.h")
if(TURBOJPEG_INCLUDE_DIR)
    message(STATUS "Found turbojpeg.h in: ${TURBOJPEG_INCLUDE_DIR}")
else()
    message(FATAL_ERROR "Could not find turbojpeg.h header. Make sure libjpeg-turbo is properly installed.")
endif()

get_target_property(TEST_INCLUDES libjpeg-turbo::libjpeg-turbo INTERFACE_INCLUDE_DIRECTORIES)
message(STATUS "libjpeg-turbo includes: ${TEST_INCLUDES}")

if (ZOIN_BUILD_STANDALONE AND USE_QWK)
    find_package(QWindowKit REQUIRED)
endif()

set(ZOIN_CORE_SOURCES
    DisplayColorSpace.h
    DisplayColorSpace.cpp
    ThumbnailLoader.h
    ThumbnailLoader.cpp
    ViewerResampler.h
    ViewerResampler.cpp
    CacheUsageMode.h
    StorageLocations.h
    StorageLocations.cpp
    PathArgument.h
    PathArgument.cpp
    NaturalSort.h
    FileListModel.h
    FileListModel.cpp
    FileListModelSignals.cpp
    FileListModelPrivate.h
    FileListModelFolderSource.cpp
    FileListModelFolderReconcile.cpp
    FileListModelCatalog.cpp
    FileListModelViewer.cpp
    FileListModelSettings.cpp
    FileListModelFileOperations.cpp
    FileListModelSelection.cpp
    ImageFile.h
    VectorSource.cpp
    VectorSource.h
    ImageFile.cpp
    ProviderImageStore.h
    ProviderImageStore.cpp
    ViewerImageCache.h
    ViewerImageCache.cpp
    QmlImageProvider.h
    QmlImageProvider.cpp
    QmlAsyncImageProvider.h
    QmlAsyncImageProvider.cpp
    GalleryPixelGrid.h
    include/ZoinGallery/PixelGrid.h
    src/pixelgrid/PixelGrid.cpp
    GalleryNativeTextMetrics.h
    GalleryNativeTextMetrics.cpp
    GalleryLayoutEngine.h
    GalleryLayoutEngine.cpp
    GalleryGroupIndex.h
    GalleryGroupIndex.cpp
    GalleryGeometryIndex.h
    GalleryGeometryIndex.cpp
    GalleryDelegatePool.h
    GalleryDelegatePool.cpp
    GalleryViewportMaterializer.h
    GalleryViewportMaterializer.cpp
    GalleryThumbnailPlanner.h
    GalleryThumbnailPlanner.cpp
    GalleryQuickSearchIndex.h
    GalleryQuickSearchIndex.cpp
    GalleryEntryVisual.h
    GalleryEntryVisual.cpp
    GalleryIconTextMeasurer.h
    GalleryIconTextMeasurer.cpp
    GalleryDelegateItem.h
    GalleryDelegateItem.cpp
    GallerySceneItem.h
    GallerySceneItem.cpp
    GalleryScrollAnimation.h
    GalleryScrollAnimation.cpp
    GalleryIconImage.h
    GalleryIconImage.cpp
    GalleryThumbnailImage.h
    GalleryThumbnailImage.cpp
    GalleryComponentHost.h
    GalleryComponentHost.cpp
    GalleryVectorUploadGate.h
    GalleryVectorUploadGate.cpp
    VectorUploadGateProtocol.h
    MasonryLayout.h
    MasonryLayout.cpp
    MasonryLayoutDelegateCommit.cpp
    MasonryLayoutGeometry.cpp
    MasonryLayoutSceneBranches.cpp
    MasonryLayoutIconCaptions.cpp
    MasonryLayoutModelDelta.cpp
    MasonryLayoutModelReset.cpp
    MasonryLayoutNavigation.cpp
    MasonryLayoutNavigationPaging.cpp
    MasonryLayoutProperties.cpp
    MasonryLayoutViewportProperties.cpp
    MasonryLayoutRewrap.cpp
    MasonryLayoutThumbnails.cpp
    MasonryLayoutQuickSearch.h
    MasonryLayoutQuickSearch.cpp
    ViewerWheelArea.h
    ViewerWheelArea.cpp
    ViewerWheelAreaNative.h
    ViewerWheelAreaNative.cpp
    ImageModel.h
    ImageModel.cpp
    GalleryViewModel.h
    GalleryViewModel.cpp
    SelectedImagesModel.h
    SelectedImagesModel.cpp
    SelectedImagesModelSelection.cpp
    SvgCursor.h
    SvgCursor.cpp
    PersistentImageCache.h
    PersistentImageCache.cpp
    PersistentDerivedImageCache.h
    PersistentDerivedImageCache.cpp
    PersistentSelectionCache.h
    PersistentSelectionCache.cpp
    PersistentFolderCache.cpp
    PersistentFolderCache.h
    DecodeManager.h
    DecodeManager.cpp
    DecodeManagerCancellation.cpp
    ImageProbe.h
    Runners/ImageProbeRunner.h
    Runners/ImageProbeRunner.cpp
    Runners/ImageInfoReadRunner.h
    Runners/ImageInfoReadRunner.cpp
    Runners/ImageReadRunner.h
    Runners/ImageReadRunner.cpp
    Runners/FolderListReadRunner.h
    Runners/FolderListReadRunner.cpp
    Runners/ImageDecodeRunner.h
    Runners/ImageDecodeRunner.cpp
    Runners/CacheImageRunners.h
    Runners/CacheImageRunners.cpp
    Runners/RecursiveFolderScanner.h
    Runners/RecursiveFolderScanner.cpp
    CacheViewer.h
    CacheViewer.cpp
    Decoders/ImageDecoderInterface.h
    Decoders/ImageDecoderInterface.cpp
    Decoders/ImageDecoderFactory.h
    Decoders/ImageDecoderFactory.cpp
    Decoders/TiffDecoder.cpp
    Decoders/TiffDecoder.h
    Decoders/JpegDecoder.cpp
    Decoders/JpegDecoder.h
    Decoders/ThumbnailPixelFormat.h
    Decoders/IcnsCodec.cpp
    Decoders/IcnsCodec.h
    Decoders/QtDecoder.cpp
    Decoders/QtDecoder.h
    Decoders/RawDecoder.cpp
    Decoders/RawDecoder.h
    Decoders/PngDecoder.cpp
    Decoders/PngDecoder.h
    Decoders/WebpCodec.cpp
    Decoders/WebpCodec.h
    Decoders/WebpDecoder.cpp
    Decoders/WebpDecoder.h
    Decoders/DdsDecoder.cpp
    Decoders/DdsDecoder.h
    Decoders/HeicDecoder.cpp
    Decoders/HeicDecoder.h
    Decoders/PagedImageDocument.cpp
    Decoders/PagedImageDocument.h
    Decoders/TextThumbnail.cpp
    Decoders/TextThumbnail.h
    Decoders/PagedRasterSources.cpp
    Decoders/AvifPageSource.cpp
    src/embed/GalleryPageController.cpp
    src/embed/GalleryPageController.h
    TinyEXIF/TinyEXIF.h
    TinyEXIF/TinyEXIF.cpp
    TinyEXIF/tinyxml2.cpp
    TinyEXIF/tinyxml2.h
    Exiftool/LensDatabase.cpp
    Exiftool/LensDatabase.h
    include/ZoinGallery/GalleryRuntime.h
    include/ZoinGallery/DirectoryPreviewProvider.h
    include/ZoinGallery/GallerySession.h
    include/ZoinGallery/GalleryCatalogSource.h
    include/ZoinGallery/GalleryCatalogModel.h
    include/ZoinGallery/GalleryPanelBackend.h
    include/ZoinGallery/GalleryDragPreviewModel.h
    include/ZoinGallery/GallerySessionPanelBackend.h
    include/ZoinGallery/SelectedImagesPanelBackend.h
    include/ZoinGallery/GalleryPanelController.h
    include/ZoinGallery/GalleryIconResolver.h
    include/ZoinGallery/ImageSourceProvider.h
    src/embed/ImageSourceProvider.cpp
    src/embed/SharedImageSourceProvider.h
    src/embed/SharedImageSourceProvider.cpp
    src/embed/ExternalCatalogModel.h
    src/embed/ExternalCatalogModel.cpp
    src/embed/ExternalDirectoryPreviews.cpp
    src/embed/ExternalDirectoryPreviews.h
    src/embed/ExternalDirectoryPreviewSnapshots.cpp
    src/embed/DirectoryPreviewCache.cpp
    src/embed/DirectoryPreviewCache.h
    src/embed/DirectoryPreviewScheduler.h
    src/embed/ExternalCatalogModelPrivate.h
    src/embed/ExternalCatalogApply.cpp
    src/embed/ExternalCatalogSparseExtension.cpp
    src/embed/ExternalCatalogSparseExtension.h
    src/embed/ExternalCatalogRowsTransaction.cpp
    src/embed/ExternalCatalogMetadata.cpp
    src/embed/ExternalCatalogMetadataPlanner.cpp
    src/embed/ExternalCatalogThumbnailPlanner.cpp
    src/embed/ExternalCatalogResetTransaction.cpp
    src/embed/ExternalCatalogResetTransaction.h
    src/embed/ExternalCatalogViewer.cpp
    src/embed/ExternalCatalogDecode.cpp
    src/embed/ExternalCatalogPlanner.cpp
    src/embed/EmbeddedImageProbe.h
    src/embed/EmbeddedImageProbe.cpp
    src/embed/DecodeSizePolicy.h
    src/embed/DecodeSizePolicy.cpp
    src/embed/ThumbnailMemoryCache.h
    src/embed/ThumbnailMemoryCache.cpp
    src/embed/LocalFilesystemSource.h
    src/embed/LocalFilesystemSource.cpp
    src/embed/GalleryRuntime.cpp
    src/embed/GalleryPreferences.cpp
    include/ZoinGallery/GalleryPreferences.h
    src/embed/GallerySession.cpp
    src/panel/GalleryCatalogModel.cpp
    src/panel/GalleryPanelBackend.cpp
    src/panel/GalleryDragPreviewModel.cpp
    src/panel/GallerySessionPanelBackend.cpp
    src/panel/SelectedImagesPanelBackend.cpp
    src/panel/GalleryPanelController.cpp
    src/panel/GalleryIconResolver.cpp
)

if(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    list(APPEND ZOIN_CORE_SOURCES
        VideoFrameGeometry.h
        Runners/VideoThumbnailRunner.h
        Runners/VideoThumbnailRunner.cpp
        src/embed/ImageSourceRangeDevice.h
        src/embed/ImageSourceRangeDevice.cpp)
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    list(APPEND ZOIN_CORE_SOURCES
        src/embed/VideoPlaybackController.h
        src/embed/VideoPlaybackController.cpp)
endif()

set(ZOIN_STANDALONE_SOURCES
    main.cpp
    LaunchOptions.h
    LaunchOptions.cpp
    QmlResourcesProvider.h
    QmlResourcesProvider.cpp
    BackgroundInstance.h
    BackgroundInstance.cpp
    TrayController.h
    TrayController.cpp
    MacApplication.h
    ViewerController.h
    ViewerController.cpp
    MainWindow.h
    MainWindow.cpp
    DummyQWK.h
)

if(USE_EXIV2)
    list(APPEND ZOIN_CORE_SOURCES
        exiv2/Preview.h
        exiv2/Preview.cpp
        Decoders/Exiv2Decoder.cpp
        Decoders/Exiv2Decoder.h
    )
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

if(WIN32)
    configure_file(ZoinGallery.rc.cmake ${CMAKE_CURRENT_BINARY_DIR}/ZoinGallery.rc @ONLY)
    set(RESOURCE_FILES ${CMAKE_CURRENT_BINARY_DIR}/ZoinGallery.rc)
endif()

if(APPLE)
    set(ICON_FILENAME ZoinGallery.icns)
    set(ICON_PATH ${CMAKE_CURRENT_SOURCE_DIR}/resources/${ICON_FILENAME})
    set(RESOURCE_FILES ${ICON_PATH})
    list(APPEND ZOIN_CORE_SOURCES
        DisplayColorSpace_mac.mm
        ViewerWheelAreaNative_mac.mm
    )
    list(APPEND ZOIN_STANDALONE_SOURCES MacApplication_mac.mm)
    option(ZOIN_MACOS_CODE_SIGN "Code sign the macOS app bundle after building" ON)
    set(ZOIN_MACOS_CODE_SIGN_IDENTITY "ZoinGallery Local Code Signing" CACHE STRING "Code signing identity for macOS builds. Set empty to skip signing.")
    mark_as_advanced(ZOIN_MACOS_CODE_SIGN_IDENTITY)
endif()

add_library(ZoinGalleryCore STATIC ${ZOIN_CORE_SOURCES})
add_library(ZoinGallery::Core ALIAS ZoinGalleryCore)
set_target_properties(ZoinGalleryCore PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_EXTENSIONS OFF
    EXPORT_NAME Core)
target_compile_features(ZoinGalleryCore PUBLIC cxx_std_20)
target_compile_definitions(ZoinGalleryCore PRIVATE
    _HAS_AUTO_PTR_ETC=1
    _CRT_SECURE_NO_WARNINGS
    _LIBCPP_ENABLE_CXX17_REMOVED_FEATURES
    _LIBCPP_ENABLE_CXX14_REMOVED_FEATURES)
if(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    target_compile_definitions(ZoinGalleryCore PUBLIC
        ZOIN_ENABLE_VIDEO_THUMBNAILS=1)
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    target_compile_definitions(ZoinGalleryCore PUBLIC
        ZOIN_ENABLE_VIDEO_PLAYBACK=1)
endif()
if(BUILD_TESTING)
    target_compile_definitions(ZoinGalleryCore PRIVATE
        ZOIN_ENABLE_SELECTION_CACHE_TESTS=1)
endif()
if(USE_EXIV2)
    target_compile_definitions(ZoinGalleryCore PRIVATE __USE_EXIV2)
endif()
target_include_directories(ZoinGalleryCore
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/dds_image/include
        ${CMAKE_CURRENT_SOURCE_DIR}/TinyEXIF
        ${WEBP_INCLUDE_DIR}
        ${TURBOJPEG_INCLUDE_DIR})

if(BUILD_SHARED_LIBS)
    add_library(ZoinGalleryQml SHARED)
else()
    add_library(ZoinGalleryQml STATIC)
endif()
add_library(ZoinGallery::Qml ALIAS ZoinGalleryQml)
set_target_properties(ZoinGalleryQml PROPERTIES EXPORT_NAME Qml)
target_compile_features(ZoinGalleryQml PRIVATE cxx_std_20)
set_target_properties(ZoinGalleryQml PROPERTIES CXX_EXTENSIONS OFF)
target_link_libraries(ZoinGalleryQml PUBLIC ZoinGallery::Core)

if(ZOIN_BUILD_STANDALONE)
    add_executable(ZoinGallery WIN32 MACOSX_BUNDLE
        ${ZOIN_STANDALONE_SOURCES} ${RESOURCE_FILES})
    target_compile_features(ZoinGallery PRIVATE cxx_std_20)
    target_compile_definitions(ZoinGallery PRIVATE
        ZOIN_APP_VERSION="${PROJECT_VERSION}"
        ZOIN_BUILD_NUMBER="${ZOIN_BUILD_NUMBER}"
        ZOIN_VERSION_DISPLAY="${ZOIN_VERSION_DISPLAY}")
    if(USE_QWK)
        target_compile_definitions(ZoinGallery PRIVATE __USE_QWK)
    endif()
    target_include_directories(ZoinGallery PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_BINARY_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    set_target_properties(ZoinGallery PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/$<CONFIG>")
endif()

if(BUILD_TESTING)
    find_program(ZOIN_ARCHITECTURE_PYTHON NAMES python3 python)
    if(ZOIN_ARCHITECTURE_PYTHON)
        add_test(NAME ZoinGalleryArchitectureCheck
            COMMAND ${ZOIN_ARCHITECTURE_PYTHON}
                ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_architecture.py
                --root ${CMAKE_CURRENT_SOURCE_DIR}
                --qml-root qml
                --cpp-root .
                --require-bound-qml
                --fail-on-file-limit)
    endif()

    add_executable(ZoinGallerySelectionTests
        tests/PersistentSelectionCacheTest.cpp
    )
    target_compile_definitions(ZoinGallerySelectionTests PRIVATE
        ZOIN_ENABLE_SELECTION_CACHE_TESTS=1
    )
    target_include_directories(ZoinGallerySelectionTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(ZoinGallerySelectionTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test
    )
    add_test(NAME PersistentSelectionCacheTest COMMAND ZoinGallerySelectionTests)

    add_executable(ZoinGalleryViewerCacheTests
        tests/ViewerImageCacheTest.cpp
    )
    target_include_directories(ZoinGalleryViewerCacheTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(ZoinGalleryViewerCacheTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test
    )
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_link_libraries(ZoinGalleryViewerCacheTests PRIVATE ZoinGallery::Qml)
    endif()
    add_test(NAME ViewerImageCacheTest COMMAND ZoinGalleryViewerCacheTests)

    add_executable(ViewerResamplerTests
        tests/ViewerResamplerTest.cpp
        ViewerResampler.cpp)
    target_include_directories(ViewerResamplerTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ViewerResamplerTests PRIVATE
        Qt${QT_VERSION_MAJOR}::Gui
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME ViewerResamplerTest COMMAND ViewerResamplerTests)

    add_executable(ViewerDecodeSourceTests tests/ViewerDecodeSourceTest.cpp)
    target_include_directories(ViewerDecodeSourceTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${TURBOJPEG_INCLUDE_DIR})
    target_link_libraries(ViewerDecodeSourceTests PRIVATE
        ZoinGallery::Core
        libjpeg-turbo::libjpeg-turbo
        Qt${QT_VERSION_MAJOR}::GuiPrivate
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME ViewerDecodeSourceTest COMMAND ViewerDecodeSourceTests)

    add_executable(ZoinGalleryThumbnailMemoryCacheTests
        tests/ThumbnailMemoryCacheTest.cpp)
    target_include_directories(ZoinGalleryThumbnailMemoryCacheTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryThumbnailMemoryCacheTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_link_libraries(ZoinGalleryThumbnailMemoryCacheTests PRIVATE
            ZoinGallery::Qml)
    endif()
    add_test(NAME ThumbnailMemoryCacheTest
        COMMAND ZoinGalleryThumbnailMemoryCacheTests)

    add_executable(ZoinGalleryEmbeddedImageProbeTests
        tests/EmbeddedImageProbeTest.cpp)
    target_include_directories(ZoinGalleryEmbeddedImageProbeTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryEmbeddedImageProbeTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME EmbeddedImageProbeTest
        COMMAND ZoinGalleryEmbeddedImageProbeTests)

    add_executable(ZoinGalleryDecodeSizePolicyTests
        tests/DecodeSizePolicyTest.cpp)
    target_include_directories(ZoinGalleryDecodeSizePolicyTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryDecodeSizePolicyTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME DecodeSizePolicyTest
        COMMAND ZoinGalleryDecodeSizePolicyTests)

    add_executable(ZoinGalleryPersistentDerivedImageCacheTests
        tests/PersistentDerivedImageCacheTest.cpp)
    target_include_directories(ZoinGalleryPersistentDerivedImageCacheTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryPersistentDerivedImageCacheTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_link_libraries(ZoinGalleryPersistentDerivedImageCacheTests PRIVATE
            ZoinGallery::Qml)
    endif()
    add_test(NAME PersistentDerivedImageCacheTest
        COMMAND ZoinGalleryPersistentDerivedImageCacheTests)

    add_executable(ZoinGalleryDecodeLifecycleTests
        tests/DecodeLifecycleTest.cpp
    )
    target_include_directories(ZoinGalleryDecodeLifecycleTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_link_libraries(ZoinGalleryDecodeLifecycleTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test
    )
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_link_libraries(ZoinGalleryDecodeLifecycleTests PRIVATE
            ZoinGallery::Qml)
    endif()
    add_test(NAME DecodeLifecycleTest COMMAND ZoinGalleryDecodeLifecycleTests)

    add_executable(ZoinGallerySessionTests
        tests/GallerySessionTest.cpp)
    target_compile_definitions(ZoinGallerySessionTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_compile_definitions(ZoinGallerySessionTests PRIVATE
            "ZOIN_TEST_VIDEO_PATH=\"${CMAKE_CURRENT_SOURCE_DIR}/tests/data/gallery-video-playback.mp4\"")
    endif()
    target_include_directories(ZoinGallerySessionTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGallerySessionTests PRIVATE
        Qt${QT_VERSION_MAJOR}::QuickPrivate
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GallerySessionTest COMMAND ZoinGallerySessionTests)
    set_tests_properties(GallerySessionTest PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_CONTROLS_STYLE=Basic")
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        set_property(TEST GallerySessionTest APPEND PROPERTY
            ENVIRONMENT "QT_MEDIA_BACKEND=ffmpeg")
    endif()

    add_executable(ZoinGalleryQmlInteractionTests
        tests/GalleryQmlInteractionTest.cpp)
    target_compile_definitions(ZoinGalleryQmlInteractionTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(ZoinGalleryQmlInteractionTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryQmlInteractionTests PRIVATE
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryQmlInteractionTest
        COMMAND ZoinGalleryQmlInteractionTests)
    set_tests_properties(GalleryQmlInteractionTest PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_SCALE_FACTOR=1.75;QT_QUICK_CONTROLS_STYLE=Basic")
    if(WIN32)
        set_property(TEST GalleryQmlInteractionTest APPEND PROPERTY
            ENVIRONMENT "QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
    endif()

    add_executable(ZoinGalleryReusableViewerPrimitivesTests
        tests/ReusableViewerPrimitivesTest.cpp)
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        target_sources(ZoinGalleryReusableViewerPrimitivesTests PRIVATE tests/MacDirectPinchTest.mm)
        add_test(NAME ViewerMacDirectTouchTest
            COMMAND ZoinGalleryReusableViewerPrimitivesTests sidecarDirectTouchesMovePinch)
        set_tests_properties(ViewerMacDirectTouchTest PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=cocoa;QT_QUICK_CONTROLS_STYLE=Basic")
    endif()
    target_compile_definitions(ZoinGalleryReusableViewerPrimitivesTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ZoinGalleryReusableViewerPrimitivesTests PRIVATE
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME ReusableViewerPrimitivesTest
        COMMAND ZoinGalleryReusableViewerPrimitivesTests)
    set_tests_properties(ReusableViewerPrimitivesTest PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic;QT_SCALE_FACTOR=1.75")

    add_executable(ViewerResampleGpuTests tests/ViewerResampleGpuTest.cpp)
    target_compile_definitions(ViewerResampleGpuTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(ViewerResampleGpuTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ViewerResampleGpuTests PRIVATE
        ZoinGallery::Qml Qt${QT_VERSION_MAJOR}::GuiPrivate
        Qt${QT_VERSION_MAJOR}::Test)
    if(ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_compile_definitions(ViewerResampleGpuTests PRIVATE ZOIN_ENABLE_VIDEO_PLAYBACK)
        target_link_libraries(ViewerResampleGpuTests PRIVATE
            Qt${QT_VERSION_MAJOR}::Multimedia Qt${QT_VERSION_MAJOR}::QuickPrivate)
    endif()
    if(ZOIN_ENABLE_VIDEO_PLAYBACK AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        target_sources(ViewerResampleGpuTests PRIVATE tests/MacVideoPresentationChecks.mm tests/MacHdrWindowCapture.mm)
        target_link_libraries(ViewerResampleGpuTests PRIVATE "-framework ScreenCaptureKit")
    endif()
    add_test(NAME ViewerResampleGpuTest COMMAND ViewerResampleGpuTests)
    set_tests_properties(ViewerResampleGpuTest PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1;QT_QUICK_CONTROLS_STYLE=Basic"
        LABELS "gpu;numeric")
    if(WIN32 AND ZOIN_ENABLE_VIDEO_PLAYBACK)
        add_test(NAME ViewerVideoColorTest COMMAND ViewerResampleGpuTests hdrVideoMatchesQtSdrConversion)
        set_tests_properties(ViewerVideoColorTest PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=windows;ZOIN_TEST_NATIVE_RENDERER=1;QT_QUICK_CONTROLS_STYLE=Basic"
            LABELS "gpu;numeric")
    endif()

    add_executable(ZoinGalleryEntryHoverTests
        tests/GalleryEntryHoverTest.cpp)
    target_compile_definitions(ZoinGalleryEntryHoverTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ZoinGalleryEntryHoverTests PRIVATE
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryEntryHoverTest COMMAND ZoinGalleryEntryHoverTests)
    set_tests_properties(GalleryEntryHoverTest PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic;QT_SCALE_FACTOR=1.75"
        TIMEOUT 60)

    add_executable(ZoinGalleryPanelGestureTests
        tests/GalleryPanelGestureTest.cpp)
    target_compile_definitions(ZoinGalleryPanelGestureTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ZoinGalleryPanelGestureTests PRIVATE
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryPanelGestureTest
        COMMAND ZoinGalleryPanelGestureTests)
    set_tests_properties(GalleryPanelGestureTest PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QUICK_CONTROLS_STYLE=Basic")

    qt_add_executable(ZoinGalleryComponentHostStagingTests
        tests/GalleryComponentHostStagingTest.cpp
        GalleryComponentHost.cpp
        GalleryComponentHost.h
        GallerySceneItem.cpp
        GallerySceneItem.h)
    set_property(TARGET ZoinGalleryComponentHostStagingTests PROPERTY
        QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
    target_include_directories(ZoinGalleryComponentHostStagingTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryComponentHostStagingTests PRIVATE
        Qt${QT_VERSION_MAJOR}::QuickPrivate
        Qt${QT_VERSION_MAJOR}::Test)
    get_target_property(_galleryStagingQtType Qt${QT_VERSION_MAJOR}::Core TYPE)
    if(_galleryStagingQtType STREQUAL "STATIC_LIBRARY")
        target_link_libraries(ZoinGalleryComponentHostStagingTests PRIVATE
            Qt6::qtquick2plugin
            Qt6::quickwindow
            Qt6::qmlplugin
            Qt6::modelsplugin
            Qt6::workerscriptplugin)
    endif()
    if(WIN32)
        target_link_libraries(ZoinGalleryComponentHostStagingTests PRIVATE Usp10 Rpcrt4)
    endif()
    add_test(NAME GalleryComponentHostStagingTest
        COMMAND ZoinGalleryComponentHostStagingTests)
    set_tests_properties(GalleryComponentHostStagingTest PROPERTIES
        ENVIRONMENT "QT_SCALE_FACTOR=1.75;QT_ENABLE_HIGHDPI_SCALING=0;QT_SCALE_FACTOR_ROUNDING_POLICY=PassThrough;QT_QUICK_CONTROLS_STYLE=Basic"
        LABELS "visual;dpr;native"
        TIMEOUT 30)

    qt_add_executable(ZoinGallerySceneItemMotionTests
        tests/GallerySceneItemMotionTest.cpp
        GallerySceneItem.cpp
        GallerySceneItem.h)
    # This native scene fixture does not load the application's QML modules.
    set_property(TARGET ZoinGallerySceneItemMotionTests PROPERTY
        QT_QML_MODULE_NO_IMPORT_SCAN TRUE)
    target_include_directories(ZoinGallerySceneItemMotionTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGallerySceneItemMotionTests PRIVATE
        Qt${QT_VERSION_MAJOR}::QuickPrivate
        Qt${QT_VERSION_MAJOR}::Test)
    if(WIN32)
        target_link_libraries(ZoinGallerySceneItemMotionTests PRIVATE Usp10 Rpcrt4)
    endif()
    add_test(NAME GallerySceneItemMotionTest
        COMMAND ZoinGallerySceneItemMotionTests)
    set_tests_properties(GallerySceneItemMotionTest PROPERTIES
        ENVIRONMENT "QT_SCALE_FACTOR=1.75;QT_ENABLE_HIGHDPI_SCALING=0;QT_SCALE_FACTOR_ROUNDING_POLICY=PassThrough;QT_QUICK_CONTROLS_STYLE=Basic"
        LABELS "visual;dpr;native"
        TIMEOUT 30)

    add_executable(ZoinGalleryMasonryLayoutModesTests
        tests/MasonryLayoutModesTest.cpp)
    target_compile_definitions(ZoinGalleryMasonryLayoutModesTests PRIVATE
        ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_include_directories(ZoinGalleryMasonryLayoutModesTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryMasonryLayoutModesTests PRIVATE
        Qt${QT_VERSION_MAJOR}::QuickPrivate
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME MasonryLayoutModesTest
        COMMAND ZoinGalleryMasonryLayoutModesTests)
    set_tests_properties(MasonryLayoutModesTest PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic")

    add_test(NAME FolderThumbnailCornersDpr175Test
        COMMAND ZoinGalleryMasonryLayoutModesTests folderThumbnailCornersAndScroll)
    add_test(NAME CompactThumbnailCornersDpr175Test
        COMMAND ZoinGalleryMasonryLayoutModesTests compactThumbnailCorners)
    set_tests_properties(FolderThumbnailCornersDpr175Test CompactThumbnailCornersDpr175Test PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=1.75;QT_QUICK_CONTROLS_STYLE=Basic"
        LABELS "visual;dpr"
        TIMEOUT 30)
    if(WIN32)
        set_property(TEST FolderThumbnailCornersDpr175Test CompactThumbnailCornersDpr175Test APPEND PROPERTY
            ENVIRONMENT "QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
    endif()

    foreach(_zoin_visual_dpr IN ITEMS 1.0 1.25 1.5 1.75 2.0)
        string(REPLACE "." "" _zoin_visual_dpr_suffix
            "${_zoin_visual_dpr}")
        set(_zoin_visual_test
            "MasonryVisualDpr${_zoin_visual_dpr_suffix}Test")
        add_test(NAME ${_zoin_visual_test}
            COMMAND ZoinGalleryMasonryLayoutModesTests
                folderPreviewGridAndPixels
                graphicalCellPaddingIsSharedByFilesAndFolderPreviews
                panelThemeColorsUpdateLiveAfterConstruction
                presentationSwitchInstantlyRevealsStableCurrentItem
                settledCursorUsesPhysicalPixelGridButAnimationsStaySmooth
                settledDetailsCursorRendersSolidPhysicalBorderPixels
                columnsTextUsesPhysicalPixelGrid
                columnsAndDetailsUseIdenticalCompactLucideIcons
                masonryFirstRowLucideProviderUsesPhysicalRasterAndGrid
                  groupedLayoutsRenderHeadersAndSkipCollapsedRows
                  groupHeaderPixelGridAndSpacing
                stickyGroupHeaderPinsSeparatorAtViewportTop
                fractionalDetailsDensityPreservesRowPhaseAndContentExtent
                verticalScrollBarDoesNotChangeViewportWidth)
    set_tests_properties(${_zoin_visual_test} PROPERTIES
            ENVIRONMENT
                "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic;QT_SCALE_FACTOR=${_zoin_visual_dpr}"
            LABELS "visual;dpr"
            TIMEOUT 30)
    endforeach()
    add_test(NAME MasonryDetailsFileFieldsPixelGridTest
        COMMAND ZoinGalleryMasonryLayoutModesTests
            viewportAndBricksStayOnPhysicalPixelGridAt175Percent
            detailsTextColumnsRespectEmbeddedInsetsAt175Percent
            detailsRowsLeaveScrollbarGutterAt175Percent
            detailsKeyboardAlignsVisibleRows
            detailsFileFieldLeavesStayOnPhysicalPixelGridAt175Percent)
    set_tests_properties(MasonryDetailsFileFieldsPixelGridTest PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic;QT_SCALE_FACTOR=1.75"
        LABELS "visual;dpr"
        TIMEOUT 30)
    if(WIN32)
        set_property(TEST MasonryDetailsFileFieldsPixelGridTest APPEND PROPERTY
            ENVIRONMENT "QT_QPA_FONTDIR=$ENV{WINDIR}/Fonts")
    endif()
    add_test(NAME MasonryGroupHeadingsPixelGridTest
        COMMAND ZoinGalleryMasonryLayoutModesTests
            groupHeadingLeavesStayOnPhysicalPixelGridAt175Percent)
    set_tests_properties(MasonryGroupHeadingsPixelGridTest PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic;QT_SCALE_FACTOR=1.75"
        LABELS "visual;dpr"
        TIMEOUT 45)

    add_test(NAME MasonryThumbnailPolicyDpr175Test
        COMMAND ZoinGalleryMasonryLayoutModesTests
            thumbnailsDisabledIgnoreLateImageDimensions)
    set_tests_properties(MasonryThumbnailPolicyDpr175Test PROPERTIES
        ENVIRONMENT
            "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software;QT_QUICK_CONTROLS_STYLE=Basic;QT_SCALE_FACTOR=1.75"
        LABELS "visual;dpr;thumbnails"
        TIMEOUT 45)

    add_executable(ZoinGalleryLayoutEngineTests
        tests/GalleryLayoutEngineTest.cpp)
    target_include_directories(ZoinGalleryLayoutEngineTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryLayoutEngineTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryLayoutEngineTest
        COMMAND ZoinGalleryLayoutEngineTests)

    add_executable(ZoinGalleryGroupIndexTests
        tests/GalleryGroupIndexTest.cpp)
    target_include_directories(ZoinGalleryGroupIndexTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryGroupIndexTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryGroupIndexTest
        COMMAND ZoinGalleryGroupIndexTests)

    add_executable(ZoinGalleryPanelControllerTests
        tests/GalleryPanelControllerTest.cpp)
    target_link_libraries(ZoinGalleryPanelControllerTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryPanelControllerTest
        COMMAND ZoinGalleryPanelControllerTests)

    add_executable(ZoinGalleryQuickSearchIndexTests
        tests/GalleryQuickSearchIndexTest.cpp)
    target_include_directories(ZoinGalleryQuickSearchIndexTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryQuickSearchIndexTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryQuickSearchIndexTest
        COMMAND ZoinGalleryQuickSearchIndexTests)

    add_executable(ZoinGalleryThumbnailPlannerTests
        tests/GalleryThumbnailPlannerTest.cpp)
    target_include_directories(ZoinGalleryThumbnailPlannerTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryThumbnailPlannerTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryThumbnailPlannerTest
        COMMAND ZoinGalleryThumbnailPlannerTests)

    add_executable(ZoinGalleryIconResolverTests
        tests/GalleryIconResolverTest.cpp)
    target_link_libraries(ZoinGalleryIconResolverTests PRIVATE
        ZoinGallery::Core
        Qt${QT_VERSION_MAJOR}::Test)
    add_test(NAME GalleryIconResolverTest
        COMMAND ZoinGalleryIconResolverTests)

    if(ZOIN_BUILD_STANDALONE)
        set(ZOIN_STANDALONE_SMOKE_SOURCES
            tests/StandaloneShellSmokeTest.cpp
            MainWindow.h
            MainWindow.cpp
            ViewerController.h
            ViewerController.cpp
            QmlResourcesProvider.h
            QmlResourcesProvider.cpp
            BackgroundInstance.h
            BackgroundInstance.cpp
            TrayController.h
            TrayController.cpp
            MacApplication.h
            DummyQWK.h)
        if(APPLE)
            list(APPEND ZOIN_STANDALONE_SMOKE_SOURCES MacApplication_mac.mm)
        endif()

        add_executable(ZoinGalleryStandaloneShellSmokeTests
            ${ZOIN_STANDALONE_SMOKE_SOURCES})
        target_compile_definitions(ZoinGalleryStandaloneShellSmokeTests PRIVATE
            ZOIN_TEST_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
        target_include_directories(ZoinGalleryStandaloneShellSmokeTests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${CMAKE_CURRENT_BINARY_DIR}
            ${CMAKE_CURRENT_SOURCE_DIR}/include)
        target_link_libraries(ZoinGalleryStandaloneShellSmokeTests PRIVATE
            ZoinGallery::Core
            ZoinGallery::Qml
            Qt${QT_VERSION_MAJOR}::Test
            Qt${QT_VERSION_MAJOR}::Widgets)
        if(WIN32)
            target_link_libraries(ZoinGalleryStandaloneShellSmokeTests PRIVATE
                Dwmapi.lib)
        endif()
        if(APPLE)
            target_link_libraries(ZoinGalleryStandaloneShellSmokeTests PRIVATE
                "-framework AppKit" "-framework CoreServices")
        endif()

        add_test(NAME StandaloneShellSmokeTest
            COMMAND ZoinGalleryStandaloneShellSmokeTests)
        set_tests_properties(StandaloneShellSmokeTest PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QSG_RHI_BACKEND=software")
    endif()
endif()

if(ZOIN_BUILD_BENCHMARKS)
    add_executable(ZoinGalleryDecodeBenchmark
        tests/StandaloneDecodeBenchmark.cpp)
    target_compile_definitions(ZoinGalleryDecodeBenchmark PRIVATE
        ZOIN_BENCH_HAS_WORKER_COUNT=1)
    target_include_directories(ZoinGalleryDecodeBenchmark PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(ZoinGalleryDecodeBenchmark PRIVATE
        ZoinGallery::Core)

    # Dynamic-property/invokable access deliberately keeps this scaffold
    # source-compatible while the reusable layout API evolves. It exercises
    # the real QML module and renderer with a synthetic 10k-entry catalog.
    add_executable(ZoinGalleryLayoutInteractionBenchmark
        tests/LayoutInteractionBenchmark.cpp)
    target_compile_definitions(ZoinGalleryLayoutInteractionBenchmark PRIVATE
        ZOIN_BENCH_QML_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(ZoinGalleryLayoutInteractionBenchmark PRIVATE
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Qml
        Qt${QT_VERSION_MAJOR}::Quick)
endif()

set(ZOIN_QML_FILES
    qml/GalleryPanelFacade.qml
    qml/ViewerViewportGestures.qml
    qml/ViewerResample.qml
    qml/AutoScrollController.qml
    qml/GalleryPanel.qml
    qml/GalleryFileFieldPresentation.qml
    qml/GalleryGroupHeaders.qml
    qml/GalleryViewport.qml
    qml/GalleryPanelOverlays.qml
    qml/GalleryPanelChrome.qml
    qml/GalleryDetailsHeader.qml
    qml/GalleryCursorChrome.qml
    qml/GalleryPointerLayer.qml
    qml/GalleryQuickSearchOverlay.qml
    qml/GalleryQuickSearchFormatter.qml
    qml/GallerySelectionController.qml
    qml/GalleryViewportController.qml
    qml/GalleryCursorController.qml
    qml/GalleryNavigationController.qml
    qml/GalleryPanelInput.qml
    qml/GalleryPanelReconciler.qml
    qml/GalleryPanelMotion.qml
    qml/GalleryPanelDiagnostics.qml
    qml/GalleryDetailsSchema.qml
    qml/GalleryViewerTransitionSource.qml
    qml/GalleryDropdownWheelHandler.qml
    qml/GalleryDropdownScrollView.qml
    qml/GalleryDropdownPopup.qml
    qml/GalleryThemePalette.qml
    qml/GalleryPresentationMetrics.qml
    qml/GalleryExtensionMetrics.qml
    qml/StandaloneGalleryTheme.qml
    qml/StandaloneGalleryPanel.qml
    qml/GalleryEntryDelegateBase.qml
    qml/GalleryInteractiveEntryDelegate.qml
    qml/GalleryEntrySelectionSurface.qml
    qml/GalleryVectorImage.qml
    qml/GalleryVectorSceneCache.qml
    qml/GalleryVectorPreview.qml
    qml/GalleryVectorSwap.qml
    qml/GalleryEntryPreview.qml
    qml/GalleryMotionText.qml
    qml/GalleryThumbnailShaderLayer.qml
    qml/GalleryThumbnailCompactLayer.qml
    qml/GalleryMasonryEntryDelegate.qml
    qml/GalleryEntryActions.qml
    qml/GalleryFolderPreview.qml
    qml/MasonryEntryDelegate.qml
    qml/ColumnsEntryDelegate.qml
    qml/DetailsEntryDelegate.qml
    qml/GridEntryDelegate.qml
    qml/GalleryLayoutDebugZone.qml
    qml/GalleryLayoutDebugPaint.qml
    qml/GalleryVisualHost.qml
    qml/GalleryPreviewVisualHost.qml
    qml/GalleryPreviewLoader.qml
    qml/GalleryFallbackIconHost.qml
    qml/GalleryEntryVisualFactories.qml
    qml/IconsEntryDelegate.qml
      qml/GalleryViewer.qml
      qml/GalleryViewerOsd.qml
      qml/GalleryViewerCatalogController.qml
      qml/GalleryViewerInput.qml
      qml/GalleryPagePresentation.qml
      qml/GalleryPageLabel.qml
      qml/GalleryViewerMotion.qml
      qml/GalleryViewerNavigation.qml
      qml/GalleryViewerSessionReconciler.qml
      qml/GalleryViewerSelectionController.qml
      qml/GalleryViewerSurface.qml
      qml/GalleryViewerTransitionController.qml
      qml/FlickableZoomable.qml
      qml/ViewerHdrPhotos.qml
      qml/ViewerImageLayer.qml
      qml/ViewerSourceController.qml
      qml/ViewerViewportMotion.qml
      qml/ViewerViewportPointerLayer.qml
      qml/GalleryScrollBar.qml
    qml/SphericViewer.qml
    qml/PathControl.qml
    qml/TitleButton.qml
    ZGStyle/Style.qml
    ZGStyle/Button.qml
    ZGStyle/TextField.qml
    ZGStyle/ToolTip.qml
    ZGStyle/Menu.qml
    ZGStyle/MenuItem.qml
    ZGStyle/MenuSeparator.qml)
# Lucide 1.27.0 icons used by the page controls.
set(ZOIN_QML_RESOURCES
    resources/lucide/chevron-left.svg
    resources/lucide/chevron-right.svg
    resources/lucide/play.svg
    resources/lucide/pause.svg
    resources/lucide/LICENSE)

set_source_files_properties(ZGStyle/Style.qml PROPERTIES
    QT_QML_SINGLETON_TYPE TRUE)

if(ZOIN_BUILD_STANDALONE)
    set_source_files_properties(qml/AppSettings.qml PROPERTIES
        QT_QML_SINGLETON_TYPE TRUE)
    list(APPEND ZOIN_QML_FILES
        qml/main.qml
        qml/AppSettings.qml
        qml/SettingsDialog.qml
        qml/SelectedImagesPanel.qml
    qml/ViewerMode.qml
    qml/StandaloneViewerNavigationController.qml
    qml/StandaloneViewerReconciler.qml
    qml/StandaloneViewerInput.qml
    qml/StandaloneViewerSelectionHistoryController.qml
    qml/StandaloneViewerSurface.qml
    qml/StandaloneViewerChrome.qml
    qml/StandalonePanelsSurface.qml
    qml/StandaloneToolbar.qml
    qml/StandaloneShellController.qml
    qml/StandaloneSelectionHistoryWindow.qml
    qml/StandaloneTitleBar.qml
    qml/StandaloneShellOverlays.qml
        qml/RoundCorners.qml
        qml/CacheViewer.qml
        ZGStyle/ScrollBar.qml
        ZGStyle/Slider.qml
        ZGStyle/TabBar.qml
        ZGStyle/TabButton.qml
        ZGStyle/Label.qml)
    list(APPEND ZOIN_QML_RESOURCES ZGStyle/qmldir)

endif()

# Windows can select the OpenGL RHI as well as Direct3D.
set(SHADER_GLSL_FLAGS GLSL "150,300es")
qt_add_shaders(ZoinGalleryQml zoin_gallery_shaders
    BATCHABLE
    ${SHADER_GLSL_FLAGS}
    PREFIX "/ZoinGallery"
    FILES
        "resources/vector_checkerboard.frag"
        "resources/shader.frag"
        "resources/viewer_resample.vert"
        "resources/viewer_resample.frag"
        "resources/sphere.frag"
        "resources/outline.frag")

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    qt_add_shaders(ZoinGalleryQml zoin_gallery_hdr_still_shader
        NOGLSL NOHLSL
        PREFIX "/ZoinGallery"
        OUTPUTS "resources/viewer_resample_hdr_still.frag.qsb"
        DEFINES ZOIN_HDR_STILL=1
        FILES "resources/viewer_resample.frag")
endif()

if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    # Compile HLSL to DXBC at build time on Windows. Compiling the video
    # resampler during its first Direct3D draw can block the UI for seconds.
    qt_add_shaders(ZoinGalleryQml zoin_gallery_video_shader
        BATCHABLE
        PRECOMPILE
        ${SHADER_GLSL_FLAGS}
        PREFIX "/ZoinGallery"
        OUTPUTS "resources/viewer_resample_video.vert.qsb"
                "resources/viewer_resample_video.frag.qsb"
        DEFINES ZOIN_VIDEO_SHADER=1
        FILES "resources/viewer_resample.vert" "resources/viewer_resample.frag")
    # Retain the original sampling path for numerical A/B regressions and
    # opt-in diagnostics. It shares the production vertex/uniform interface.
    qt_add_shaders(ZoinGalleryQml zoin_gallery_video_reference_shader
        PRECOMPILE
        ${SHADER_GLSL_FLAGS}
        PREFIX "/ZoinGallery"
        BASE "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUTS "resources/viewer_resample_video_reference.frag.qsb"
        DEFINES ZOIN_VIDEO_SHADER=1 ZOIN_REFERENCE_SAMPLING=1
        FILES "resources/viewer_resample.frag")
    qt_add_shaders(ZoinGalleryQml zoin_gallery_video_linear_shader
        PRECOMPILE
        ${SHADER_GLSL_FLAGS}
        PREFIX "/ZoinGallery"
        OUTPUTS "resources/viewer_video_linear.frag.qsb"
        DEFINES ZOIN_VIDEO_SHADER=1 ZOIN_LINEAR_VIDEO_PASS=1
        FILES "resources/viewer_resample.frag")
    qt_add_shaders(ZoinGalleryQml zoin_gallery_video_hdr_shader
        PRECOMPILE
        ${SHADER_GLSL_FLAGS}
        PREFIX "/ZoinGallery"
        OUTPUTS "resources/viewer_resample_video_hdr.frag.qsb"
        DEFINES ZOIN_VIDEO_SHADER=1 ZOIN_HDR_VIDEO_OUTPUT=1
        FILES "resources/viewer_resample.frag")
endif()

qt_add_resources(ZoinGalleryQml zoin_gallery_assets
    PREFIX "/ZoinGallery"
    FILES
        resources/ThumbnailsShadow.png
        resources/ThumbnailsShadow@2x.png
        resources/FileIcon.svg
        resources/FolderIcon.svg
        resources/ImageIcon.svg
        resources/VideoPlay.svg
        resources/VideoPlayFilled.svg
        resources/ScrollMode.svg
        resources/ScrollModeDown.svg
        resources/ScrollModeUp.svg
        resources/Logo.svg
        resources/DriveIcon.svg
        resources/NetworkDriveIcon.svg
        resources/Up.svg
        resources/Back.svg
        resources/Forward.svg
        resources/SearchBack.svg
        resources/SearchClose.svg
        resources/SearchNext.svg
        resources/PathSeparator.svg
        resources/ListView.svg
        resources/GridView.svg
        resources/WindowClose.svg
        resources/WindowMaximize.svg
        resources/WindowMinimize.svg
        resources/WindowRestore.svg
        resources/WindowFullscreen.svg
        resources/ExifCamera.svg
        resources/ExifDateTime.svg
        resources/ExifHdr.svg
        resources/ExifImage.svg
        resources/ExifLocation.svg
        resources/ExifShooting.svg
        resources/RecursiveView.svg
        resources/Sort.svg
        resources/SphereScroll.svg
        resources/SphereScrollIdle.svg
        resources/Sphere.svg
        resources/Settings.svg
        resources/TildeLock.svg
        resources/SelectionHistory.svg
        resources/SelectionCheck.svg
        resources/Copy.svg
        resources/PanelClose.svg
        resources/ZoinGallery.ico)

# A standalone checkout may keep Qt Creator's language-server metadata beside
# the sources. When embedded as a submodule, generating that file would dirty
# the parent repository after every configure.
option(ZOIN_GENERATE_QMLLS_INI
    "Generate .qmlls.ini in the ZoinGallery source tree"
    ${PROJECT_IS_TOP_LEVEL})
set(QT_QML_GENERATE_QMLLS_INI ${ZOIN_GENERATE_QMLLS_INI})

if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    list(APPEND ZOIN_QML_FILES
        qml/VideoSubtitle.mjs
        qml/GalleryVideoPlaybackSurface.qml
        qml/GalleryHdrVideoWindow.qml)
endif()

# Set QTP0004 policy to NEW to generate qmldir files for each directory with QML files
qt_policy(SET QTP0004 NEW)

set(_zoin_qml_install_args)
if(Qt6_VERSION VERSION_GREATER_EQUAL "6.11")
    list(APPEND _zoin_qml_install_args
        INSTALLED_QMLDIR_PATH "lib/qml/ZoinGallery/qmldir")
endif()
set(ZOIN_QML_CPP_SOURCES ViewerResampleEffect.h ViewerResampleEffect.cpp
    MacVideoEdr.h MacVideoEdr.cpp MacHdrImage.h MacHdrImage.cpp)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    list(APPEND ZOIN_QML_CPP_SOURCES MacHdrImage_mac.mm MacTiffGainMap.h MacTiffGainMap.mm)
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    list(APPEND ZOIN_QML_CPP_SOURCES MacVideoEdr_mac.mm MacVideoSample.mm MacVideoSample.h)
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    list(APPEND ZOIN_QML_CPP_SOURCES
        ViewerLinearVideoTexture.h
        ViewerLinearVideoTexture.cpp
        ViewerVideoFrameSource.h
        ViewerVideoFrameSource.cpp
        HdrDisplay.h
        HdrVideoOutput.h
        HdrVideoOutput.cpp)
    if(WIN32)
        list(APPEND ZOIN_QML_CPP_SOURCES HdrDisplayWindows.cpp)
    else()
        list(APPEND ZOIN_QML_CPP_SOURCES HdrDisplayUnsupported.cpp)
    endif()
endif()
qt6_add_qml_module(ZoinGalleryQml
    URI ZoinGallery
    VERSION 1.0
    RESOURCE_PREFIX /
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ZoinGallery"
    INSTALLED_PLUGIN_TARGET ZoinGallery::ZoinGalleryQmlplugin
    ${_zoin_qml_install_args}
    SOURCES ${ZOIN_QML_CPP_SOURCES}
    QML_FILES ${ZOIN_QML_FILES}
    RESOURCES ${ZOIN_QML_RESOURCES}
    )

if(TARGET ZoinGalleryQmlplugin)
    add_library(ZoinGallery::ZoinGalleryQmlplugin ALIAS
        ZoinGalleryQmlplugin)
endif()

function(zoin_attach_qml_plugin target)
    if(NOT TARGET ${target} OR NOT TARGET ZoinGalleryQmlplugin)
        return()
    endif()

    add_dependencies(${target} ZoinGalleryQmlplugin)

    # A dynamic QML plugin is discovered through qmldir. A static plugin must
    # instead be linked into every QML entry point together with Qt's generated
    # import object; an order-only dependency leaves the module unavailable at
    # runtime and can accidentally appear to work when a stale DLL is present.
    get_target_property(_zoin_qml_plugin_type ZoinGalleryQmlplugin TYPE)
    if(_zoin_qml_plugin_type STREQUAL "STATIC_LIBRARY")
        target_link_libraries(${target} PRIVATE ZoinGalleryQmlplugin)
        if(TARGET ZoinGalleryQmlplugin_init)
            target_link_libraries(${target} PRIVATE
                ZoinGalleryQmlplugin_init)
        endif()
    endif()
endfunction()

foreach(_zoin_qml_entry_point IN ITEMS
    ZoinGallery
    ZoinGallerySessionTests
    ZoinGalleryQmlInteractionTests
    ZoinGalleryReusableViewerPrimitivesTests
    ViewerResampleGpuTests
    ZoinGalleryEntryHoverTests
    ZoinGalleryPanelGestureTests
    ZoinGalleryMasonryLayoutModesTests
    ZoinGalleryStandaloneShellSmokeTests
    ZoinGalleryLayoutInteractionBenchmark)
    zoin_attach_qml_plugin(${_zoin_qml_entry_point})
endforeach()

if (ZOIN_BUILD_STANDALONE AND USE_QWK)
    target_link_libraries(ZoinGallery PRIVATE QWindowKit::Quick)
endif()

# Link Dwmapi.lib on Windows
if (WIN32 AND ZOIN_BUILD_STANDALONE)
    target_link_libraries(ZoinGallery PRIVATE Dwmapi.lib)
endif()

# Link with Conan 2 packages
set(ZOIN_FFMPEG_TARGETS)
if(ZOIN_ENABLE_VIDEO_THUMBNAILS AND ZOIN_ENABLE_FFMPEG_BACKEND)
    find_package(ffmpeg CONFIG REQUIRED)
    foreach(ffmpeg_component IN ITEMS avcodec avformat avutil swresample swscale)
        if(TARGET ffmpeg::${ffmpeg_component})
            list(APPEND ZOIN_FFMPEG_TARGETS ffmpeg::${ffmpeg_component})
        elseif(TARGET FFmpeg::${ffmpeg_component})
            list(APPEND ZOIN_FFMPEG_TARGETS FFmpeg::${ffmpeg_component})
        endif()
    endforeach()
    if(NOT ZOIN_FFMPEG_TARGETS)
        message(FATAL_ERROR
            "FFmpeg was found, but no avcodec/avformat component targets were exported")
    endif()
endif()

target_link_libraries(ZoinGalleryCore PUBLIC
    Qt${QT_VERSION_MAJOR}::Core 
    Qt${QT_VERSION_MAJOR}::Quick
    Qt${QT_VERSION_MAJOR}::Concurrent 
    Qt${QT_VERSION_MAJOR}::QuickVectorImage
    Qt${QT_VERSION_MAJOR}::Svg 
    Qt${QT_VERSION_MAJOR}::QuickControls2
    TIFF::TIFF
    tiffxx
    libraw::libraw
    PNG::PNG
    JPEG::JPEG
    libjpeg-turbo::libjpeg-turbo
    libheif::heif
    WebP::webp
    WebP::webpdemux
)
target_link_libraries(ZoinGalleryCore PRIVATE
    Qt${QT_VERSION_MAJOR}::QuickPrivate
    Qt${QT_VERSION_MAJOR}::QuickShapesPrivate
    Qt${QT_VERSION_MAJOR}::QuickControls2Impl
    Qt${QT_VERSION_MAJOR}::QuickControls2ImplPrivate
    Qt${QT_VERSION_MAJOR}::QuickVectorImageGeneratorPrivate
    avif)
if(TARGET F4PsdDecoder)
    target_compile_definitions(ZoinGalleryCore PRIVATE ZOIN_ENABLE_PSD)
    target_link_libraries(ZoinGalleryCore PRIVATE F4PsdDecoder)
endif()
if(ZOIN_ENABLE_VIDEO_THUMBNAILS)
    target_link_libraries(ZoinGalleryCore PUBLIC
        Qt${QT_VERSION_MAJOR}::Multimedia)
endif()
if(ZOIN_ENABLE_PDF)
    target_compile_definitions(ZoinGalleryCore PRIVATE ZOIN_ENABLE_PDF)
    target_link_libraries(ZoinGalleryCore PRIVATE Qt6::Pdf)
endif()
if(ZOIN_FFMPEG_TARGETS)
    target_link_libraries(ZoinGalleryCore PUBLIC ${ZOIN_FFMPEG_TARGETS})
endif()
target_link_libraries(ZoinGalleryQml PRIVATE
    Qt${QT_VERSION_MAJOR}::Qml
    Qt${QT_VERSION_MAJOR}::Quick
    Qt${QT_VERSION_MAJOR}::GuiPrivate
    Qt${QT_VERSION_MAJOR}::QuickControls2)
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_link_libraries(ZoinGalleryQml PRIVATE Qt6::QuickPrivate Qt6::Concurrent
        "-framework AppKit" "-framework CoreImage" "-framework ImageIO" "-framework Metal" "-framework QuartzCore")
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    target_link_libraries(ZoinGalleryQml PRIVATE ${ZOIN_FFMPEG_TARGETS}
        "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo" "-framework QuartzCore")
endif()
if(ZOIN_ENABLE_VIDEO_PLAYBACK)
    target_link_libraries(ZoinGalleryQml PRIVATE
        Qt${QT_VERSION_MAJOR}::QuickPrivate
        Qt${QT_VERSION_MAJOR}::MultimediaPrivate)
endif()

if(ZOIN_BUILD_STANDALONE)
    target_link_libraries(ZoinGallery PRIVATE
        ZoinGallery::Core
        ZoinGallery::Qml
        Qt${QT_VERSION_MAJOR}::Widgets)
endif()

# Remove the hardcoded library paths
# Add specific library paths if the targets don't work
if(NOT TARGET TIFF::TIFF OR NOT TARGET libraw::libraw OR NOT TARGET PNG::PNG
   OR NOT TARGET libjpeg-turbo::libjpeg-turbo OR NOT TARGET WebP::webp OR NOT TARGET WebP::webpdemux)
    message(WARNING "Some Conan targets are missing. Please check your Conan installation.")
endif()

if(USE_EXIV2)
    target_link_libraries(ZoinGalleryCore PUBLIC exiv2::exiv2)
endif()

if(APPLE AND ZOIN_BUILD_STANDALONE)
    set(MACOSX_BUNDLE_ICON_FILE ${ICON_FILENAME})
    set_source_files_properties(${ICON_PATH} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources")
    set_target_properties(ZoinGallery
        PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist")

    # configure RPATH to find Qt
    find_package(Qt6 ${QT_REQUIRED_VERSION} COMPONENTS Core)
    get_target_property(_qmake_executable Qt6::qmake IMPORTED_LOCATION)
    get_filename_component(_qt_bin_dir "${_qmake_executable}" DIRECTORY)
    target_link_options(ZoinGallery PRIVATE
        "-Wl,-rpath,${_qt_bin_dir}/../lib/,-rpath,@loader_path/../Frameworks,-rpath,@executable_path/../,-rpath,@executable_path/../Frameworks"
        )
    target_link_libraries(ZoinGallery PRIVATE "-framework AppKit" "-framework CoreServices")

    if(ZOIN_MACOS_CODE_SIGN)
        find_program(CODESIGN_EXECUTABLE codesign)
        if(NOT CODESIGN_EXECUTABLE)
            message(WARNING "codesign was not found; ZoinGallery.app will not be signed after build.")
        elseif(ZOIN_MACOS_CODE_SIGN_IDENTITY STREQUAL "")
            message(WARNING "ZOIN_MACOS_CODE_SIGN_IDENTITY is empty; ZoinGallery.app will not be signed after build.")
        else()
            set(_zoin_codesign_identity_found TRUE)
            find_program(SECURITY_EXECUTABLE security)
            if(SECURITY_EXECUTABLE)
                execute_process(
                    COMMAND "${SECURITY_EXECUTABLE}" find-identity -p codesigning
                    OUTPUT_VARIABLE _zoin_codesign_identities
                    ERROR_QUIET
                    OUTPUT_STRIP_TRAILING_WHITESPACE)
                string(FIND "${_zoin_codesign_identities}" "\"${ZOIN_MACOS_CODE_SIGN_IDENTITY}\"" _zoin_codesign_identity_pos)
                if(_zoin_codesign_identity_pos EQUAL -1)
                    set(_zoin_codesign_identity_found FALSE)
                endif()
            endif()

            if(_zoin_codesign_identity_found)
                message(STATUS "Code signing macOS app with identity: ${ZOIN_MACOS_CODE_SIGN_IDENTITY}")
                add_custom_command(TARGET ZoinGallery POST_BUILD
                    COMMAND "${CODESIGN_EXECUTABLE}" --force --deep --timestamp=none --sign "${ZOIN_MACOS_CODE_SIGN_IDENTITY}" "$<TARGET_BUNDLE_DIR:ZoinGallery>"
                    COMMENT "Code signing ZoinGallery.app"
                    VERBATIM)
            else()
                message(WARNING "Code signing identity '${ZOIN_MACOS_CODE_SIGN_IDENTITY}' was not found; ZoinGallery.app will not be signed after build.")
            endif()
        endif()
    endif()
endif()

option(ZOIN_ENABLE_INSTALL "Generate ZoinGallery package installation rules" ON)

if(ZOIN_ENABLE_INSTALL)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS ZoinGalleryCore ZoinGalleryQml
    EXPORT ZoinGalleryTargets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
if(TARGET ZoinGalleryQmlplugin)
    install(TARGETS ZoinGalleryQmlplugin
        EXPORT ZoinGalleryTargets
        RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}/qml/ZoinGallery"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}/qml/ZoinGallery"
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}/qml/ZoinGallery")
endif()
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ZoinGallery/"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/qml/ZoinGallery"
    FILES_MATCHING
        PATTERN "qmldir"
        PATTERN "*.qml"
        PATTERN "*.qmltypes")
install(DIRECTORY resources/
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/qml/ZoinGallery/resources"
    FILES_MATCHING
        PATTERN "*.frag"
        PATTERN "*.svg"
        PATTERN "*.png"
        PATTERN "*.ico"
        PATTERN "lucide/LICENSE")

# Conan editable consumers resolve this build-tree package directly. Keeping
# it beside an exported targets file makes the editable and installed package
# expose the same target names and QML metadata.
set(_zoin_build_config_dir
    "${CMAKE_CURRENT_BINARY_DIR}/cmake/ZoinGallery")
file(MAKE_DIRECTORY "${_zoin_build_config_dir}")
export(EXPORT ZoinGalleryTargets
    FILE "${_zoin_build_config_dir}/ZoinGalleryTargets.cmake"
    NAMESPACE ZoinGallery::)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ZoinGalleryBuildTreeConfig.cmake.in"
    "${_zoin_build_config_dir}/ZoinGalleryConfig.cmake"
    @ONLY)

configure_package_config_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ZoinGalleryConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/ZoinGalleryConfig.cmake"
    INSTALL_DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ZoinGallery")
write_basic_package_version_file(
    "${CMAKE_CURRENT_BINARY_DIR}/ZoinGalleryConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)
write_basic_package_version_file(
    "${_zoin_build_config_dir}/ZoinGalleryConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion)

install(EXPORT ZoinGalleryTargets
    FILE ZoinGalleryTargets.cmake
    NAMESPACE ZoinGallery::
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ZoinGallery")
install(FILES
    "${CMAKE_CURRENT_BINARY_DIR}/ZoinGalleryConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/ZoinGalleryConfigVersion.cmake"
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ZoinGallery")
endif()
