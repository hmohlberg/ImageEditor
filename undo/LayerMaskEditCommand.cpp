/* 
* Copyright 2026 Forschungszentrum Jülich
*
* Licensed under the Apache License, Version 2.0 (the "License");
* you may not use this file except in compliance with the License.
* You may obtain a copy of the License at
*
*    https://www.apache.org/licenses/LICENSE-2.0
*
* Unless required by applicable law or agreed to in writing, software
* distributed under the License is distributed on an "AS IS" BASIS,
* WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
* See the License for the specific language governing permissions and
* limitations under the License.
*
*/

#include "LayerMaskEditCommand.h"

#include "../core/Config.h"
#include "../layer/LayerItem.h"

#include <QDataStream>
#include <QIODevice>
#include <QtMath>

#include <cstring>
#include <limits>

namespace {
constexpr int bytesPerRun = 10;

QImage argbView(const QImage& image)
{
    if (image.format() == QImage::Format_ARGB32 ||
        image.format() == QImage::Format_ARGB32_Premultiplied ||
        image.format() == QImage::Format_RGB32)
        return image;
    return image.convertToFormat(QImage::Format_ARGB32);
}

QTransform sourceToDisplay(const LayerItem& layer, const QSize& sourceSize)
{
    const QTransform transform = layer.totalTransform();
    if (transform.isIdentity())
        return {};
    const auto mode = EditorStyle::instance().interpolationMode();
    if (mode == EditorStyle::InterpolationMode::Nearest || mode == EditorStyle::InterpolationMode::Linear)
        return QImage::trueMatrix(transform, sourceSize.width(), sourceSize.height());

    const QPointF origin = transform.mapRect(QRectF(QPointF(), QSizeF(sourceSize))).topLeft();
    return transform * QTransform::fromTranslate(-origin.x(), -origin.y());
}
}

LayerMaskEditCommand::LayerMaskEditCommand(LayerItem* layer, QSize size, QList<Run> runs)
    : m_layer(layer), m_size(size), m_runs(std::move(runs))
{
    setText(QObject::tr("Edit mask of Layer %1").arg(layer->id()));
    const QByteArray maskIcon =
        "<svg viewBox='0 0 64 64' xmlns='http://www.w3.org/2000/svg'>"
        "<path d='M23 51 H11 Q7 51 7 47 V14 Q7 10 11 10 H49 Q53 10 53 14 V18' "
        "fill='none' stroke='white' stroke-width='4' stroke-linecap='round'/>"
        "<path d='M14 17 H23 V26 H14 Z M23 26 H32 V35 H23 Z' fill='white'/>"
        "<path d='M29 40 L44 25 Q47 22 50 25 L57 32 Q60 35 57 38 L42 53 "
        "Q39 56 36 53 L29 46 Q26 43 29 40 Z M36 33 L49 46' "
        "fill='none' stroke='white' stroke-width='4' stroke-linejoin='round'/>"
        "</svg>";
    setIcon(getIconFromSvg(maskIcon));
}

LayerMaskEditCommand* LayerMaskEditCommand::create(LayerItem* layer, const QImage& before, const QImage& after)
{
    if (!layer || before.isNull() || before.size() != after.size())
        return nullptr;
    const QSize size = layer->originalImage().size();
    if (size.isEmpty() || qint64(size.width()) * size.height() > std::numeric_limits<quint32>::max())
        return nullptr;
    const auto oldDisplay = argbView(before);
    const auto newDisplay = argbView(after);
    if (oldDisplay.isNull() || newDisplay.isNull())
        return nullptr;

    const QImage& mask = layer->alphaMask();
    const QTransform mapping = sourceToDisplay(*layer, size);
    const bool direct = mapping.isIdentity();
    const QRect sourceRect = QRect(QPoint(), size);
    QRect scanned = direct ? sourceRect.intersected(after.rect()) : sourceRect;
    QHash<quint32, quint8> subpixelEdits;
    if (!direct) {
        bool invertible = false;
        const QTransform inverse = mapping.inverted(&invertible);
        if (!invertible)
            return nullptr;

        // Find the edited display area before mapping source pixels. The two
        // images can use different premultiplication, so compare alpha only.
        QRect edited;
        for (int y = 0; y < after.height(); ++y) {
            const auto* oldRow = reinterpret_cast<const QRgb*>(oldDisplay.constScanLine(y));
            const auto* newRow = reinterpret_cast<const QRgb*>(newDisplay.constScanLine(y));
            int first = 0;
            while (first < after.width() && qAlpha(oldRow[first]) == qAlpha(newRow[first]))
                ++first;
            if (first == after.width())
                continue;
            int last = after.width() - 1;
            while (qAlpha(oldRow[last]) == qAlpha(newRow[last]))
                --last;
            edited |= QRect(first, y, last - first + 1, 1);
            // A one-pixel display edit can fall between source pixel centers.
            // Assign it to the nearest source pixel if its center was untouched.
            for (int x = first; x <= last; ++x) {
                if (qAlpha(oldRow[x]) == qAlpha(newRow[x]))
                    continue;
                const QPointF mapped = inverse.map(QPointF(x + 0.5, y + 0.5));
                const QPoint source(qFloor(mapped.x()), qFloor(mapped.y()));
                if (!sourceRect.contains(source))
                    continue;
                const QPointF center = mapping.map(QPointF(source) + QPointF(0.5, 0.5));
                const QPoint sample(qFloor(center.x()), qFloor(center.y()));
                if (after.rect().contains(sample) &&
                    qAlpha(oldDisplay.pixel(sample)) != qAlpha(newDisplay.pixel(sample)))
                    continue;
                const quint32 offset = quint32(qint64(source.y()) * size.width() + source.x());
                const quint8 alpha = quint8(qAlpha(newRow[x]));
                auto it = subpixelEdits.find(offset);
                if (it == subpixelEdits.end())
                    subpixelEdits.insert(offset, alpha);
                else
                    *it = qMin(*it, alpha);
            }
        }
        if (edited.isEmpty())
            return nullptr;
        scanned = sourceRect.intersected(inverse.mapRect(QRectF(edited)).toAlignedRect());
    }

    QList<Run> runs;
    for (int y = scanned.top(); y <= scanned.bottom(); ++y) {
        const uchar* sourceMask = mask.isNull() ? nullptr : mask.constScanLine(y);
        const auto* oldRow = direct ? reinterpret_cast<const QRgb*>(oldDisplay.constScanLine(y)) : nullptr;
        const auto* newRow = direct ? reinterpret_cast<const QRgb*>(newDisplay.constScanLine(y)) : nullptr;
        for (int x = scanned.left(); x <= scanned.right(); ++x) {
            const quint32 offset = quint32(qint64(y) * size.width() + x);
            int oldAlpha, newAlpha;
            if (direct) {
                oldAlpha = qAlpha(oldRow[x]);
                newAlpha = qAlpha(newRow[x]);
            } else {
                const QPointF mapped = mapping.map(QPointF(x + 0.5, y + 0.5));
                const QPoint sample(qFloor(mapped.x()), qFloor(mapped.y()));
                if (const auto fallback = subpixelEdits.constFind(offset); fallback != subpixelEdits.cend()) {
                    oldAlpha = -1;
                    newAlpha = *fallback;
                } else {
                    if (!after.rect().contains(sample))
                        continue;
                    oldAlpha = qAlpha(oldDisplay.pixel(sample));
                    newAlpha = qAlpha(newDisplay.pixel(sample));
                }
            }
            if (oldAlpha == newAlpha)
                continue;
            const quint8 oldSource = sourceMask ? sourceMask[x] : 255;
            const quint8 newSource = quint8(newAlpha);
            if (oldSource == newSource)
                continue;

            if (!runs.isEmpty() && runs.last().offset + runs.last().length == offset &&
                runs.last().before == oldSource && runs.last().after == newSource) {
                ++runs.last().length;
            } else {
                runs.append({offset, 1, oldSource, newSource});
            }
        }
    }
    return runs.isEmpty() ? nullptr : new LayerMaskEditCommand(layer, size, std::move(runs));
}

void LayerMaskEditCommand::apply(bool redo)
{
    if (m_layer->originalImage().size() != m_size)
        return;
    if (redo)
        m_hadImplicitMask = m_layer->alphaMask().isNull();

    if (!redo && m_hadImplicitMask) {
        m_layer->setAlphaMask(QImage());
    } else {
        QImage& mask = m_layer->ensureAlphaMask();
        if (mask.isNull())
            return;
        for (const Run& run : std::as_const(m_runs)) {
            quint32 offset = run.offset;
            quint32 remaining = run.length;
            while (remaining > 0) {
                const int y = int(offset / m_size.width());
                const int x = int(offset % m_size.width());
                const quint32 span = qMin(remaining, quint32(m_size.width() - x));
                std::memset(mask.scanLine(y) + x, redo ? run.after : run.before, span);
                offset += span;
                remaining -= span;
            }
        }
    }

    auto lut = m_layer->activeLut();
    if (lut.isEmpty()) {
        lut.resize(256);
        for (int i = 0; i < lut.size(); ++i)
            lut[i] = qRgb(i, i, i);
    }
    m_layer->applyLutWithTransform(lut);
}

void LayerMaskEditCommand::undo()
{
    if (!m_silent && !m_deleted)
        apply(false);
}

void LayerMaskEditCommand::redo()
{
    if (!m_silent && !m_deleted)
        apply(true);
}

AbstractCommand* LayerMaskEditCommand::clone() const
{
    auto* command = new LayerMaskEditCommand(m_layer, m_size, m_runs);
    command->setText(text());
    command->setSilent(isSilent());
    command->markDeleted(isDeleted());
    return command;
}

QJsonObject LayerMaskEditCommand::toJson() const
{
    QJsonObject json = AbstractCommand::toJson();
    json["type"] = type();
    json["layerId"] = m_layer->id();
    json["width"] = m_size.width();
    json["height"] = m_size.height();
    QByteArray data;
    QDataStream out(&data, QIODevice::WriteOnly);
    out.setByteOrder(QDataStream::LittleEndian);
    for (const Run& run : m_runs)
        out << run.offset << run.length << run.before << run.after;
    json["alphaRuns"] = QString::fromLatin1(data.toBase64());
    return json;
}

LayerMaskEditCommand* LayerMaskEditCommand::fromJson(const QJsonObject& json, const QList<LayerItem*>& layers)
{
    const int id = json["layerId"].toInt(-1);
    auto* layer = getLayerItem(layers, id);
    const QSize size(json["width"].toInt(), json["height"].toInt());
    const quint64 pixels = size.isEmpty() ? 0 : quint64(size.width()) * size.height();
    const auto decoded = QByteArray::fromBase64Encoding(json["alphaRuns"].toString().toLatin1(),
                                                       QByteArray::AbortOnBase64DecodingErrors);
    if (!layer || !pixels || pixels > std::numeric_limits<quint32>::max() || !decoded ||
        decoded.decoded.isEmpty() || decoded.decoded.size() % bytesPerRun) {
        qWarning() << "Invalid layer mask edit for layer" << id;
        return nullptr;
    }

    QList<Run> runs;
    QDataStream in(decoded.decoded);
    in.setByteOrder(QDataStream::LittleEndian);
    quint64 end = 0;
    while (!in.atEnd()) {
        Run run;
        in >> run.offset >> run.length >> run.before >> run.after;
        if (in.status() != QDataStream::Ok || !run.length || run.offset < end ||
            quint64(run.offset) + run.length > pixels || run.before == run.after) {
            qWarning() << "Invalid alpha run in layer mask edit for layer" << id;
            return nullptr;
        }
        end = quint64(run.offset) + run.length;
        runs.append(run);
    }
    if (layer->originalImage().size() != size) {
        qWarning() << "Layer mask edit size does not match layer" << id << "expected" << size
                   << "actual" << layer->originalImage().size();
        return nullptr;
    }
    auto* cmd = new LayerMaskEditCommand(layer, size, std::move(runs));
    cmd->setText(json["text"].toString(cmd->text()));
    return cmd;
}
