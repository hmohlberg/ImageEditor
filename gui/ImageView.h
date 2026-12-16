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

#include <QSet>
#include <QGraphicsView>
#include <QGraphicsScene>
#include <QGraphicsPolygonItem>
#include <QGraphicsRectItem>
#include <QImage>
#include <QVector>
#include <QColor>
#include <QPainterPath>
#include <QTimer>
#include <QUndoStack>
#include "../undo/GuardedUndoStack.h"
#include <QPolygon>
#include <QHash>

#include "../layer/Layer.h"
#include "../layer/LayerItem.h"
#include "../layer/MaskLayerItem.h"
#include "../layer/EditablePolygonItem.h"
#include "../layer/TransformOverlay.h"
#include "../layer/PerspectiveOverlay.h"
#include "../undo/EditablePolygonCommand.h"
#include "../undo/MaskPaintCommand.h"
#include "../undo/CageWarpCommand.h"

// -------------------------------------    ------------------------------------- 
class LayerItem;
class MaskLayer;
class EditablePolygon;
class LassoCutCommand;

struct PixelChange {
    QPoint pos;
    QRgb before;
    QRgb after;
};

// -------------------------------------    ------------------------------------- 
class ImageView : public QGraphicsView
{
    Q_OBJECT
    
 public:

    enum MaskTool { None, MaskPaint, MaskErase };
    enum MaskCutTool { Ignore, Mask, OnlyMask, Copy, Inpainting };

    struct InpaintParams {
        bool useLama   = false;
        bool useRef    = false;
        int  refLabel  = 0;
        bool useFilter = false;
        int  bgValue   = 128;
        int  bgTol     = 30;
    };
    
    explicit ImageView( QWidget* parent = nullptr );
    ~ImageView() override { m_scene = nullptr; }

    void clearSelection();
    void clearLayers();
    void selectNextLayer();
    void createLassoLayer();
    void createPolygonLayer();
    void deletePolygon(const QString& name);
    void centerOnLayer( Layer* layer );
    void deleteLayer( Layer* layer );
    void enablePipette( bool enabled );
    void enableCageLayer( LayerItem* layer, bool enabled );
    void setCrosshairVisible( bool visible );
    void setLassoEnabled( bool enabled );
    void finishPolygonDrawing( LayerItem* layer );
    void setPolygonEnabled( bool enabled );
    void setColorTable( const QVector<QRgb>& lut );
    void setBrightness( int brightness );
    void setContrast( int contrast );
    void setImage( const QImage& img );
    
    LayerItem::OperationMode getPolygonOperationMode() const { return m_polygonOperationMode; }
    LayerItem::OperationMode getLayerOperationMode() const { return m_layerOperationMode; }
    
    LayerItem* getLayerItem( int id );
    LayerItem* getLayerItem( const QString& name );
    LayerItem* getSelectedItem( bool isActiveCageItem = false );
    LayerItem* currentLayer() const;
    LayerItem* baseLayer();
    
    void setLayerVisible( int layerVisibleOp );
    
    EditablePolygonCommand* getPolygonUndoCommand( const QString& name = "", bool isSelected = false );
    int getActiveCutLayerId() const;
    int getActivePolygonCmdStackIndex() const;
    QImage& getImage() { return m_image; };
    QGraphicsScene* getScene() const { return m_scene; }
    GuardedUndoStack* undoStack() const { return m_undoStack; }
    QVector<Layer*>& layers() { return m_layers; }
    QColor maskLabelColor( int label ) const {
      if ( !m_maskItem ) return Qt::transparent;
      return m_maskItem->labelColor(label);
    }
    int getNextFreePolygonIndex( void );
    int pushEditablePolygon( EditablePolygon* edtitablePolygon );
    int getMaskCutToolType( const QString& name );
    
    bool scaleScene( int direction );
    void updateLayerTransformModes();
    void setBrushRadius( int r ) { m_brushRadius = r; }
    void setMaskBrushRadius( int r ) { m_maskBrushRadius = r; }
    void setBrushColor( const QColor& c ) { m_brushColor = c; }
    void setBrushHardness( qreal h ) { m_brushHardness = qBound(0.0, h, 1.0); }
    void setPaintToolEnabled( bool enabled );
    void setBrushPreviewVisible( bool visible ) { m_showBrushPreview = visible; viewport()->update(); }
    void setMaskOpacity( qreal value ) { if ( m_maskItem ) m_maskItem->setOpacityFactor(value); }
    void setMaskOverlayVisible( bool visible ) { if ( m_maskItem ) m_maskItem->setVisible(visible); }
    void setMaskLabel( quint8 index ) { m_currentMaskLabel = index; }
    void setPolygonIndex( quint8 index, bool doUpdate = false );
    void setActiveCageLayer( LayerItem* item ) { m_selectedCageLayer = item; }
    void setActiveLayer( const QString& name, bool initialize = true );
    void setSelectedLayer( int caller, const QString& name );
    void setSelectedLayer( int caller, LayerItem* layer );
    void addLayerToSelection( LayerItem* layer );
    void removeLayerFromSelection( LayerItem* layer );
    void clearLayerSelection();
    bool isInLayerSelection( LayerItem* layer ) const { return m_selectedLayers.contains(layer); }
    const QList<LayerItem*>& selectedLayers() const { return m_selectedLayers; }
    void setLayerOperationMode( LayerItem::OperationMode mode );
    void setOnlySelectedPolygon( const QString& name );
    void setPolygonOperationMode( LayerItem::OperationMode mode );
    void setNumberOfCageControlPoints( int nControlPoints );
    void setDecreaseNumberOfCageControlPoints();
    void setIncreaseNumberOfCageControlPoints();
    void setCageWarpFixBoundary( bool isChecked );
    void setCageWarpRelaxationSteps( int nRelaxationSteps );
    void setCageWarpStiffness( double stiffness );
    void setCageWarpReset();
    void setPerspectiveWarpReset();
    void setOverlayVisibility( int overlayType, bool isVisible );
    void setCageVisible( LayerItem* layer, LayerItem::OperationMode mode, bool isVisible );
    void setOnlyCageVisible( int ident );
    void setMaskTool( MaskTool t );
    void setMaskCutTool( const QString&, MaskCutTool t );
    void createMaskLayer( const QSize& size );
    void saveMaskImage( const QString& filename );
    void loadMaskImage( const QString& filename );
    void applyInpainting();
    void applyInpaintingDirect();
    void setInpaintModel( int idx );
    void showInpaintOptions();
    void removeOperationsByIdUndoStack( int id = -1 );
    void removeOperationsByIndexUndoStack( const QString& name, int index = 0 );
    void rebuildUndoStack();
    void forcedUpdate();
    
    void undoPolygonOperation();
    void redoPolygonOperation();
    void undoCageWarpOperation();
    void redoCageWarpOperation();
    void updatePolygonLayer();
    
    void printself();

    void applyDisplayAdjustments();
    void refreshCageWarps(bool useCurrentSettings);
    void rotateLayer(LayerItem& layer, double angleDelta);
    void setSuppressIndexChangedAdjustments(bool v) { m_suppressIndexChangedAdjustments = v; }

 private:

 signals:

    void inpaintingCompleted();
    void cursorColorChanged( const QColor& color );
    void pickedColorChanged( const QColor& color );
    void cursorPositionChanged( int x, int y );
    void scaleChanged( double scale );
    void lassoLayerAdded();
    void layerAdded();
    void polygonLayerStateChanged(bool hasPolygon, bool hasLayer);
    void polygonNeedsUpdate(bool needsUpdate);
    void viewportChanged(QRectF visibleScene, QRectF fullScene);
    void maskLoaded(int numClasses);
    void maskToolDisplayChanged(bool showAsErase);

 protected:

    void scrollContentsBy( int dx, int dy ) override;
    void keyPressEvent( QKeyEvent* e ) override;
    void keyReleaseEvent( QKeyEvent* e ) override;
    void mousePressEvent( QMouseEvent* event ) override;
    void mouseMoveEvent( QMouseEvent* event ) override;
    void mouseReleaseEvent( QMouseEvent* event ) override;
    void mouseDoubleClickEvent( QMouseEvent* event ) override;
    void wheelEvent( QWheelEvent* event ) override;
    bool event( QEvent* event ) override;
    void drawForeground( QPainter* painter, const QRectF& rect ) override;
    void resizeEvent( QResizeEvent* event ) override;
    void leaveEvent( QEvent* event ) override;
    void enterEvent( QEnterEvent* event ) override;

 private:

    void clearLayerColorEffects();
    void initCageWarpForLayer( LayerItem* layerItem );
    LassoCutCommand* createNewLayer( const QPolygonF& polygon, const QString& name );
    QImage compositeVisible();
    QImage compositeVisibleRaw();
    bool executeInpainting( const InpaintParams& p, const QImage& src, QImage& holeMask );
    void setEnableTransformMode( LayerItem* layer );
    void disableTransformMode();
    void setEnablePerspectiveWarp( LayerItem* layer );
    void disablePerspectiveWarp();
    QVector<QRgb> displayLut() const;

    QList<Layer*> m_layers;
    QList<QPointer<EditablePolygon>> m_editablePolygons;
    QVector<MaskPaintCommand::PixelChange> m_currentMaskStroke;
    
    LayerItem* m_selectedLayer = nullptr;
    LayerItem* m_selectedCageLayer = nullptr;
    LayerItem* m_paintLayer = nullptr;
    LayerItem* m_pivotDragLayer       = nullptr;
    bool       m_pivotDragActive      = false;
    LayerItem* m_pivotTranslateLayer  = nullptr;
    bool       m_pivotTranslateActive = false;
    LayerItem* m_pivotHoveredLayer    = nullptr;
    QList<LayerItem*> m_selectedLayers;
    
    LayerItem::OperationMode m_layerOperationMode = LayerItem::OperationMode::Translate;
    LayerItem::OperationMode m_polygonOperationMode = LayerItem::OperationMode::MovePoint;
    
    EditablePolygon* m_activePolygon = nullptr;
    EditablePolygonItem* m_activePolygonItem = nullptr;
    
    MaskLayer* m_maskLayer = nullptr;
    MaskLayerItem* m_maskItem = nullptr;
    MaskTool m_maskTool = MaskTool::None;
    MaskCutTool m_maskCutTool = MaskCutTool::Ignore;
    QHash<QString, MaskCutTool> m_maskLabelTypeNames;
    
    TransformOverlay* m_transformOverlay = nullptr;
    PerspectiveOverlay* m_perspectiveOverlay = nullptr;

    QWidget* m_parent = nullptr;
    GuardedUndoStack* m_undoStack = nullptr;
    QGraphicsScene* m_scene = nullptr;
    QImage m_image;

    bool m_maskStrokeActive = false;
    bool m_crosshairVisible = true;
    bool m_mouseInCanvas = false;
    bool m_lassoEnabled = false;
    bool m_selecting = false;
    bool m_panning = false;
    bool m_pipette = false;
    bool m_needColormapUpdate = false;
    bool m_showBrushPreview = true;
    bool m_paintToolEnabled = false;
    bool m_painting = false;
    bool m_maskPainting = false;
    bool m_polygonEnabled = false;
    bool m_maskEraser = false;
    bool m_suppressIndexChangedAdjustments = false;
    bool m_navigatingPolygonStack = false;
    
    quint8 m_currentMaskLabel = 1;
    InpaintParams m_inpaintParams;
    quint8 m_polygonIndex = 1;
    qreal m_brushHardness = 1.0;
    QColor m_brushColor = Qt::white;
    QColor m_backgroundColor = Qt::white;
    QColor m_activePaintColor = Qt::white;
    int m_oldVisibleLayerItemNum = -1;
    int m_brushRadius = 5;
    int m_maskBrushRadius = 5;
    int m_lassoFeatherRadius = 0;
    int m_lastIndex = 0;
    bool m_pendingFullDisplayUpdate = false;
    QSet<int> m_pendingRotationDisplayLayers;
    QTimer* m_applyDATimer = nullptr;

    QPointF m_cursorPos;
    QPoint m_lastMousePos;
    QPoint m_lastMaskScenePos;
    QPolygon m_lassoPolygon; 
    QGraphicsPolygonItem* m_lassoPreview = nullptr;
    QGraphicsRectItem* m_lassoBoundingBox = nullptr;
    QPainterPath m_selectionPath;
    QVector<QPoint> m_currentStroke;
    QImage          m_preStrokeImage;    // backup of m_image before live preview, for correct undo
    QVector<QPoint> m_maskStrokePoints;
    QVector<QRgb> m_lut;
    int m_brightness = 0;
    int m_contrast   = 0;
    QVector<QPointF> m_cageBefore;

};
