#pragma once

#include <QtCore/qglobal.h>
#include <cmath>

QT_BEGIN_NAMESPACE
// Optional renderer capability; all access is on the render thread. The pointer
// and function table have library lifetime. A sample is valid only in a Qt
// animation callback; unsupported drivers retain the ordinary animation clock.
struct F4AnimationClockInterface {
    quint32 version;
    quint32 size;
    bool (*sample)(double *milliseconds);
};
QT_END_NAMESPACE

class GalleryAnimationClock {
public:
    explicit GalleryAnimationClock(qreal refreshRate = 0)
        : _frameMs(refreshRate > 0 ? 1000.0 / refreshRate : 0) {}

    qreal deltaSeconds(int qtElapsedMilliseconds, const F4AnimationClockInterface *api) {
        double milliseconds = -1;
        const bool valid = api && api->version == 1
            && api->size >= sizeof(F4AnimationClockInterface) && api->sample
            && api->sample(&milliseconds) && std::isfinite(milliseconds) && milliseconds >= 0;
        qreal elapsed = qMax(0, qtElapsedMilliseconds) / 1000.0;
        if (valid && api == _interface && _milliseconds >= 0 && milliseconds >= _milliseconds)
            elapsed = (milliseconds - _milliseconds) / 1000.0;
        // Stock Qt truncates the accumulated VSync time to integer milliseconds
        // (6, 6, 6, 7 at 160 Hz). Only reconstruct a single tick if both it and
        // the accumulated time stay within Qt's sub-millisecond rounding error.
        // Duplicate ticks, stalls and incompatible rates keep Qt's actual delta.
        if (!api && qtElapsedMilliseconds > 0 && _frameMs > 0) {
            const qreal correction = _frameMs - qtElapsedMilliseconds;
            if (qAbs(correction) < 1 && qAbs(_offsetMs + correction) < 1) {
                _offsetMs += correction;
                elapsed = _frameMs / 1000.0;
            }
        }
        _interface = valid ? api : nullptr;
        _milliseconds = valid ? milliseconds : -1;
        return elapsed;
    }
    void reset() { _interface = nullptr; _milliseconds = -1; _offsetMs = 0; }
private:
    qreal _frameMs = 0;
    qreal _offsetMs = 0;
    const F4AnimationClockInterface *_interface = nullptr;
    double _milliseconds = -1;
};
