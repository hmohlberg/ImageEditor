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

#pragma once

#include <QUndoCommand>
#include <QVector>
#include <QPointF>
#include <QRectF>

#include "AbstractCommand.h"
#include "../util/CagePerspectiveWarp.h"

#include <optional>

class LayerItem;

class CageWarpCommand : public AbstractCommand
{

  public:

    CageWarpCommand( LayerItem* layer, const QVector<QPointF>& before,
                       const QVector<QPointF>& after, const QRectF& rect, const QPointF& newPos,
                       int rows, int columns, QUndoCommand* parent = nullptr );

    QString type() const override { return "CageWarp"; }
    AbstractCommand* clone() const override;
    
    void undo() override;
    void redo() override;
    
    LayerItem* layer() const override { return m_layer; }
    int id() const override { return 1002; }
    
    QJsonObject toJson() const override;
    static std::optional<CagePerspectiveWarp::RenderSettings> readRenderSettings(const QJsonObject& obj);
    static void writeRenderSettings(QJsonObject& obj, const CagePerspectiveWarp::RenderSettings& settings);
    static CageWarpCommand* fromJson( const QJsonObject& obj, const QList<LayerItem*>& layers, QUndoCommand* parent = nullptr );
    
    void pushNewWarpStep( const QPointF& pos, const QVector<QPointF>& points );
    void setNumberOfRowsAndColumns( int n ) {
      m_rows = n;
      m_columns = n;
    }
    void setNumberOfRowsAndColumns( int cols, int rows ) {
      m_columns = cols;
      m_rows    = rows;
    }
    
    void restoreEditState(const QPointF& pos, const QVector<QPointF>& points,
                          int columns, int rows, const QImage& physicalImage)
    {
        m_newPos = pos;
        m_after = points;
        setNumberOfRowsAndColumns(columns, rows);
        m_warpedImage = physicalImage;
        m_cachedWarpedImage = QImage();
    }

    QImage render(const QString& caller, bool useCurrentSettings = false);
    void resetRenderSettings();
    void setSkipApplyWarpOnRedo( bool skip ) { m_skipApplyWarpOnRedo = skip; }
    void updateNewPos( const QPointF& pos ) { m_newPos = pos; }
    void save_image() {
      m_warpedImage.save("/tmp/imageeditor_backuppic.png");
    }
    
  private:
  
    void printMessage( bool isUndo = false );
    void captureInitialState();
    void restoreOldSceneRect();

  private:

    int m_layerId = -1;
    
    int m_steps = 0;
    int m_rows = 0;
    int m_columns = 0;
    
    std::optional<CagePerspectiveWarp::RenderSettings> m_renderSettings;
    
    QRectF m_rect;
    QRectF m_oldSceneRect;
    QRectF m_newSceneRect;
    bool m_initializedState = false;
    
    QPointF m_oldPos;           // geometric pos at construction (pos() without offset)
    QPointF m_savedVisualPos;   // visual pos at construction (pos() + offset()), used in undo
    QPointF m_newPos;           // actual final pos after applyCageWarp absorbed offset
    
    LayerItem* m_layer;
    
    QVector<QPointF> m_before;  // Startposition der Cage-Punkte
    QVector<QPointF> m_after;   // Endposition der Cage-Punkte
    
    QTransform m_transform;     // transform operations before cage warp
    
    bool m_skipApplyWarpOnRedo = false;

    QImage m_originalImage;     // copy of the original image
    QImage m_savedAlphaMask;    // alpha mask at captureInitialState() time
    QImage m_warpedImage;       // warped image
    QImage m_cachedWarpedImage; // pre-computed result loaded from JSON; cleared after first redo()

};