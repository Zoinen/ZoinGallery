#include "TextThumbnail.h"

#include <QAbstractTextDocumentLayout>
#include <QFontDatabase>
#include <QPainter>
#include <QStringDecoder>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

namespace ZoinGallery::TextThumbnail {
namespace {

QString decodePrefix(QByteArrayView bytes)
{
    // A prefix can end in the middle of a UTF-8 sequence or UTF-16 pair.
    // A stateful decoder holds that unfinished character back.
    const auto encoding = QStringConverter::encodingForData(bytes).value_or(QStringConverter::Utf8);
    QStringDecoder decoder(encoding);
    QString text = decoder(bytes);
    if (decoder.hasError() && encoding == QStringConverter::Utf8)
        text = QString::fromLocal8Bit(bytes);
    if (text.contains(QChar::Null))
        return {};

    constexpr int maxCharacters = 1536;
    if (text.size() > maxCharacters)
        text.truncate(maxCharacters - int(text.at(maxCharacters - 1).isHighSurrogate()));
    return text;
}

#if QT_CONFIG(textmarkdownreader)
void setMarkdown(QTextDocument &document, const QString &text)
{
    document.setMarkdown(text, QTextDocument::MarkdownNoHTML);
    // Layout is still disabled. Replace images with their alt text before
    // the text engine can fetch a resource. Keep literal markup in code.
    // Markdown embeds the desktop link colour, which can be pale on paper.
    QList<QTextCursor> spans;
    for (auto block = document.begin(); block.isValid(); block = block.next()) {
        for (auto it = block.begin(); !it.atEnd(); ++it) {
            const auto fragment = it.fragment();
            const auto format = fragment.charFormat();
            if (!format.isImageFormat() && !format.isAnchor())
                continue;
            QTextCursor cursor(&document);
            cursor.setPosition(fragment.position());
            cursor.setPosition(fragment.position() + fragment.length(), QTextCursor::KeepAnchor);
            spans.append(cursor);
        }
    }
    QTextCharFormat link;
    link.setForeground(QColor(26, 94, 161));
    for (auto &cursor : spans) {
        const auto format = cursor.charFormat();
        if (format.isImageFormat())
            cursor.insertText(format.stringProperty(QTextFormat::ImageAltText), QTextCharFormat{});
        else
            cursor.mergeCharFormat(link);
    }
}
#endif

} // namespace

QImage render(QByteArrayView prefix, const QString &name)
{
    const QString text = decodePrefix(prefix.first(qMin(prefix.size(), qsizetype(PrefixBytes))));
    if (QStringView(text).trimmed().isEmpty())
        return {};

    const bool markdown = name.endsWith(QLatin1StringView(".md"), Qt::CaseInsensitive);
    QFont font = QFontDatabase::systemFont(markdown ? QFontDatabase::GeneralFont
                                                   : QFontDatabase::FixedFont);
    if (!markdown) {
        font.setStyleHint(QFont::Monospace);
        font.setFamilies({QStringLiteral("Consolas"), QStringLiteral("Menlo"),
                          QStringLiteral("DejaVu Sans Mono"), font.family()});
    }
    font.setStyleStrategy(QFont::NoSubpixelAntialias);
    font.setPixelSize(22);
    QTextDocument document;
    document.setUndoRedoEnabled(false);
    document.setLayoutEnabled(false);
    document.setDefaultFont(font);
    document.setDocumentMargin(0);
    constexpr int inset = 26;
    const QRect body = QRect(QPoint(), PageSize).adjusted(inset, inset, -inset, -inset);
    document.setTextWidth(body.width());
#if QT_CONFIG(textmarkdownreader)
    if (markdown) {
        setMarkdown(document, text);
    } else
#endif
    {
        document.setPlainText(text);
    }
    document.setLayoutEnabled(true);

    QImage page(PageSize, QImage::Format_RGB32);
    page.fill(QColor(249, 250, 252));
    QPainter painter(&page);
    painter.setClipRect(body);
    painter.translate(body.topLeft());
    QAbstractTextDocumentLayout::PaintContext context;
    context.clip = QRectF(QPointF(), body.size());
    context.palette.setColor(QPalette::Text, QColor(27, 36, 48));
    document.documentLayout()->draw(&painter, context);
    return page;
}

} // namespace ZoinGallery::TextThumbnail
