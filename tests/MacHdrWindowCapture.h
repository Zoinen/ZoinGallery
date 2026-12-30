#pragma once

#include <QImage>

class QQuickWindow;

#ifdef Q_OS_MACOS
#include <CoreGraphics/CoreGraphics.h>

bool canCaptureMacHdrHighlights(QQuickWindow *);
QImage captureMacHdrWindow(CGWindowID, QSize, const QString &tiffPath = {}) API_AVAILABLE(macos(15.0));
QImage captureMacHdrWindow(QQuickWindow *);
#endif
