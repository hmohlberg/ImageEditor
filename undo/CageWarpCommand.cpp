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

#include <cstdio>
#include <iostream>
#include <QBuffer>
#include "CageWarpCommand.h"

#include "../gui/MainWindow.h"
#include "../layer/CageMesh.h" 
#include "../layer/LayerItem.h"
#include "../core/Config.h"

namespace {
constexpr int warpCacheVersion = 5;
}

// ---------------------- Constructor ----------------------
CageWarpCommand::CageWarpCommand( LayerItem* layer,
           const QVector<QPointF>& before, const QVector<QPointF>& after, const QRectF& rect, const QPointF& newPos,
           int rows, int columns, QUndoCommand* parent )
    : AbstractCommand(parent),
      m_layer(layer),
      m_before(before),
      m_after(after),
      m_rect(rect),
      m_newPos(newPos),
      m_rows(rows),
      m_columns(columns)
{
  qCDebug(logEditor) << "CageWarpCommand::CageWarpCommand(): Processing...";
  {
    m_layerId = m_layer->id();
    captureInitialState();
    layer->setCageWarpCommand(this);
    setText(QString("Cage Warp Layer %1").arg(m_layerId));
    QByteArray warpLayerSvg = 
      "<svg viewBox='0 0 64 64'>"
      "<path d='M12 12 C25 18 39 18 52 12 M12 32 C25 38 39 38 52 32 M12 52 C25 58 39 58 52 52 "
      "M12 12 C18 25 18 39 12 52 M32 12 C38 25 38 39 32 52 M52 12 C58 25 58 39 52 52' "
      "fill='none' stroke='white' stroke-width='2.5' stroke-linecap='round'/>"
      "<circle cx='32' cy='32' r='3' fill='#007acc'/>"
      "</svg>";
    setIcon(AbstractCommand::getIconFromSvg(warpLayerSvg));
    printMessage();
  }
}

// ---------------------- Private methods ----------------------
void CageWarpCommand::captureInitialState()
{
    if ( !m_layer || m_initializedState ) return;
    m_oldPos = m_layer->pos();
    // The item offset counter-shifts the pixmap so that the visual position (pos+offset)
    // stays at the cage bbox origin even as normalization increments pos and decrements offset.
    // undo() must restore to visual position (pos+offset), not the geometric pos(), so
    // that the layer appears at the same place it was before the commit.
    m_savedVisualPos = m_layer->pos() + m_layer->offset();
    // m_oldSceneRect must also be in terms of the visual position so that restoreOldSceneRect()
    // computes a zero delta when the pixmap size is unchanged after undo.
    m_oldSceneRect = m_layer->sceneBoundingRect().translated(m_layer->offset());
    m_transform = m_layer->totalTransform();
    m_originalImage = m_layer->originalImage();
    m_savedAlphaMask = m_layer->alphaMask();
    m_initializedState = true;
}

void CageWarpCommand::restoreOldSceneRect()
{
    if ( !m_layer ) return;
    const QRectF currentSceneRect = m_layer->sceneBoundingRect();
    const QPointF delta = m_oldSceneRect.topLeft() - currentSceneRect.topLeft();
    const QPointF pos = m_layer->pos() + delta;
    m_layer->setPos(pos);
}

void CageWarpCommand::printMessage( bool isUndo )
{
  if ( auto *ms = IMainSystem::instance() ) {
    if ( isUndo ) {
     ms->showMessage(QString("Undo cage warp of layer %1").arg(m_layerId));
    } else {
     ms->showMessage(QString("Cage warp of layer %1").arg(m_layerId));
    }
  }
}

// ---------------------- Methods ----------------------
void CageWarpCommand::pushNewWarpStep( const QPointF& pos, const QVector<QPointF>& points )
{
  qCDebug(logEditor) << "CageWarpCommand::pushNewWarpStep(): pos =" << pos;
  {
    m_newPos = pos;
    // After each committed warp step, applyCageWarp clears offset to 0,
    // so at the start of the next step visual pos == geometric pos.
    m_savedVisualPos = pos;
    m_after = points;
    m_steps += 1;
  }
}

// ---------------------- Undo/Redo ----------------------
void CageWarpCommand::undo()
{
  qCDebug(logEditor) << "CageWarpCommand::undo(): m_beforepoints =" << m_before.size();
  {
    if ( !m_layer ) return;
    m_layer->setCagePoints(m_before);
    m_layer->setCageVisible(LayerItem::OperationMode::CageWarp,false,true);
    m_layer->setOriginalImage(m_originalImage,LayerItem::ImageType::Original);
    m_layer->setAlphaMask(m_savedAlphaMask);
    m_layer->setTotalTransform(m_transform);
    m_layer->resetPixmap();
    // Restore to the visual position (pos+offset at construction time).
    // Using m_oldPos (geometric pos) would be wrong when normalization had accumulated
    // a non-zero offset, leaving the layer shifted by Σdx after undo.
    m_layer->setPos(m_savedVisualPos);
    restoreOldSceneRect();
    printMessage(true);
  }
}

void CageWarpCommand::redo()
{
  qCDebug(logEditor) << "CageWarpCommand::redo(): step =" << m_steps << ", rows =" << m_rows << ", columns =" << m_columns << ", points =" << m_after.size() << ", rect =" << m_rect;
  {
    if ( m_silent || !m_layer ) return;
    captureInitialState();
    m_transform = m_layer->totalTransform();
    m_originalImage = m_layer->originalImage();
    m_savedAlphaMask = m_layer->alphaMask();
    m_layer->initCage(m_after,m_rect,m_rows,m_columns);
    m_layer->setCageVisible(LayerItem::OperationMode::CageWarp,true);
    const bool hasBakedImage = !m_warpedImage.isNull() || !m_cachedWarpedImage.isNull();
    if (!m_skipApplyWarpOnRedo && (m_before != m_after || hasBakedImage)) {
      m_layer->cageMesh().setNeedUpdate(true);
      render("CageWarpCommand");
    }
    // For identity cage: nothing changed — skip resetPixmap to preserve exact display.
    m_layer->setPos(m_newPos);
    m_newSceneRect = m_layer->sceneBoundingRect();
    printMessage();
  }
}

AbstractCommand* CageWarpCommand::clone() const
{
    auto* command = new CageWarpCommand(m_layer, m_before, m_after, m_rect, m_newPos, m_rows, m_columns);
    command->m_renderSettings = m_renderSettings;
    return command;
}

QImage CageWarpCommand::render(const QString& caller, bool useCurrentSettings)
{
    auto settings = useCurrentSettings ? std::nullopt : m_renderSettings;
    const QImage image = m_layer->commitCageWarp(caller, useCurrentSettings ? QImage() : m_cachedWarpedImage,
                                                &settings);
    if (!image.isNull()) {
        m_renderSettings = settings;
        m_warpedImage = image;
        m_cachedWarpedImage = QImage();
    }
    return image;
}

void CageWarpCommand::resetRenderSettings()
{
    m_renderSettings.reset();
    m_cachedWarpedImage = QImage();
}

// ---------------------- JSON ----------------------
std::optional<CagePerspectiveWarp::RenderSettings> CageWarpCommand::readRenderSettings(const QJsonObject& obj)
{
    using namespace CagePerspectiveWarp;
    const QString modelName = obj["quadModel"].toString();
    const auto interpolation = interpolationFromName(obj["quadInterpolation"].toString());
    if ((modelName == "homographicQuads" || modelName == "bilinearQuads" || modelName == "triangles") &&
        interpolation) {
        const auto model = modelName == "homographicQuads" ? QuadModel::HomographicQuads
                         : modelName == "triangles" ? QuadModel::Triangles : QuadModel::BilinearQuads;
        Backend backend = Backend::Cpu;
        if (obj["warpBackend"].toString() == "opengl") {
            backend = obj["gpuCageInterpolation"].toString() == "catmullRom"
                ? Backend::OpenGLCatmullRom : Backend::OpenGLBilinear;
        }
        return RenderSettings{model, *interpolation, backend};
    }
    return std::nullopt;
}

void CageWarpCommand::writeRenderSettings(QJsonObject& obj, const CagePerspectiveWarp::RenderSettings& settings)
{
    using namespace CagePerspectiveWarp;
    obj["quadModel"] = EditorStyle::quadModelName(settings.model);
    obj["quadInterpolation"] = interpolationName(settings.interpolation);
    obj["warpBackend"] = settings.backend == Backend::Cpu ? "cpu" : "opengl";
    obj.remove("interpolation"); // obsolete placeholder in older project files
    if (settings.backend == Backend::Cpu)
        obj.remove("gpuCageInterpolation");
    else
        obj["gpuCageInterpolation"] = settings.backend == Backend::OpenGLCatmullRom ? "catmullRom" : "bilinear";
}

QJsonObject CageWarpCommand::toJson() const
{
    QJsonObject obj = AbstractCommand::toJson();
    obj["layerId"] = m_layerId;
    obj["type"] = "CageWarp";
    obj["rows"] = m_rows;
    obj["columns"] = m_columns;
    if (m_renderSettings)
        writeRenderSettings(obj, *m_renderSettings);

    QJsonArray cageBeforeObj;
    for (const QPointF& p : m_before) {
        QJsonObject pointObj;
        pointObj["x"] = p.x();
        pointObj["y"] = p.y();
        cageBeforeObj.append(pointObj);
    }
    obj["cagepoints_before"] = cageBeforeObj;

    QJsonArray cageAfterObj;
    for (const QPointF& p : m_after) {
        QJsonObject pointObj;
        pointObj["x"] = p.x();
        pointObj["y"] = p.y();
        cageAfterObj.append(pointObj);
    }
    obj["cagepoints_after"] = cageAfterObj;

    QJsonObject rectObj;
    rectObj["x"] = m_rect.x();
    rectObj["y"] = m_rect.y();
    rectObj["width"] = m_rect.width();
    rectObj["height"] = m_rect.height();
    obj["rect"] = rectObj;

    QJsonObject topLeftObj;
    topLeftObj["x"] = m_newPos.x();
    topLeftObj["y"] = m_newPos.y();
    obj["topLeft_after"] = topLeftObj;

    // Cache the uncolored result together with the mapping version.
    if (EditorStyle::instance().saveCageWarpCache() && !m_warpedImage.isNull()) {
        QByteArray ba;
        QBuffer buf(&ba);
        buf.open(QIODevice::WriteOnly);
        m_warpedImage.save(&buf, "PNG");
        obj["warpedPhysicalImageVersion"] = warpCacheVersion;
        obj["warpedPhysicalImageData"] = QString::fromLatin1(ba.toBase64());
    }

    return obj;
}

CageWarpCommand* CageWarpCommand::fromJson( const QJsonObject& obj, const QList<LayerItem*>& layers, QUndoCommand* parent )
{
  qCDebug(logEditor) << "CageWarpCommand::fromJson(): Processing...";
  {
    const int layerId = obj["layerId"].toInt(-1);
    LayerItem* layer = nullptr;
    for ( LayerItem* l : layers ) {
        if ( l->id() == layerId ) {
            layer = l;
            break;
        }
    }

    if ( !layer ) {
        qWarning() << "CageWarpCommand::fromJson(): Layer" << layerId << "not found.";
        return nullptr;
    }

    const int rows = obj["rows"].toInt(-1);
    const int columns = obj["columns"].toInt(-1);
    if ( rows <= 0 || columns <= 0 ) {
      qWarning() << "CageWarpCommand::fromJson(): Invalid rows/columns.";
      return nullptr;
    }

    QVector<QPointF> before;
    const QJsonArray beforePts = obj["cagepoints_before"].toArray();
    before.reserve(beforePts.size());
    for ( const QJsonValue& v : beforePts ) {
        const QJsonObject po = v.toObject();
        before.emplace_back(po["x"].toDouble(), po["y"].toDouble());
    }

    QVector<QPointF> after;
    const QJsonArray afterPts = obj["cagepoints_after"].toArray();
    after.reserve(afterPts.size());
    for (const QJsonValue& v : afterPts) {
        const QJsonObject po = v.toObject();
        after.emplace_back(po["x"].toDouble(), po["y"].toDouble());
    }

    const QJsonObject r = obj["rect"].toObject();
    const QRectF rect(r["x"].toDouble(),
                      r["y"].toDouble(),
                      r["width"].toDouble(),
                      r["height"].toDouble());
    
    QPointF newPos = rect.topLeft();
    if ( obj.contains("topLeft_after") ) {                  
     const QJsonObject topLeftAfter = obj["topLeft_after"].toObject();
     newPos = QPointF(topLeftAfter["x"].toDouble(),topLeftAfter["y"].toDouble());
    }
    
    CageWarpCommand* cmd = nullptr;
    if ( before.size() != after.size() || before.isEmpty() ) {
        qWarning() << "CageWarpCommand::fromJson(): Invalid point arrays. Adjusting points to match After Cage.";
        QVector<QPointF> newBefore;
        before.reserve(after.size());
        qreal dx = rect.width() / ( columns - 1 );
        qreal dy = rect.height() / ( rows - 1 );
        for ( int y = 0; y < rows; ++y ) {
          for ( int x = 0; x < columns; ++x ) {
            newBefore.emplace_back( rect.left() + x * dx, rect.top()  + y * dy );
          }
        }
        cmd = new CageWarpCommand(layer, newBefore, after, rect, newPos, rows, columns, parent);
    } else {
        cmd = new CageWarpCommand(layer, before, after, rect, newPos, rows, columns, parent);
    }

    cmd->m_renderSettings = readRenderSettings(obj);

    // Legacy projects did not record the renderer configuration.
    const int cacheVersion = obj["warpedPhysicalImageVersion"].toInt();
    // Version 4 OpenGL caches always used linear pixel sampling.
    if (cmd->m_renderSettings && (cacheVersion == warpCacheVersion ||
        (cacheVersion == 4 && cmd->m_renderSettings->backend == CagePerspectiveWarp::Backend::Cpu))) {
        const QByteArray ba = QByteArray::fromBase64(
            obj["warpedPhysicalImageData"].toString().toLatin1());
        QImage cached;
        if (cached.loadFromData(ba, "PNG") && !cached.isNull())
            cmd->m_cachedWarpedImage = cached;
    }

    return cmd;
  }
}