#pragma once

#include <QVariantMap>
#include <algorithm>

namespace ZoinGallery {

// Ranges describe survivors of one directory observation. Keep the mapping
// proportional to the number of ranges, even for a sparse million-row panel.
class CatalogDelta {
public:
    bool read(const QVariantMap &delta, int oldCount, int newCount) {
        const auto values = delta.value(QStringLiteral("ranges"));
        bool ok = false;
        if (values.metaType().id() != QMetaType::QVariantList
            || delta.value(QStringLiteral("oldTotalCount")).toInt(&ok) != oldCount
            || !ok || oldCount < 0 || newCount < 0)
            return false;
        QList<Range> ranges;
        int next = 0;
        const auto list = values.toList();
        ranges.reserve(list.size());
        for (const auto &value : list) {
            const auto map = value.toMap();
            bool a = false, b = false, c = false;
            const int old = map.value(QStringLiteral("oldIndex")).toInt(&a);
            const int row = map.value(QStringLiteral("index")).toInt(&b);
            const int count = map.value(QStringLiteral("count")).toInt(&c);
            if (!a || !b || !c || old < 0 || row < next || count <= 0
                || count > oldCount - old || count > newCount - row)
                return false;
            ranges.append({old, row, count});
            next = row + count;
        }
        std::sort(ranges.begin(), ranges.end(),
                  [](Range a, Range b) { return a.old < b.old; });
        for (qsizetype i = 1; i < ranges.size(); ++i)
            if (ranges[i].old < ranges[i - 1].old + ranges[i - 1].count)
                return false;
        m_ranges.swap(ranges);
        return true;
    }

    int newRow(int old) const {
        const auto it = std::lower_bound(m_ranges.cbegin(), m_ranges.cend(), old,
            [](Range range, int value) { return range.old + range.count <= value; });
        return it == m_ranges.cend() || old < it->old ? -1 : it->row + (old - it->old);
    }

    bool preservesPrefix(int count) const {
        return m_ranges.size() == 1 && m_ranges.first().old == 0
            && m_ranges.first().row == 0 && m_ranges.first().count == count;
    }

private:
    struct Range { int old, row, count; };
    QList<Range> m_ranges;
};

} // namespace ZoinGallery
