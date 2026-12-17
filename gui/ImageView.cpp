/* 
* Copyright 2026 Forschungszentrum J?lich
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

#include "ImageView.h"
#include "MainWindow.h"
#include <QScopedValueRollback>
#include <QSignalBlocker>
#include <QApplication>

#include "../core/Config.h"
#include "../layer/LayerItem.h"
#include "../layer/MaskLayerItem.h"
#include "../layer/EditablePolygon.h"
#include "../layer/EditablePolygonItem.h"
#include "../layer/TransformOverlay.h"
#include "../layer/CageOverlayItem.h"
#include "../undo/EditablePolygonCommand.h"
#include "../undo/GuardedUndoStack.h"
#include "../undo/PaintCommand.h"
#include "../undo/CageWarpCommand.h"
#include "../undo/CageEditCommand.h"
#include "../undo/MaskStrokeCommand.h"
#include "../undo/PaintStrokeCommand.h"
#include "../undo/LayerMaskEditCommand.h"
#include "../undo/InvertLayerCommand.h"
#include "../undo/DeleteLayerCommand.h"
#include "../undo/LassoCutCommand.h"
#include "../undo/UpdatePolygonLayerCommand.h"
#include "../undo/MoveLayerCommand.h"
#include "../undo/TransformLayerCommand.h"

#include <algorithm>
#include "../util/GeometryUtils.h"
#include "../util/QUndoSortDialog.h"
#include "../util/QImageUtils.h"
#include "../util/MaskUtils.h"
#include "../util/Inpainting.h"
#include "../util/LaMaInpainting.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QProgressDialog>
#include <QStandardItemModel>
#include <QFormLayout>
#include <QGroupBox>
#include <QMessageBox>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QFileInfo>
#include <QJsonDocument>
#include <QGraphicsScene>
#include <QScrollBar>
#include <QWheelEvent>
#include <QNativeGestureEvent>
#include <QGestureEvent>
#include <QPinchGesture>
#include <QtConcurrent/QtConcurrentRun>
#include <QEventLoop>
#include <QFutureWatcher>

#include <iostream>
#include <limits>

/* ============================================================
 * Helper
 * ============================================================ */
// Give each transparent pixel adjacent to an opaque pixel the same RGB (alpha=0).
// Prevents SmoothTransformation bilinear fringe when the layer is scaled up.
static void alphaBleed( QImage& img )
{
    static const int dx[] = { 1, -1,  0, 0 };
    static const int dy[] = { 0,  0,  1,-1 };
    const int W = img.width(), H = img.height();
    QImage out = img;
    for ( int y = 0; y < H; ++y ) {
        const QRgb* src = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        QRgb*       dst = reinterpret_cast<QRgb*>(out.scanLine(y));
        for ( int x = 0; x < W; ++x ) {
            if ( qAlpha(src[x]) ) continue;
            for ( int d = 0; d < 4; ++d ) {
                int nx = x + dx[d], ny = y + dy[d];
                if ( nx < 0 || ny < 0 || nx >= W || ny >= H ) continue;
                const QRgb* nr = reinterpret_cast<const QRgb*>(img.constScanLine(ny));
                if ( qAlpha(nr[nx]) ) {
                    dst[x] = nr[nx] & 0x00FFFFFFu; // same RGB, alpha = 0
                    break;
                }
            }
        }
    }
    img = out;
}

static qreal pointToSegmentDist( const QPointF& p, const QPointF& a, const QPointF& b )
{
    const QPointF ab = b - a;
    const qreal t = std::clamp(
        QPointF::dotProduct(p - a, ab) / QPointF::dotProduct(ab, ab),
        0.0, 1.0
    );
    const QPointF proj = a + t * ab;
    return QLineF(p, proj).length();
}

static qreal distanceToPolygon( const QPointF& p, const QPolygonF& poly )
{
    qreal minDist = std::numeric_limits<qreal>::max();
    for ( int i = 0; i < poly.size(); ++i ) {
        QPointF a = poly[i];
        QPointF b = poly[(i + 1) % poly.size()];
        minDist = std::min(minDist, pointToSegmentDist(p, a, b));
    }
    return minDist;
}

/* ============================================================
 * Constructor
 * ============================================================ */
ImageView::ImageView( QWidget* parent ) : QGraphicsView(parent),
		m_parent(parent)
{   
  qCDebug(logEditor) << "ImageView::ImageView(): Processing...";
  {
    m_crosshairVisible = EditorStyle::instance().crosshair(); 
    
    m_selectedLayer = nullptr;
    m_selectedCageLayer = nullptr;
    
    m_scene = new QGraphicsScene(this);
    m_scene->setItemIndexMethod(QGraphicsScene::NoIndex); // Hack to prevent crash
    // setup 
    setMouseTracking(true);
    setRenderHint(QPainter::Antialiasing);
    setViewportUpdateMode(QGraphicsView::SmartViewportUpdate);
    setDragMode(QGraphicsView::NoDrag);
    grabGesture(Qt::PinchGesture);
    m_undoStack = new GuardedUndoStack(this);
    m_undoStack->setDialogParent(this);
    // Deferred applyDisplayAdjustments: fires once after all synchronous indexChanged
    // signals settle, so history jumps don't corrupt display via intermediate applyDA calls.
    m_applyDATimer = new QTimer(this);
    m_applyDATimer->setSingleShot(true);
    m_applyDATimer->setInterval(0);
    connect(m_applyDATimer, &QTimer::timeout, this, [this]() {
        // Apply LUT BEFORE re-enabling viewport updates so the first frame the
        // compositor paints is always LUT-corrected, never the raw backup image.
        if (m_scene && updatesEnabled() && !m_suppressIndexChangedAdjustments) {
            if (m_pendingFullDisplayUpdate) {
                applyDisplayAdjustments();
            } else if (!m_pendingRotationDisplayLayers.isEmpty()) {
                const QVector<QRgb> lut = displayLut();
                for (int id : m_pendingRotationDisplayLayers) {
                    if (auto* layer = getLayerItem(id))
                        layer->applyLutWithTransform(lut);
                }
            }
        }
        m_pendingFullDisplayUpdate = false;
        m_pendingRotationDisplayLayers.clear();
        viewport()->setUpdatesEnabled(true);
    });
    connect(m_undoStack, &QUndoStack::cleanChanged, this, [this](bool isClean){
      setWindowModified(!isClean);
      setWindowTitle(QString("Mein Editor[*]"));
    });
    // --- history control (only stable for step-by-step processing) ---
    connect(m_undoStack, &QUndoStack::indexChanged, this, [this](int currentIndex) {
      // *** have to go to all commands between last and current index ***
      qCDebug(logEditor) << "ImageView::ImageView(): lastIndex =" << m_lastIndex << ", currentIndex =" << currentIndex;
      bool perspectiveCommandWasUndone = false;
      if ( currentIndex < m_lastIndex ) {
        for ( int i = currentIndex; i < m_lastIndex && i < m_undoStack->count(); ++i ) {
          const QUndoCommand* undoneCommand = m_undoStack->command(i);
          if ( undoneCommand != nullptr && undoneCommand->text().startsWith("Perspective Warp") ) {
            perspectiveCommandWasUndone = true;
            break;
          }
        }
      }
      if ( perspectiveCommandWasUndone ) {
        disablePerspectiveWarp();
        if ( MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent) ) {
          mainWindow->setLayerOperationMode(LayerItem::OperationMode::Translate);
        }
        setLayerOperationMode(LayerItem::OperationMode::Translate);
      }
      const QUndoCommand* justFinishedCommand = ( currentIndex > 0 )
          ? m_undoStack->command(currentIndex - 1) : nullptr;
      if ( currentIndex == 0 ) {
        if ( auto *ms = IMainSystem::instance() ) {
          IMainSystem::instance()->showMessage(QString("Initial state"));
        }
      } else if ( currentIndex > 0 ) {
        if ( justFinishedCommand != nullptr ) {
          qCDebug(logEditor) << "Just finished command :" << justFinishedCommand->text() << ", currentIndex =" << currentIndex;
          if ( currentIndex > 1 ) {
            // qDebug() << " + lastIndex =" << m_lastIndex << " -> " << (currentIndex-1);
            int ks = m_lastIndex == 0 ? m_lastIndex : m_lastIndex-1;
            int ke = m_lastIndex == 0 ? currentIndex - 1 : currentIndex - 2;
            for ( int k = ks ; k <= ke ; k++ ) {
              const QUndoCommand* previousActiveCommand = m_undoStack->command(k);
              if ( previousActiveCommand != nullptr ) {
                if ( previousActiveCommand->text().startsWith("Scale") ) {
                  // qDebug() << " *** cleaning scale operation here ***";
                  if ( m_transformOverlay != nullptr ) {
                    m_transformOverlay->setVisible(false);
                    // cleanupCommand(previousActiveCommand);
                  }
                } else if ( previousActiveCommand->text().startsWith("Cage Warp") ) {
                   // CLAUDE says: This is very tricky here. This attempts, here, 
                   // to end the Cage Warp on the previous command on the Stack to 
                   // hide the cage. However, there is confusion on how to select 
                   // this previous layer if the new command is itself a Cage.
                   for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
                     auto* layer = dynamic_cast<LayerItem*>(item);
                     if( layer ) {
                       // make invisible if there is a cage but no warp (not active)
                       if( !layer->isCageWarp() && layer->hasActiveCage() ) {
                         layer->setCageVisible(5,false);
                       }
                     }
                   }
                   // LayerItem *layer = getSelectedItem(true);
                   // if ( layer != nullptr ) layer->setCageVisible(false);
                } else if ( previousActiveCommand->text().startsWith("Perspective Warp") ) {
                   if ( !justFinishedCommand->text().startsWith("Perspective") ) {
                     disablePerspectiveWarp();
                   }
                } else if ( previousActiveCommand->text().startsWith("Editable Polygon") ) {
                   EditablePolygonCommand *polyCommand = const_cast<EditablePolygonCommand*>(
                                            dynamic_cast<const EditablePolygonCommand*>(previousActiveCommand));
                   if ( polyCommand != nullptr ) {
                     polyCommand->setVisible(false);
                     if ( polyCommand->layer() != nullptr ) {
                       polyCommand->layer()->update();
                     }
                   }
                }
              }
            }
          }
          // >>>
          MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
          int layerId = -1;
          QRegularExpression re("(\\d+)");
          QRegularExpressionMatch match = re.match(justFinishedCommand->text());
          if ( match.hasMatch() && mainWindow != nullptr ) {
            if ( !justFinishedCommand->text().startsWith("Editable Polygon") ) {
              layerId = match.captured(1).toInt(); 
              setSelectedLayer(2,QString("Layer %1").arg(layerId));
            }
          }
          if ( justFinishedCommand->text().startsWith("Scale") ) {
            // qDebug() << " *** handle scale transform operation ***";
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Scale);
            if ( m_transformOverlay != nullptr ) {
              m_transformOverlay->setVisible(true);
            }
          } else if ( justFinishedCommand->text().startsWith("Delete Layer") ||
                      justFinishedCommand->text().startsWith("Duplicate Layer") ) {
            if ( mainWindow != nullptr ) {
              mainWindow->updateLayerList();
            }
          } else if ( justFinishedCommand->text().startsWith("Editable Polygon") ) {
            qCDebug(logEditor) << " *** handle editable polygon operation ***";
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::Polygon);
            EditablePolygonCommand *polyCommand = const_cast<EditablePolygonCommand*>(
                                            dynamic_cast<const EditablePolygonCommand*>(justFinishedCommand));
            if ( polyCommand != nullptr ) {
              polyCommand->setVisible(true);
              if ( polyCommand->layer() != nullptr ) {
                mainWindow->activePolygon(polyCommand->name());
                polyCommand->layer()->update();
              }
            }
          } else if ( justFinishedCommand->text().startsWith("Polygon") && justFinishedCommand->text().endsWith("Cut")) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
          } else if ( justFinishedCommand->text().startsWith("Move Layer") ) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Translate);
          } else if ( justFinishedCommand->text().startsWith("Rotate Layer") ) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Rotate);
          } else if ( justFinishedCommand->text().startsWith("Set Rotation Pivot") ) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Rotate);
          } else if ( justFinishedCommand->text().startsWith("Mirror Vertical") ) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Flip);
          } else if ( justFinishedCommand->text().startsWith("Mirror Horizontal") ) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Flop);
          } else if ( justFinishedCommand->text().startsWith("Perspective") ) {
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::Perspective);
            setLayerOperationMode(LayerItem::OperationMode::Perspective);
            setOverlayVisibility(2,true);
          } else if ( justFinishedCommand->text().startsWith("Cage") ) {
            // qDebug() << "Just finished Cage command: " << justFinishedCommand->text();
            mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
            mainWindow->setLayerOperationMode(LayerItem::OperationMode::CageWarp);
            setOnlyCageVisible(layerId);
          } 
          // Going-back in undo stack actions
          const QUndoCommand* previousCommand = m_undoStack->command(m_lastIndex-1);
          if ( previousCommand != nullptr ) {
           if ( previousCommand->text().startsWith("Delete Layer") ) {
            MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
            if ( mainWindow != nullptr ) {
              mainWindow->updateLayerList();
            }
           }
          }
        }
      }
      // Re-apply the current colormap after every undo/redo so that commands
      // which restore m_image from a plain backup always show the correct LUT.
      // Guard against being called during QUndoStack destruction (clear() fires
      // indexChanged with index 0 while the scene is already being torn down).
      // Also skip during bulk project loading (setUpdatesEnabled(false) is set then)
      // to avoid O(N × layers × pixels) LUT passes — loadProject() calls it once at the end.
      // Move and pivot commands only change position/pivot, never pixel data, so
      // the full LUT + interpolation pass is unnecessary and expensive on weak hardware.
      //
      // pixelContentUnchanged must reflect the STEP that was just taken, not the
      // command now sitting at the top of the applied stack.
      //   Redo path: justFinishedCommand == command just redone  (correct as-is)
      //   Undo path: justFinishedCommand == new stack-top (the prev command), but
      //              the step taken was an undo of command(currentIndex)
      {
        const bool isUndo = (currentIndex < m_lastIndex);
        const QUndoCommand* actionCmd = isUndo
            ? m_undoStack->command(currentIndex)   // command just undone
            : justFinishedCommand;                 // command just redone
        const bool singleStep = qAbs(currentIndex - m_lastIndex) <= 1;
        const bool pixelContentUnchanged = singleStep && actionCmd && (
            actionCmd->text().startsWith("Move Layer") ||
            actionCmd->text().startsWith("Set Rotation Pivot"));
        // Coalesce history changes before repainting. A jump across multiple
        // commands can also affect layers other than the one at the stack index.
        const bool maskEditAlreadyRefreshed = singleStep && dynamic_cast<const LayerMaskEditCommand*>(actionCmd);
        if (m_scene && !m_scene->items().isEmpty() && updatesEnabled()
            && !m_suppressIndexChangedAdjustments && !pixelContentUnchanged && !maskEditAlreadyRefreshed) {
            const auto* transform = singleStep ? dynamic_cast<const TransformLayerCommand*>(actionCmd) : nullptr;
            if (transform && transform->trafoType() == TransformLayerCommand::Rotate && transform->layer()) {
                if (!m_pendingFullDisplayUpdate)
                    m_pendingRotationDisplayLayers.insert(transform->layer()->id());
            } else {
                m_pendingFullDisplayUpdate = true;
                m_pendingRotationDisplayLayers.clear();
            }
            viewport()->setUpdatesEnabled(false);
            m_applyDATimer->start(0);
        }
      }
      m_lastIndex = currentIndex;
    });
   /**
    setDragMode(QGraphicsView::NoDrag);
    setMouseTracking(true);
    setScene(new QGraphicsScene(this));
    setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
   */
  }
}

// ------------------------ Self info -------------------------------------
void ImageView::printself() 
{
  qInfo() << " ImageView::printself():";
  qInfo() << "  + Pixmap items in scene:" << getScene()->items().count();
  qInfo() << "  + nEditablePolygons:" << m_editablePolygons.size();
  qInfo() << "  + undoStackSize:" << m_undoStack->count();
  auto items = getScene()->items();
  for ( QGraphicsItem* item : items ) {
    if ( auto pixmapItem = qgraphicsitem_cast<QGraphicsPixmapItem*>(item) ) {
        qInfo() << "   + Pixmap found: Size =" << pixmapItem->pixmap().size() << ", position =" << item->pos() << ", visible =" << item->isVisible();
    } else if ( auto polyItem = qgraphicsitem_cast<QGraphicsPolygonItem*>(item) ) {
        qInfo() << "   + Polygon found with " << polyItem->polygon().size() << "points, " << ", visible =" << item->isVisible();
    } else if ( auto lineItem = qgraphicsitem_cast<QGraphicsLineItem*>(item) ) {
        qInfo() << "   + Line found";
    } else if ( auto ellipseItem = qgraphicsitem_cast<QGraphicsEllipseItem*>(item) ) {
        QGraphicsEllipseItem* ellipse = qgraphicsitem_cast<QGraphicsEllipseItem*>(item);
        if ( ellipse ) {
          qInfo() << "   + Ellipse found: rect =" << ellipse->rect() << ", position =" << item->pos() << ", visible =" << item->isVisible();
        }
    } else if ( auto pathItem = qgraphicsitem_cast<QGraphicsPathItem*>(item) ) {
        qInfo() << "   + Path found";
    } else if ( auto rectItem = qgraphicsitem_cast<QGraphicsRectItem*>(item) ) {
        qInfo() << "   + Rect found";
    } else if ( auto textItem = qgraphicsitem_cast<QGraphicsTextItem*>(item) ) {
        qInfo() << "   + Text found";
    } else if ( item->type() == 65536 ) {
        QGraphicsObject* obj = item->toGraphicsObject();
        if ( obj ) {
          QString name = obj->objectName().isEmpty() ? "none" : obj->objectName();
          const char* className = typeid(*obj).name();
          qInfo() << "   + QGraphicsObject (65536):" << " name =" << name << ", class (mangled) = " << className
                       << ", position =" << obj->pos() << ", visible =" << item->isVisible();
        }
    } else {
        qInfo() << "   + Unknown item found: " << item->type();
    }
  }
}

// ------------------------ Update -------------------------------------
void ImageView::forcedUpdate()
{
  qCDebug(logEditor) << "ImageView::forcedUpdate(): Processing...";
  {
    if ( m_selectedLayer != nullptr ) {
     m_selectedLayer->setCageVisible(6,false);
    } else {
     qInfo() << " - no selected layer found";
    }
  }
}

// ------------------------ Setter -------------------------------------

void ImageView::setCrosshairVisible( bool visible )
{
  m_crosshairVisible = visible;
  viewport()->update();
}

void ImageView::setPaintToolEnabled( bool enabled )
{
    m_paintToolEnabled = enabled;
    if ( !enabled ) {
        m_painting = false;
        m_paintLayer = nullptr;
        m_currentStroke.clear();
    } else {
        for ( auto* item : m_scene->items() ) {
            auto* layer = dynamic_cast<LayerItem*>(item);
            if ( !layer || layer->getType() != LayerItem::MainImage ) continue;
            const QImage& img = layer->image();
            if ( img.isNull() || img.width() < 2 || img.height() < 2 ) break;
            int r = 0, g = 0, b = 0;
            const int iw = img.width() - 1, ih = img.height() - 1;
            for ( const QPoint& p : { QPoint{0,0}, QPoint{iw,0}, QPoint{0,ih}, QPoint{iw,ih} } )
                { QColor c( img.pixel(p) ); r += c.red(); g += c.green(); b += c.blue(); }
            m_backgroundColor = QColor( r/4, g/4, b/4 );
            m_brushColor = m_backgroundColor;
            emit pickedColorChanged( m_brushColor );
            break;
        }
    }
    viewport()->update();
}

void ImageView::setLassoEnabled( bool enabled ) 
{ 
  m_lassoEnabled = enabled; 
  if ( !enabled && m_lassoPreview ) {
    m_scene->removeItem(m_lassoPreview);
    delete m_lassoPreview;
    m_lassoPreview = nullptr;
    m_lassoPolygon.clear();  
  }
  viewport()->update(); 
}

void ImageView::setImage( const QImage& img )
{
  m_image = img.convertToFormat(QImage::Format_ARGB32);
  if ( !m_image.isNull() && m_image.width() >= 2 && m_image.height() >= 2 ) {
    int r = 0, g = 0, b = 0;
    const int w = m_image.width() - 1, h = m_image.height() - 1;
    for ( const QPoint& p : { QPoint{0,0}, QPoint{w,0}, QPoint{0,h}, QPoint{w,h} } ) {
      QColor c( m_image.pixel(p) );
      r += c.red(); g += c.green(); b += c.blue();
    }
    m_backgroundColor = QColor( r/4, g/4, b/4 );
  }
  QVector<QRgb> lut(256);
  for ( int i=0 ; i<256 ; i++ ) lut[i] = qRgb(i,i,i);
  setColorTable(lut);
}

// ------------------------ UndoStack -------------------------------------
void ImageView::rebuildUndoStack()
{
  if ( !m_undoStack || m_layers.size() == 0 ) return;
  qCDebug(logEditor) << "ImageView::rebuildUndoStack(): undoStack =" << m_undoStack->count();
  {
    // Preserve display settings: the setIndex(0)/setIndex(count) replay below fires
    // indexChanged many times and individual commands may read/write image data that
    // interacts with m_lut in edge cases. Saving and restoring here guarantees the
    // user-chosen colormap survives the sort-and-replay unconditionally.
    const QVector<QRgb> savedLut        = m_lut;
    const int           savedBrightness = m_brightness;
    const int           savedContrast   = m_contrast;

    QList<int> possible_ids;
    for ( int i=0 ; i<m_layers.size() ; i++ ) {
      possible_ids.append(m_layers[i]->id());
    }
    bool ok;
    auto settings = QUndoSortDialog::getUserOptions(possible_ids, &ok, this);
    if ( !ok ) return;
    
    // preparing
    struct CommandEntry {
      const QUndoCommand* cmd;
      int id;
      int originalIndex;
    };
    QList<QUndoCommand*> sortedCommands;
    QList<int> sortedLayerIdents;
    std::vector<CommandEntry> entries;
    for ( int i=0; i < m_undoStack->count(); ++i ) {
      const QUndoCommand* base = m_undoStack->command(i);
      auto* cmd = dynamic_cast<const AbstractCommand*>(base);
      if ( cmd != nullptr ) {
        const EditablePolygonCommand *editablePolygon = dynamic_cast<const EditablePolygonCommand*>(cmd);
        if ( editablePolygon != nullptr ) {
          int id = editablePolygon->childLayerId();
          entries.push_back({base, id, i});
        } else {
          if ( cmd->layer() ) {
            entries.push_back({base, cmd->layer()->id(), i});
          } else {
            qCDebug(logEditor) << " + found a none abstract command";
          }
        }
      } 
    }

    // sort method
    if ( settings.sortMode == QUndoSortDialog::SortMode::Ascending ) {
       // ascending sorting order
       std::stable_sort(entries.begin(), entries.end(), [](const CommandEntry& a, const CommandEntry& b) {
        if ( a.id != b.id ) {
         return a.id < b.id; // Kleinerer Wert kommt nach vorne
        }
        return false;
       });
    } else if ( settings.sortMode == QUndoSortDialog::SortMode::Descending ) {
       // descending sorting order
       std::stable_sort(entries.begin(), entries.end(), [](const CommandEntry& a, const CommandEntry& b) {
        if ( a.id != b.id ) {
         return a.id > b.id; // Kleinerer Wert kommt nach vorne
        }
        return false;
       });
    } else if ( settings.sortMode == QUndoSortDialog::SortMode::IndexAtEnd ) {
       // put a given index (=1) to the end
       int targetIdToEnd = settings.targetIndex;
       std::stable_sort(entries.begin(), entries.end(), [targetIdToEnd](const CommandEntry& a, const CommandEntry& b) {
         if (a.id == targetIdToEnd && b.id != targetIdToEnd) return false;
         if (a.id != targetIdToEnd && b.id == targetIdToEnd) return true;
         return a.id < b.id;
       });
    } else {
       return;
    }
    
    // finalize
    for ( const auto& entry : entries ) {
      sortedLayerIdents.append(entry.originalIndex);
    }
    for ( int i = 0; i < sortedLayerIdents.count(); ++i ) {
      const QUndoCommand* base = m_undoStack->command(sortedLayerIdents[i]);
      auto* cmd = dynamic_cast<const AbstractCommand*>(base);
      if ( cmd && cmd->layer() ) {
        sortedCommands.append(cmd->clone());
      }
    }
    // Remove orphaned polygon items before clearing the stack (clear() does not call undo).
    for ( QGraphicsItem* item : m_scene->items() ) {
      if ( dynamic_cast<EditablePolygonItem*>(item) )
        m_scene->removeItem(item);
    }
    m_undoStack->clear();
    for ( auto* base : sortedCommands ) {
      auto* cmd = dynamic_cast<AbstractCommand*>(base);
      if ( cmd ) {
        // cmd->setSilent(true);
        m_undoStack->push(cmd);
        // cmd->setSilent(false);
      }
    }
    
    // re-run the complete undo stack
    m_undoStack->setIndex(0);
    m_undoStack->setIndex(m_undoStack->count());

    // Restore display settings and apply them so the scene reflects the correct
    // colormap regardless of what the replay may have done.
    m_lut        = savedLut;
    m_brightness = savedBrightness;
    m_contrast   = savedContrast;
    applyDisplayAdjustments();

    MainWindow *mw = dynamic_cast<MainWindow*>(m_parent);
    if ( mw ) mw->updateLayerList();
  }
}

// ------------------------ --- -------------------------------------
// need a re-build of the undostack stack if only the commands of layer N are involved
// ------------------------ --- -------------------------------------

void ImageView::removeOperationsByIndexUndoStack(const QString& name, int index)
{
  qCDebug(logEditor) << "ImageView::removeOperationsByIndexUndoStack(): name =" << name << ", index =" << index;
  {
   if ( !m_undoStack ) {
    return;
   }
   if ( index < 0 || index > m_undoStack->count() ) {
    return;
   }
   std::vector<std::unique_ptr<AbstractCommand>> commandsToReplay;
   commandsToReplay.reserve(index);
   for ( int i = 0; i < index; ++i ) {
    const auto* cmd =
      dynamic_cast<const AbstractCommand*>(m_undoStack->command(i));
    if (!cmd) {
      qWarning() << "ImageView::removeOperationsByIdUndoStack(): Cannot rebuild undo stack: command is not AbstractCommand at index" << i;
      return;
    }
    auto* clone = cmd->clone();
    if ( !clone ) {
      qWarning() << "ImageView::removeOperationsByIdUndoStack(): Cannot rebuild undo stack: clone failed at index" << i;
      return;
    }
    commandsToReplay.emplace_back(clone);
   }
   // Roll document state back to the base state through QUndoStack.
   m_undoStack->setIndex(0);
   m_undoStack->clear();
   // Reconstruct document state and history up to index.
   // push() calls redo(); that is intended here because we start from index 0.
   for ( auto& command : commandsToReplay ) {
    m_undoStack->push(command.release());
   }
  }
}

// ------------------------ Revoke delete layer -------------------------------------

void ImageView::removeOperationsByIdUndoStack(int layerId)
{
    if (!m_undoStack || layerId <= 0)
        return;

    QList<QUndoCommand*> obsolete;
    QList<EditablePolygonCommand*> detachedPolygons;
    QList<AbstractCommand*> movesToDisable;
    for (int i = 0; i < m_undoStack->count(); ++i) {
        auto* command = const_cast<QUndoCommand*>(m_undoStack->command(i));
        if (auto* polygon = dynamic_cast<EditablePolygonCommand*>(command);
            polygon && polygon->childLayerId() == layerId && polygon->layer()->id() != layerId) {
            detachedPolygons.append(polygon);
            continue;
        }
        if (const auto* edit = dynamic_cast<const AbstractCommand*>(command)) {
            if (edit->concernsLayer(layerId))
                obsolete.append(command);
            continue;
        }

        QList<AbstractCommand*> related;
        for (int child = 0; child < command->childCount(); ++child) {
            auto* edit = dynamic_cast<AbstractCommand*>(const_cast<QUndoCommand*>(command->child(child)));
            if (edit && edit->concernsLayer(layerId))
                related.append(edit);
        }
        if (related.isEmpty())
            continue;
        if (related.size() == command->childCount()) {
            obsolete.append(command);
            continue;
        }
        // A grouped move can contain other layers. Disable only this layer's move.
        for (auto* edit : related) {
            if (!dynamic_cast<MoveLayerCommand*>(edit)) {
                IMainSystem::instance()->showMessage(tr("Cannot revert layer %1 because a grouped operation also affects another layer.").arg(layerId), 1);
                return;
            }
            movesToDisable.append(edit);
        }
    }

    const QVector<QRgb> savedLut = m_lut;
    const int savedBrightness = m_brightness;
    const int savedContrast = m_contrast;
    const QScopedValueRollback<bool> preventPolygonNavigation(m_navigatingPolygonStack, true);
    const QScopedValueRollback<bool> deferDisplayAdjustments(m_suppressIndexChangedAdjustments, true);
    {
        const QSignalBlocker blocker(m_undoStack);
        m_undoStack->setIndex(0);
    }
    m_lastIndex = 0;

    // Qt drops obsolete commands while redoing the stack and keeps the original
    // objects for surviving commands, including polygon edits and warp state.
    for (auto* command : obsolete)
        command->setObsolete(true);
    for (auto* move : movesToDisable)
        move->markDeleted(true);
    for (auto* polygon : detachedPolygons) {
        polygon->setChildLayerId(-1);
        polygon->model()->setLayer(false);
        for (const auto& model : std::as_const(m_editablePolygons)) {
            if (model && model->name() == polygon->name())
                model->setLayer(false);
        }
    }
    for (auto* layer : m_layers) {
        if (!layer || layer->id() != layerId)
            continue;
        layer->m_deleted = true;
        if (auto* item = dynamic_cast<LayerItem*>(layer->m_item)) {
            if (m_selectedLayer == item)
                m_selectedLayer = nullptr;
            if (m_selectedCageLayer == item)
                m_selectedCageLayer = nullptr;
            if (m_selectedLayers.removeOne(item))
                item->setMultiSelected(false);
            item->setCageWarpCommand(nullptr);
            item->setVisible(false);
            item->setInActive(true);
        }
        break;
    }

    // Selecting a history row can move the stack index. Restore all surviving
    // edits, including those after the row from which Revert was invoked.
    m_undoStack->resetClean();
    m_undoStack->setIndex(m_undoStack->count());

    for (auto* polygon : detachedPolygons) {
        polygon->setVisible(true);
        if (polygon->model()->index() == m_polygonIndex) {
            emit polygonLayerStateChanged(true, false);
            emit polygonNeedsUpdate(false);
        }
    }
    m_lut = savedLut;
    m_brightness = savedBrightness;
    m_contrast = savedContrast;
    applyDisplayAdjustments();
}

// ------------------------ Mask layer -------------------------------------
void ImageView::createMaskLayer( const QSize& size )
{
   qCDebug(logEditor) << "ImageView::createMaskLayer(): size =" << size;
   {
    // delete old mask
    if ( m_maskItem ) {
      QMessageBox::StandardButton reply;
      reply = QMessageBox::question(this, "Please confirm operation", 
                     "A label mask already exists. Are you sure you want to create a new one? The old data will be completely deleted?",
                     QMessageBox::Yes | QMessageBox::No);
      if ( reply == QMessageBox::Yes ) {
        scene()->removeItem(m_maskItem);
        delete m_maskItem;
        m_maskItem = nullptr;
      } else {
       return;
      }
    }
    delete m_maskLayer;
    m_maskLayer = nullptr;
    // --- Mask data ---
    m_maskLayer = new MaskLayer(size);
    // --- Mask overlay ---
    m_maskItem = new MaskLayerItem(m_maskLayer);
    m_maskItem->setZValue(1000);
    m_maskItem->setOpacityFactor(0.4);
    m_maskItem->setLabelColors(defaultMaskColors());
    scene()->addItem(m_maskItem);
   }
}

void ImageView::saveMaskImage( const QString& filename ) {
  qCDebug(logEditor) << "ImageView::saveMaskImage(): filename =" << filename;
  {
    if ( m_maskLayer != nullptr ) {
     // --- save index class file ---
     QImage indexedImage = m_maskLayer->image().convertToFormat(QImage::Format_Indexed8);
     QList<QRgb> colorTable;
     colorTable.reserve(256);
     QVector<QColor> maskColors = defaultMaskColors();
     for ( const QColor &c : maskColors ) {
      colorTable.append(c.rgb());
     }
     for ( int i=maskColors.size() ; i < 256 ; ++i ) {
      colorTable.append(qRgb(i, 255 - i, 0));
     }
     indexedImage.setColorTable(colorTable);
     indexedImage.save(filename,"PNG");
     // --- save index file ---
     QFileInfo info(filename);
     QString ext = info.suffix().toLower();
     if ( ext == "png" || ext == "mnc" ) {
       QString infoFileName = info.path() + "/" + info.completeBaseName() + ".json";
       QJsonObject mainObject;
       QHashIterator<QString, MaskCutTool> i(m_maskLabelTypeNames);
       while ( i.hasNext() ) {
        i.next();
        mainObject.insert(i.key(),static_cast<int>(i.value()));
       }
       QJsonDocument doc(mainObject);
       QFile file(infoFileName);
       if ( file.open(QIODevice::WriteOnly) ) {
        file.write(doc.toJson(QJsonDocument::Indented));
        file.close();
       }
     }
    }
  }
}

void ImageView::loadMaskImage( const QString& filename ) {
  qCDebug(logEditor)<< "ImageView::loadMaskImage(): maskfile =" << filename;
  {
    // --- load mask image ---
    QImage img(filename);
    if ( img.isNull() ) {
     qInfo() << "Error: Could not load image!";
     return;
    }
    QSize size = baseLayer()->image().size();
    if ( img.size() != size ) {
     qInfo() << "Error: Size mismatch could not load file!";
     return;
    }
    if ( m_maskLayer != nullptr ) {
      QMessageBox::StandardButton reply;
      reply = QMessageBox::question(this, "Please confirm operation", 
                     "A label mask already exists. Are you sure you want to load a new one? The old data will be lost?",
                     QMessageBox::Yes | QMessageBox::No);
      if ( reply == QMessageBox::No ) {
        return;
      }
    } else {
     m_maskLayer = new MaskLayer(size);
     m_maskItem = new MaskLayerItem(m_maskLayer);
     m_maskItem->setZValue(1000);
     m_maskItem->setOpacityFactor(0.4);
     scene()->addItem(m_maskItem);
    }
    if ( img.format() != QImage::Format_Indexed8 ) {
     m_maskLayer->setImage(img.convertToFormat(QImage::Format_Grayscale8));
    } else {
     QImage grayImg(img.size(),QImage::Format_Grayscale8);
     for ( int y = 0; y < img.height(); ++y ) {
      const uchar* srcLine = img.scanLine(y);
      uchar* dstLine = grayImg.scanLine(y);
      memcpy(dstLine, srcLine, img.width());
     }
     m_maskLayer->setImage(grayImg);
    }
    // --- load json file ---
    QFileInfo info(filename);
    QString infoFileName = info.path() + "/" + info.completeBaseName() + ".json";
    QFile file(infoFileName);
    if ( file.open(QIODevice::ReadOnly) ) {
      QByteArray data = file.readAll();
      file.close();
      QJsonDocument doc = QJsonDocument::fromJson(data);
      if ( !doc.isObject() ) {
        qWarning() << "Error: Invalid JSON format!";
        return;
      }
      QJsonObject mainObject = doc.object();
      m_maskLabelTypeNames.clear();
      for ( auto it = mainObject.begin(); it != mainObject.end(); ++it ) {
        QString key = it.key();
        MaskCutTool toolValue = static_cast<MaskCutTool>(it.value().toInt());
        m_maskLabelTypeNames.insert(key, toolValue);
    }
    }
    // --- update ---
    emit maskLoaded(m_maskLabelTypeNames.isEmpty() ? 10 : m_maskLabelTypeNames.size());
    viewport()->update();
  }
}

void ImageView::setMaskTool( MaskTool t ) {
 m_maskTool = t == m_maskTool ? MaskTool::None : t;
 if ( m_maskTool != MaskTool::None && m_maskLayer == nullptr ) {
    createMaskLayer(baseLayer()->image().size());
 }
 viewport()->update();
}

void ImageView::setMaskCutTool( const QString &maskLabelName, MaskCutTool t ) { 
 m_maskCutTool = t == m_maskCutTool ? MaskCutTool::Ignore : t;
 m_maskLabelTypeNames[maskLabelName] = t;
}

int ImageView::getMaskCutToolType( const QString& name )
{
  qCDebug(logEditor) << "ImageView::getMaskCutToolType(): name =" << name;
  {
    if ( m_maskLabelTypeNames.contains(name) ) {
      return m_maskLabelTypeNames[name];
    }
    m_maskLabelTypeNames[name] = MaskCutTool::Ignore;
    return 0;
  }
}

// ------------------------ Layer tools -------------------------------------
void ImageView::centerOnLayer( Layer* layer ) 
{
 if ( !layer || !layer->m_item ) return;
 centerOn(layer->m_item); // QGraphicsView::centerOn
}

LayerItem* ImageView::currentLayer() const 
{
  auto items = m_scene->items(Qt::DescendingOrder);
  for ( QGraphicsItem* item : items ) {
    if ( auto* layer = dynamic_cast<LayerItem*>(item) )
      return layer;
  }
  return nullptr;
}

void ImageView::deleteLayer( Layer* layer )
{
  qCDebug(logEditor) << "ImageView::deleteLayer(): Processing...";
  {
   if ( layer == nullptr || layer->m_item == nullptr ) return;
   LayerItem *imageLayer = dynamic_cast<LayerItem*>(layer->m_item);
   m_undoStack->push(new DeleteLayerCommand(imageLayer, imageLayer->pos(), layer->id(), m_undoStack));
  }
}

void ImageView::setSelectedLayer( int caller, LayerItem* layer  )
{
  clearLayerSelection();
  m_selectedLayer = layer;
}

void ImageView::setSelectedLayer( int caller, const QString &name )
{
  qCDebug(logEditor) << "ImageView::setSelectedLayer(" << caller << "): name =" << name;
  {
    // Guard: m_selectedLayer may be null (cleared by clearLayers) or stale after an
    // image reload — only call name() when the pointer is known to be in m_layers.
    const bool selectedIsKnown = m_selectedLayer &&
        std::any_of(m_layers.begin(), m_layers.end(),
                    [this](const Layer* l){ return l && l->m_item == m_selectedLayer; });
    if ( !selectedIsKnown || !m_selectedLayer->name().endsWith(name) ) {
      clearLayerColorEffects();
    }
    clearLayerSelection();
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow == nullptr ) return;
    mainWindow->setSelectedLayer(3,name);
    for ( auto* item : m_scene->items() ) {
      auto* layer = dynamic_cast<LayerItem*>(item);
      if ( layer && !layer->name().startsWith("Main") ) {
        bool isSelected = layer->name().endsWith(name) ? true : false;
        layer->setIsSelected(1,isSelected);
      }
    }
  }
}

void ImageView::addLayerToSelection( LayerItem* layer )
{
  if ( layer && !m_selectedLayers.contains(layer) ) {
    m_selectedLayers.append(layer);
    layer->setMultiSelected(true);
  }
}

void ImageView::removeLayerFromSelection( LayerItem* layer )
{
  m_selectedLayers.removeAll(layer);
  if ( layer ) layer->setMultiSelected(false);
}

void ImageView::clearLayerSelection()
{
  for ( LayerItem* l : m_selectedLayers )
    l->setMultiSelected(false);
  m_selectedLayers.clear();
}

void ImageView::setActiveLayer( const QString &name, bool initialize )
{
  qCDebug(logEditor) << "ImageView::setActiveLayer(): name =" << name << ", initialize =" << initialize;
  {
    for ( auto* item : m_scene->items() ) {
      auto* layer = dynamic_cast<LayerItem*>(item);
      if ( layer && !layer->name().startsWith("Main") ) {
        bool isSelected = name == layer->name() ? true : false;
        layer->setIsSelected(2,isSelected);
        if ( isSelected ) {
          MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
          if ( mainWindow != nullptr ) {
            mainWindow->setSelectedLayer(6,QString("Layer %1").arg(layer->id()),initialize);
            mainWindow->updateLayerOperationParameter("ImageView::setActiveLayer",layer->name(),LayerItem::OperationMode::Rotate,layer->getRotationAngle());
            if ( initialize ) {
              mainWindow->setLayerOperationMode(LayerItem::OperationMode::Translate);
            }
          }
        }
      }
    }
  }
}

// ------------------------ Colortable tools -------------------------------------
void ImageView::setColorTable( const QVector<QRgb> &lut )
{
    m_lut = lut;
    applyDisplayAdjustments();
}

void ImageView::setBrightness( int brightness )
{
    m_brightness = qBound(-100, brightness, 100);
    applyDisplayAdjustments();
}

void ImageView::setContrast( int contrast )
{
    m_contrast = qBound(-100, contrast, 100);
    applyDisplayAdjustments();
}

void ImageView::rotateLayer(LayerItem& layer, double angleDelta)
{
    const QScopedValueRollback<bool> allowHistoryRefresh(m_suppressIndexChangedAdjustments, false);
    viewport()->setUpdatesEnabled(false);
    if (qAbs(angleDelta) > 1e-6) {
        layer.resetDragStartPos();
        layer.setRotationAngle(angleDelta);
    }
    if (!m_applyDATimer->isActive())
        viewport()->setUpdatesEnabled(true);
}

QVector<QRgb> ImageView::displayLut() const
{
    // Build effective LUT: brightness/contrast adjustment applied first, then colormap.
    // If no colormap has been set yet use an identity (greyscale passthrough).
    QVector<QRgb> effectiveLut(256);
    const float factor = 1.0f + m_contrast / 100.0f;
    for ( int i = 0; i < 256; ++i ) {
        int adjusted = qBound(0, qRound((i - 128) * factor + 128 + m_brightness), 255);
        effectiveLut[i] = m_lut.isEmpty() ? qRgb(adjusted, adjusted, adjusted) : m_lut[adjusted];
    }
    return effectiveLut;
}

void ImageView::refreshCageWarps(bool useCurrentSettings)
{
    const int current = m_undoStack->index();
    int firstWarp = current;
    for (int i = 0; i < current; ++i) {
        const auto* command = dynamic_cast<const CageWarpCommand*>(m_undoStack->command(i));
        if (command && !command->isSilent() && !command->isDeleted() && command->layer() &&
            command->layer()->scene() == m_scene && command->layer()->cageApplied()) {
            firstWarp = qMin(firstWarp, i);
            if (useCurrentSettings)
                const_cast<CageWarpCommand*>(command)->resetRenderSettings();
        }
    }
    if (firstWarp == current)
        return;

    QHash<LayerItem*, bool> cageVisibility;
    for (auto* item : m_scene->items()) {
        if (auto* overlay = dynamic_cast<CageOverlayItem*>(item)) {
            if (auto* layer = dynamic_cast<LayerItem*>(overlay->parentItem()))
                cageVisibility.insert(layer, overlay->isVisible());
        }
    }

    // Reapply later commands so changes such as mask edits and transforms
    // are evaluated on the newly rendered warp.
    const QSignalBlocker blockHistorySignals(m_undoStack);
    const QScopedValueRollback<bool> preventPolygonNavigation(m_navigatingPolygonStack, true);
    m_undoStack->setIndex(firstWarp);
    m_undoStack->setIndex(current);
    for (auto it = cageVisibility.cbegin(); it != cageVisibility.cend(); ++it)
        it.key()->setCageVisible(LayerItem::OperationMode::CageWarp, it.value());

    applyDisplayAdjustments();
}

void ImageView::applyDisplayAdjustments()
{
    if (!m_scene)
        return;
    const QVector<QRgb> effectiveLut = displayLut();

    // Apply to all layers. applyLutWithTransform() handles the geometric transform
    // correctly so rotated/scaled layers keep their visual position.
    for ( QGraphicsItem* item : m_scene->items() ) {
        auto* li = dynamic_cast<LayerItem*>(item);
        if ( !li ) continue;
        const QImage& original = li->originalImage();
        if ( original.isNull() || original.format() != QImage::Format_Grayscale8 ) continue;
        li->applyLutWithTransform(effectiveLut);
    }

    // Resample background colour from the updated MainImage so the paint tool stays in sync.
    for ( QGraphicsItem* item : m_scene->items() ) {
        auto* li = dynamic_cast<LayerItem*>(item);
        if ( !li || li->getType() != LayerItem::MainImage ) continue;
        const QImage& img = li->image();
        if ( img.isNull() || img.width() < 2 || img.height() < 2 ) break;
        int r = 0, g = 0, b = 0;
        const int iw = img.width()-1, ih = img.height()-1;
        for ( const QPoint& p : { QPoint{0,0}, QPoint{iw,0}, QPoint{0,ih}, QPoint{iw,ih} } )
            { QColor c(img.pixel(p)); r += c.red(); g += c.green(); b += c.blue(); }
        m_backgroundColor = QColor(r/4, g/4, b/4);
        m_brushColor = m_backgroundColor;
        emit pickedColorChanged(m_backgroundColor);
        break;
    }
}

void ImageView::enablePipette( bool enabled ) {
    m_pipette = enabled;
    setCursor(enabled ? Qt::CrossCursor : Qt::ArrowCursor);
}

// ------------------------ ------------------------ ------------------------
// ------------------------     Key Event tools      ------------------------
// ------------------------ ------------------------ ------------------------

void ImageView::selectNextLayer()
{
    MainWindow* mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( !mainWindow ) return;

    int isSelected = -1;
    int i = 0;
    QVector<LayerItem*> layers;
    for ( auto* item : m_scene->items() ) {
        auto* layer = dynamic_cast<LayerItem*>(item);
        if ( layer && !layer->name().startsWith("Main") && layer->isVisible() ) {
            layers.push_back(layer);
            if ( layer->isSelected() ) isSelected = i;
            ++i;
        }
    }
    if ( layers.isEmpty() ) return;

    m_oldVisibleLayerItemNum = -1;
    const int index = (layers.size() > 1)
        ? (isSelected == -1 ? 0 : (isSelected + 1) % layers.size())
        : 0;

    LayerItem* selectedLayer = layers[index];
    selectedLayer->setIsSelected(3, true);
    setOnlyCageVisible(selectedLayer->id());

    QRegularExpression re("\\d+$");
    QRegularExpressionMatch match = re.match(selectedLayer->name());
    if ( match.hasMatch() ) {
        mainWindow->setSelectedLayer(4, QString("Layer %1").arg(match.captured(0).toInt()));
        IMainSystem::instance()->showMessage(
            QString("Selected layer %1 with geometry %2")
                .arg(selectedLayer->name(), GeometryUtils::getGeometryString(selectedLayer)));
    }
}

void ImageView::keyPressEvent( QKeyEvent* event )
{
  qCDebug(logEditor) << "ImageView::keyPressEvent(): key =" << event->key();
  {
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow != nullptr ) {
      MainWindow::MainOperationMode opMode = mainWindow->getOperationMode();
      // general
      if ( event->key() == Qt::Key_Tab ) {
         selectNextLayer();
         return;
      } else if ( event->key() == Qt::Key_Plus ) {
       scaleScene(+1);
      } else if ( event->key() == Qt::Key_Minus ) {
       scaleScene(-1);
      } 
      // operation specific
      if ( opMode == MainWindow::MainOperationMode::Polygon ) {
        if ( m_polygonEnabled && ( event->key() == Qt::Key_Return || event->key() == Qt::Key_Escape ) ) {
         setPolygonEnabled(false);
         return;
        } else if ( event->modifiers() & Qt::ControlModifier ) {
           LayerItem::OperationMode polygonTransformMode = LayerItem::OperationMode::None;
           if ( event->key() == Qt::Key_A ) {
              polygonTransformMode = LayerItem::OperationMode::AddPoint;
           } else if ( event->key() == Qt::Key_D ) {
              polygonTransformMode = LayerItem::OperationMode::DeletePoint;
           } else if ( event->key() == Qt::Key_M ) {
              polygonTransformMode = LayerItem::OperationMode::MovePoint;
           } else if ( event->key() == Qt::Key_R ) {
              polygonTransformMode = LayerItem::OperationMode::ReducePolygon;
           } else if ( event->key() == Qt::Key_S ) {
              polygonTransformMode = LayerItem::OperationMode::SmoothPolygon;
           } else if ( event->key() == Qt::Key_T ) {
              polygonTransformMode = LayerItem::OperationMode::TranslatePolygon;
           } else {
              QGraphicsView::keyPressEvent(event);
              return;
           }
           mainWindow->setPolygonOperationMode(polygonTransformMode);
           setPolygonOperationMode(polygonTransformMode);
        }
      } else if ( opMode == MainWindow::MainOperationMode::ImageLayer ) {
        if ( event->modifiers() & Qt::AltModifier ) {
           if ( event->key() == Qt::Key_V ) {
             setLayerVisible(1);
           } else if ( event->key() == Qt::Key_I ) {
             setLayerVisible(2);
           }
        } else if ( event->modifiers() & Qt::ControlModifier ) {
          if ( event->key() == Qt::Key_V ) {
             setLayerVisible(1);
          } else if ( event->key() == Qt::Key_I ) {
             setLayerVisible(2);
          } else {
            LayerItem::OperationMode transformMode = LayerItem::OperationMode::None;
            if ( event->key() == Qt::Key_T ) {
              transformMode = LayerItem::OperationMode::Translate;  
            } else if ( event->key() == Qt::Key_S ) {
              transformMode = LayerItem::OperationMode::Scale;
            } else if ( event->key() == Qt::Key_R ) {
              transformMode = LayerItem::OperationMode::Rotate;
            } else if ( event->key() == Qt::Key_M ) {
              transformMode = LayerItem::OperationMode::Flip;
            } else if ( event->key() == Qt::Key_W ) {
              transformMode = LayerItem::OperationMode::CageWarp; 
            } else if ( event->key() == Qt::Key_P ) {
              transformMode = LayerItem::OperationMode::Perspective; 
            } else if ( event->key() == Qt::Key_V ) {
              setLayerVisible(1);
            } else if ( event->key() == Qt::Key_I ) {
              setLayerVisible(2);
            } else {
              QGraphicsView::keyPressEvent(event);
              return;
            }
            mainWindow->setLayerOperationMode(transformMode);
            setLayerOperationMode(transformMode);
          }
        } else if ( m_layerOperationMode == LayerItem::OperationMode::Scale && m_transformOverlay != nullptr ) {
          if ( event->key() == Qt::Key_Q ) {
            disableTransformMode();
          } else if ( event->key() == Qt::Key_R ) {
            m_transformOverlay->reset();
          } 
        } else if ( m_layerOperationMode == LayerItem::OperationMode::CageWarp ) {
          if ( event->key() == Qt::Key_Q ) {
            qDebug() << "ImageView::keyPressEvent(): CageWarp quit...";
          } else if ( event->key() == Qt::Key_R ) {
            qDebug() << "ImageView::keyPressEvent(): CageWarp reset...";
          }
        } else if ( m_layerOperationMode == LayerItem::OperationMode::Perspective ) {
           if ( event->key() == Qt::Key_Q ) {
             qDebug() << "ImageView::keyPressEvent(): Perspective quit...";
           } else if ( event->key() == Qt::Key_R ) {
             qDebug() << "ImageView::keyPressEvent(): Perspective reset...";
           }
        }
      }
    }
    if ( (event->key() == Qt::Key_Control || event->key() == Qt::Key_Meta)
         && m_maskTool != MaskTool::None )
      emit maskToolDisplayChanged( m_maskTool != MaskTool::MaskErase );
    QGraphicsView::keyPressEvent(event);
  }
}

void ImageView::clearLayerColorEffects()
{
  if ( !m_scene ) return;
  for ( auto* item : m_scene->items() ) {
    auto* layer = dynamic_cast<LayerItem*>(item);
    if ( layer && layer->graphicsEffect() ) {
      layer->setOpacity(1.0);
      layer->setGraphicsEffect(nullptr);
    }
  }
}

void ImageView::keyReleaseEvent( QKeyEvent* event )
{
  if ( event->key() == Qt::Key_Alt || event->key() == Qt::Key_Control
       || event->key() == Qt::Key_Meta ) {
    clearLayerColorEffects();
    if ( (event->key() == Qt::Key_Control || event->key() == Qt::Key_Meta)
         && m_maskTool != MaskTool::None )
      emit maskToolDisplayChanged( m_maskTool == MaskTool::MaskErase );
  }
  QGraphicsView::keyReleaseEvent(event);
}

// ------------------------ ------------------------ ------------------------
// ------------------------     Mouse Event tools    ------------------------
// ------------------------ ------------------------ ------------------------

void ImageView::mousePressEvent( QMouseEvent* event )
{
  MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
  if ( mainWindow == nullptr ) return;  
  qCDebug(logEditor) << "ImageView::mousePressEvent(): operationMode =" << mainWindow->getOperationMode() << ", polygonEnabled =" << m_polygonEnabled;
  {
    if ( !scene() )
        return;

    if ( event->button() != Qt::LeftButton && event->button() != Qt::RightButton ) {
        QGraphicsView::mousePressEvent(event);
        return;
    }

    QPointF scenePos = mapToScene(event->pos());
    m_cursorPos = scenePos;

    // --- Shift-Pan: Bild verschieben ---
    if ( event->modifiers() & Qt::ShiftModifier ) {
        m_panning = true;
        m_lastMousePos = event->pos();
        setCursor(Qt::ClosedHandCursor);
        return; // kein weiteres Event behandeln
    }
    
    // --- Main window processing ---
    if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::ImageLayer && event->button() == Qt::LeftButton ) {
        const QList<QGraphicsItem*> itemsUnderCursor = scene()->items(scenePos);
        LayerItem* clickedLayer = itemsUnderCursor.isEmpty() ? nullptr : dynamic_cast<LayerItem*>(itemsUnderCursor.first());
        if ( clickedLayer && clickedLayer->getType() == LayerItem::MainImage ) {
          event->accept();
          return;
        }
    }

    // --- Pipette ---
    if ( m_pipette ) {
        qCDebug(logEditor) << "ImageView::mousePressEvent(): Pipette processing...";
        auto itemsUnderCursor = scene()->items(scenePos);
        for ( auto* item : itemsUnderCursor ) {
            auto* layer = dynamic_cast<LayerItem*>(item);
            if ( !layer ) continue;
            QPoint localPos = layer->mapFromScene(scenePos).toPoint();
            if ( !layer->image().rect().contains(localPos) ) continue;
            QColor color = layer->image().pixelColor(localPos);
            setBrushColor(color);
            emit pickedColorChanged(color);
            return;
        }
    }

    // --- Painting ---
    if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::Paint ) {
      qCDebug(logEditor) << "ImageView::mousePressEvent(): Paint processing...";
      if ( m_paintToolEnabled ) {
        auto itemsUnderCursor = scene()->items(scenePos);
        for ( auto* item : itemsUnderCursor ) {
            auto* layer = dynamic_cast<LayerItem*>(item);
            if ( !layer ) continue;
            if ( layer->getType() != LayerItem::MainImage ) continue;
            QPoint localPos = layer->mapFromScene(scenePos).toPoint();
            if ( !layer->image().rect().contains(localPos) ) continue;
            m_painting = true;
            m_paintLayer = layer;
            if ( event->button() == Qt::RightButton ) {
                const QImage& img = layer->image();
                if ( !img.isNull() && img.width() >= 2 && img.height() >= 2 ) {
                    int r = 0, g = 0, b = 0;
                    const int iw = img.width() - 1, ih = img.height() - 1;
                    for ( const QPoint& p : { QPoint{0,0}, QPoint{iw,0}, QPoint{0,ih}, QPoint{iw,ih} } )
                        { QColor c( img.pixel(p) ); r += c.red(); g += c.green(); b += c.blue(); }
                    m_activePaintColor = QColor( r/4, g/4, b/4 );
                } else {
                    m_activePaintColor = m_backgroundColor;
                }
            } else {
                m_activePaintColor = m_brushColor;
            }
            m_currentStroke.clear();
            m_currentStroke << localPos;
            m_preStrokeImage = layer->image().copy();  // snapshot before live preview for correct undo
            layer->paintStrokeSegment(localPos,localPos,m_activePaintColor,m_brushRadius,m_brushHardness);
            viewport()->update();
            break;
        }
      }
    }
    
    // --- Mask Painting ---
    if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::Mask
      || mainWindow->getOperationMode() == MainWindow::MainOperationMode::Inpainting ) {
      qCDebug(logEditor) << "ImageView::mousePressEvent(): Mask processing...";
      if ( m_maskTool != MaskTool::None && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) ) {
        m_maskPainting = true;
        m_maskStrokePoints.clear();
        QPoint sp = mapToScene(event->pos()).toPoint();
        m_maskStrokePoints << sp;
        m_lastMaskScenePos = sp;
        if ( m_maskLayer ) {
          const bool isRight = (event->button() == Qt::RightButton);
          const bool cmdHeld = event->modifiers() & Qt::ControlModifier;
          const bool effectiveErase = cmdHeld ? (m_maskTool != MaskTool::MaskErase)
                                              : (m_maskTool == MaskTool::MaskErase);
          const uchar newValue = isRight ? (effectiveErase ? m_currentMaskLabel : 0)
                                         : (effectiveErase ? 0 : m_currentMaskLabel);
          const bool altHeld = event->modifiers() & Qt::AltModifier;
          const int r = m_maskBrushRadius, rr = r*r;
          const int w = m_maskLayer->width(), h = m_maskLayer->height();
          for ( int dy = -r; dy <= r; ++dy )
            for ( int dx = -r; dx <= r; ++dx ) {
              if ( dx*dx + dy*dy > rr ) continue;
              int px = sp.x()+dx, py = sp.y()+dy;
              if ( px >= 0 && py >= 0 && px < w && py < h ) {
                const uchar existing = m_maskLayer->pixel(px, py);
                if ( newValue == 0 ? existing == m_currentMaskLabel
                                   : existing == 0 || altHeld )
                  m_maskLayer->setPixel(px, py, newValue);
              }
            }
          const QRect dirtyRect(QPoint(qMax(0, sp.x()-r), qMax(0, sp.y()-r)),
                                 QPoint(qMin(w-1, sp.x()+r), qMin(h-1, sp.y()+r)));
          m_maskItem->maskUpdated(dirtyRect);
          viewport()->update();
        }
        return;
      }
    }
    // --- Free selection event ---
    if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::FreeSelection ) {
      qCDebug(logEditor) << "ImageView::mousePressEvent(): FreeSelection processing...";
      if ( m_lassoEnabled ) {
        m_lassoPolygon.clear();
        m_lassoPolygon << scenePos.toPoint();
        if ( !m_lassoPreview ) {
            m_lassoPreview = scene()->addPolygon(QPolygonF(m_lassoPolygon));
            m_lassoPreview->setZValue(1000);
            m_lassoPreview->setPen(QPen(EditorStyle::instance().lassoColor(), EditorStyle::instance().lassoWidth()));
        } else {
            m_lassoPreview->setPolygon(QPolygonF(m_lassoPolygon));
        }
        QRectF br = QPolygonF(m_lassoPolygon).boundingRect();
        if ( !m_lassoBoundingBox ) {
            QPen pen(Qt::green);
            pen.setWidth(0); // kosmetisch, 1px auf Bildschirm
            pen.setStyle(Qt::SolidLine);
            m_lassoBoundingBox = m_scene->addRect(br, pen);
            m_lassoBoundingBox->setZValue(1000);
        } else {
            m_lassoBoundingBox->setRect(br);
        }
        return;
      }
    }
    
    // --- polygon events ---
    if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::Polygon ) {
      qCDebug(logEditor) << "ImageView::mousePressEvent(): Polygon processing...";
      // --- Add a new point to polygon ---
      if ( m_polygonEnabled && event->button() == Qt::LeftButton ) {
         if ( m_activePolygon != nullptr ) {
           m_activePolygon->addPoint(scenePos);
           if ( m_activePolygon->pointCount() == 1 ) {
             if ( MainWindow *mw = dynamic_cast<MainWindow*>(m_parent) )
               mw->setPolygonActionText(tr("End polygon drawing"));
           }
           return;
         }
      }
    }

    // Qt's internal itemsAtPosition (1×1 rect query + viewport transform) may
    // miss the pivot area even when our POINT query finds the layer, causing
    // clearSelection() to fire.  Intercept pivot clicks here and bypass that
    // broken dispatch path entirely.
    if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::ImageLayer
         && event->button() == Qt::LeftButton ) {
        const QList<QGraphicsItem*> pivotItems = scene()->items(scenePos);
        for ( QGraphicsItem* gi : pivotItems ) {
            LayerItem* layer = dynamic_cast<LayerItem*>(gi);
            if ( !layer || layer->getType() == LayerItem::MainImage ) break;
            if ( layer->isSelected() && layer->operationMode() == LayerItem::Rotate ) {
                const QPointF itemPos = layer->mapFromScene(scenePos);
                const bool nearPivot  = QLineF(itemPos, layer->pivot()).length() <= 12.0;
                if ( nearPivot ) {
                    if ( (event->modifiers() & Qt::AltModifier)
                         && layer->beginPivotDragIfHit(scenePos) ) {
                        m_pivotDragLayer  = layer;
                        m_pivotDragActive = true;
                    } else if ( !(event->modifiers() & Qt::AltModifier)
                                && layer->beginPivotTranslateIfHit(scenePos) ) {
                        m_pivotTranslateLayer  = layer;
                        m_pivotTranslateActive = true;
                        layer->setPivotHovered(false);
                    }
                    // Always accept when near pivot to prevent clearSelection().
                    // Qt's itemsAtPosition dispatch can miss the extended pivot area.
                    event->accept();
                    return;
                }
            }
            break;
        }
    }
    if ( event->button() == Qt::LeftButton ) {
        LayerItem* pressCageLayer = m_selectedCageLayer != nullptr ? m_selectedCageLayer : getSelectedItem(true);
        if ( pressCageLayer != nullptr )
            m_cageBefore = pressCageLayer->cageMesh().points();
    }

    QGraphicsView::mousePressEvent(event);

  }
}

void ImageView::mouseDoubleClickEvent( QMouseEvent* event )
{
  qCDebug(logEditor) << "ImageView::mouseDoubleClickEvent(): Processing...";
  {
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow != nullptr ) {
      if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::Polygon &&
           ( m_polygonOperationMode == LayerItem::OperationMode::Select || event->modifiers() & Qt::ControlModifier ) ) {
       // check whether a polygon has been double clicked
       QPointF scenePos = mapToScene(event->pos());
       EditablePolygonItem* clickedItem = nullptr;
       auto itemsUnderCursor = m_scene->items(scenePos);
       for ( auto* item : itemsUnderCursor ) {
         auto* editablePolygon = dynamic_cast<EditablePolygonItem*>(item);  //  EditablePolygonItem
         if ( editablePolygon != nullptr  && editablePolygon->polygon() != nullptr ) {
           if ( editablePolygon->hitTestPolygon(scenePos) > 0 ) {
            editablePolygon->polygon()->setSelected(!editablePolygon->polygon()->isSelected());
            if ( editablePolygon->polygon()->isSelected() ) {
              int index = mainWindow->activePolygon(editablePolygon->polygon()->name());
              if ( index >= 0 ) {
               QVector<QColor> colors = defaultMaskColors();
               editablePolygon->setColor(colors[(index+1)%colors.length()]);
              }
            } else {
              editablePolygon->setColor(QColor(128,128,128));
            }
            clickedItem = editablePolygon;
            break;
           }
         }
       }
       if ( clickedItem != nullptr ) {
         for ( auto* item : m_scene->items() ) {
           auto* editablePolygon = dynamic_cast<EditablePolygonItem*>(item);
           if ( editablePolygon && editablePolygon != clickedItem ) {
               editablePolygon->polygon()->setSelected(false);
               editablePolygon->setColor(QColor(128,128,128)); // best color for white or black background images ?
           }
         }
       }
      } else if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::ImageLayer &&
                    m_layerOperationMode == LayerItem::OperationMode::Scale ) {
          setEnableTransformMode(m_selectedLayer);
      } else if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::ImageLayer &&
                    m_layerOperationMode == LayerItem::OperationMode::Perspective ) {
          setEnablePerspectiveWarp(m_selectedLayer);
      } else if ( mainWindow->getOperationMode() == MainWindow::MainOperationMode::ImageLayer &&
                    m_layerOperationMode == LayerItem::OperationMode::CageWarp ) {
          m_selectedCageLayer = nullptr;
      }
    }
    QGraphicsView::mouseDoubleClickEvent(event);
  }
}

void ImageView::mouseMoveEvent( QMouseEvent* event )
{
#if 0
  // this statement prints too often during debugging and hides other statements.
  qCDebug(logEditor) << "ImageView::mouseMoveEvent(): m_painting =" << m_maskPainting << ", m_paintToolEnabled =" << m_paintToolEnabled;
#endif
  {
    if ( !scene() )
        return;
        
    QPointF scenePos = mapToScene(event->pos());
    m_cursorPos = scenePos;

    if ( m_crosshairVisible && m_mouseInCanvas )
        viewport()->update();

    emit cursorPositionChanged(int(scenePos.x()), int(scenePos.y()));
    emit scaleChanged(transform().m11());

    // --- Cursor-Farbe unter Maus (nur wenn keine Maustaste gedrückt ist) ---
    bool colorFound = false;
    if ( !(event->buttons() & Qt::LeftButton) && !(event->buttons() & Qt::RightButton) ) {
    auto itemsUnderCursor = scene()->items(scenePos);
    for ( auto* item : itemsUnderCursor ) {
        auto* layer = dynamic_cast<LayerItem*>(item);
        if ( !layer ) continue;
        QPoint layerPos = layer->mapFromScene(scenePos).toPoint();
        if ( layer->image().rect().contains(layerPos) ) {
            QColor c = layer->image().pixelColor(layerPos);
            emit cursorColorChanged(c);
            colorFound = true;
            break;
        }
    }
    if ( !colorFound )
        emit cursorColorChanged(Qt::transparent);
    } // end no-button guard

    // --- Shift-Pan: nur wenn Shift gedr?ckt & linke Maustaste ---
    // std::cout << "shift-pan: processing: shift=" << (event->modifiers() & Qt::ShiftModifier) << "..." << std::endl;
    if ( (event->modifiers() & Qt::ShiftModifier) && (event->buttons() & Qt::LeftButton) ) {
        QPoint delta = event->pos() - m_lastMousePos;
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        m_lastMousePos = event->pos();
        return;
    }

    // --- Pivot drag (handled here to avoid Qt's itemsAtPosition dispatch) ---
    if ( m_pivotDragActive && m_pivotDragLayer && (event->buttons() & Qt::LeftButton) ) {
        m_pivotDragLayer->updatePivotTo(scenePos);
        event->accept();
        return;
    }

    // --- Pivot translate (drag pivot without Alt to move layer) ---
    if ( m_pivotTranslateActive && m_pivotTranslateLayer && (event->buttons() & Qt::LeftButton) ) {
        m_pivotTranslateLayer->updatePivotTranslateTo(scenePos);
        event->accept();
        return;
    }

    // --- Painting ---
    if ( m_painting && m_paintToolEnabled && m_paintLayer ) {
        QPoint localPos = m_paintLayer->mapFromScene(scenePos).toPoint();
        if ( m_currentStroke.isEmpty() || m_currentStroke.last() != localPos ) {
            m_currentStroke << localPos;
            m_paintLayer->paintStrokeSegment(m_currentStroke[m_currentStroke.size()-2], localPos,
                                             m_activePaintColor, m_brushRadius, m_brushHardness);
            viewport()->update();
        }
        return;
    }
    
    // --- Mask Painting ---
    if ( m_maskPainting && (event->buttons() & Qt::LeftButton || event->buttons() & Qt::RightButton) ) {
     if ( m_maskLayer ) {
        const bool isRight  = event->buttons() & Qt::RightButton;
        const bool cmdHeld = event->modifiers() & Qt::ControlModifier;
        const bool effectiveErase = cmdHeld ? (m_maskTool != MaskTool::MaskErase)
                                            : (m_maskTool == MaskTool::MaskErase);
        const uchar newValue = isRight ? (effectiveErase ? m_currentMaskLabel : 0)
                                       : (effectiveErase ? 0 : m_currentMaskLabel);
        const bool altHeld = event->modifiers() & Qt::AltModifier;
        const int r = m_maskBrushRadius, rr = r*r;
        const int w = m_maskLayer->width(), h = m_maskLayer->height();
        const int x1 = int(scenePos.x()), y1 = int(scenePos.y());
        const int x0 = m_lastMaskScenePos.x(),  y0 = m_lastMaskScenePos.y();
        const int ddx = x1 - x0, ddy = y1 - y0;
        const int steps = std::max(1, std::max(std::abs(ddx), std::abs(ddy)));
        auto paintDisk = [&]( int cx, int cy ) {
          for ( int dy = -r; dy <= r; ++dy )
            for ( int dx = -r; dx <= r; ++dx ) {
              if ( dx*dx + dy*dy > rr ) continue;
              int px = cx+dx, py = cy+dy;
              if ( px >= 0 && py >= 0 && px < w && py < h ) {
                const uchar existing = m_maskLayer->pixel(px, py);
                if ( newValue == 0 ? existing == m_currentMaskLabel
                                   : existing == 0 || altHeld )
                  m_maskLayer->setPixel(px, py, newValue);
              }
            }
        };
        for ( int i = 0; i <= steps; ++i )
          paintDisk(x0 + ddx*i/steps, y0 + ddy*i/steps);
        m_lastMaskScenePos = { x1, y1 };
        const QRect dirtyRect(QPoint(qMax(0, qMin(x0,x1)-r), qMax(0, qMin(y0,y1)-r)),
                               QPoint(qMin(w-1, qMax(x0,x1)+r), qMin(h-1, qMax(y0,y1)+r)));
        m_maskItem->maskUpdated(dirtyRect);
        viewport()->update();
        return;
     }
    }

    // --- Lasso-Zeichnung ---
    if ( m_lassoEnabled && (event->buttons() & Qt::LeftButton) ) {
        m_lassoPolygon << scenePos.toPoint();
        if ( !m_lassoPreview ) {
            m_lassoPreview = scene()->addPolygon(QPolygonF(m_lassoPolygon));
        } else {
            m_lassoPreview->setPolygon(QPolygonF(m_lassoPolygon));
        }
        QRectF br = QPolygonF(m_lassoPolygon).boundingRect();
        if ( !m_lassoBoundingBox ) {
            QPen pen(Qt::green);
            pen.setWidth(0); // kosmetisch
            pen.setStyle(Qt::SolidLine);
            m_lassoBoundingBox = m_scene->addRect(br, pen);
            m_lassoBoundingBox->setZValue(1000);
        } else {
            m_lassoBoundingBox->setRect(br);
        }
        return;
    }

    // --- Freie Auswahl (Path) ---
    if ( m_selecting ) {
        m_selectionPath.lineTo(scenePos);
        viewport()->update();
        return;
    }
    
    // --- Letzte Mausposition merken ---
    m_lastMousePos = event->pos();

    // --- Pivot hover: turn pivot marker yellow when cursor is near it ---
    if ( !(event->buttons() & Qt::LeftButton) ) {
        LayerItem* rotLayer = nullptr;
        for ( QGraphicsItem* gi : scene()->items() ) {
            LayerItem* l = dynamic_cast<LayerItem*>(gi);
            if ( l && l->getType() != LayerItem::MainImage && l->isSelected()
                 && l->operationMode() == LayerItem::OperationMode::Rotate ) {
                rotLayer = l;
                break;
            }
        }
        if ( rotLayer ) {
            const QPointF ip = rotLayer->mapFromScene(scenePos);
            rotLayer->setPivotHovered(QLineF(ip, rotLayer->pivot()).length() <= 12.0);
        } else if ( m_pivotHoveredLayer ) {
            m_pivotHoveredLayer->setPivotHovered(false);
        }
        m_pivotHoveredLayer = rotLayer;
    }

    // >>>
    QGraphicsView::mouseMoveEvent(event);
    
  }
}

void ImageView::mouseReleaseEvent( QMouseEvent* event )
{
  qCDebug(logEditor) << "ImageView::mouseReleaseEvent(): panning =" << m_panning << ", selectedCageLayer =" << ( m_selectedCageLayer == nullptr ? "null" : "ok" );
  {
    if ( !scene() )
      return;
    if ( m_panning == false ) {
     // --- Cage warp beenden ---
     LayerItem *selectedCageLayer = m_selectedCageLayer != nullptr ? m_selectedCageLayer : getSelectedItem(true);
     if ( event->button() == Qt::LeftButton && selectedCageLayer != nullptr ) {
        QVector<QPointF> cageAfter = selectedCageLayer->cageMesh().points();
        QVector<QPointF> cageBefore = selectedCageLayer->cageMesh().originalPoints();    
        qCDebug(logEditor) << "ImageView::mouseReleaseEvent(): layer =" << selectedCageLayer->name() 
                               << ": cageAfter =" << cageAfter.size() << ", cageBefore =" << m_cageBefore.size();
        if ( cageAfter != m_cageBefore && selectedCageLayer->isEditing() ) {
         if ( selectedCageLayer->getCageWarpCommand() == nullptr ) {
           qCDebug(logEditor) << "ImageView::mouseReleaseEvent(): Creating new cage layer undo/redo instance...";
           int rows = selectedCageLayer->cageMesh().rows();
           int columns = selectedCageLayer->cageMesh().cols();
           auto* warpCmd = new CageWarpCommand(selectedCageLayer, cageBefore, cageAfter,
                                               selectedCageLayer->boundingRect(), selectedCageLayer->pos(),
                                               rows, columns);
           warpCmd->setSkipApplyWarpOnRedo(true);   // warp will be done below — skip redundant call in redo()
           m_suppressIndexChangedAdjustments = true;  // prevent applyDisplayAdjustments from corrupting m_image before applyCageWarp
           m_undoStack->push(warpCmd);
           m_suppressIndexChangedAdjustments = false;
           warpCmd->setSkipApplyWarpOnRedo(false);  // restore for future undo/redo cycles
         } else {
           selectedCageLayer->getCageWarpCommand()->pushNewWarpStep( selectedCageLayer->pos(), cageAfter );
           m_undoStack->resetClean();
         }
         if( selectedCageLayer ) {
           if (auto* command = selectedCageLayer->getCageWarpCommand()) {
             if (!command->render("ImageView::1", true).isNull())
                 command->updateNewPos(selectedCageLayer->pos());
           }
         }
         // Push cage-edit undo entry (per-layer stack, keeps cage session open)
         selectedCageLayer->cageEditStack()->push(new CageEditCommand(
             selectedCageLayer,
             selectedCageLayer->cageSnapshot(), selectedCageLayer->cageState(),
             tr("Move cage point")));
        }
        m_cageBefore.clear();
     }
     // --- Lasso beenden ---
     if ( m_lassoEnabled && event->button() == Qt::LeftButton ) {
        if ( m_lassoPolygon.size() > 2 ) {
            createLassoLayer();
        }
        // Polygon entfernen
        if ( m_lassoPreview ) {
            scene()->removeItem(m_lassoPreview);
            delete m_lassoPreview;
            m_lassoPreview = nullptr;
        }
        // Bounding Box entfernen
        if ( m_lassoBoundingBox ) {
            scene()->removeItem(m_lassoBoundingBox);
            delete m_lassoBoundingBox;
            m_lassoBoundingBox = nullptr;
        }
        m_lassoPolygon.clear();
        return;
     }
     // --- Painting beenden ---
     if ( m_painting && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) ) {
        if ( m_currentStroke.size() > 1 ) {
            // Restore the pre-live-preview state into m_paintLayer->image() within the dirty
            // rect so the command constructor captures a clean (pre-stroke) backup for undo.
            if ( !m_preStrokeImage.isNull() && m_paintLayer ) {
                QRect dirtyRect = QRect(m_currentStroke.first(), QSize(1,1));
                for ( const QPoint& p : m_currentStroke )
                    dirtyRect |= QRect(p, QSize(1,1));
                dirtyRect.adjust(-m_brushRadius-2, -m_brushRadius-2, m_brushRadius+2, m_brushRadius+2);
                dirtyRect &= m_paintLayer->image().rect();
                QPainter p(&m_paintLayer->image());
                p.drawImage(dirtyRect.topLeft(), m_preStrokeImage.copy(dirtyRect));
            }
            m_undoStack->push(new PaintStrokeCommand(m_paintLayer,m_currentStroke,m_activePaintColor,
                                    m_brushRadius,m_brushHardness));
        }
        m_preStrokeImage = QImage();
        m_paintLayer = nullptr;
        m_currentStroke.clear();
        m_painting = false;
     }
    }
    
    // --- Misc ---
    if ( event->button() == Qt::LeftButton ) {
        m_painting = false;
        // Shift-Pan beenden
        if ( m_panning ) {
            m_panning = false;
            setCursor(Qt::ArrowCursor);
        }
        // Freie Auswahl beenden
        if ( m_selecting ) {
            m_selecting = false;
            m_selectionPath.closeSubpath();
            viewport()->update();
        }
    }
    
    // --- Mask Painting beenden ---
    if ( m_maskPainting && (event->button() == Qt::LeftButton || event->button() == Qt::RightButton) ) {
        m_maskStrokeActive = false;
        m_maskPainting = false;
        
        // NEW:
        if ( !m_currentMaskStroke.isEmpty() ) {
          m_undoStack->push(
            new MaskPaintCommand(
                m_maskLayer,
                std::move(m_currentMaskStroke)
            )
          );
        }
       /* **** crash ****
        quint8 label = m_maskEraser ? 0 : m_currentMaskLabel;
        m_undoStack->push(
            new MaskStrokeCommand(
                m_maskLayer,
                m_maskStrokePoints,
                label,
                m_brushRadius
            )
        );
        */
        return;
    } 
    
    // --- Pivot drag release ---
    if ( m_pivotDragActive && m_pivotDragLayer && event->button() == Qt::LeftButton ) {
        m_pivotDragLayer->finishPivotDrag();
        m_pivotDragLayer  = nullptr;
        m_pivotDragActive = false;
        event->accept();
        return;
    }

    // --- Pivot translate release ---
    if ( m_pivotTranslateActive && m_pivotTranslateLayer && event->button() == Qt::LeftButton ) {
        m_pivotTranslateLayer->finishPivotTranslate();
        m_pivotTranslateLayer  = nullptr;
        m_pivotTranslateActive = false;
        event->accept();
        return;
    }

    QGraphicsView::mouseReleaseEvent(event);
  }
}

// IMPORTANT: Security-Check: Prevents extrem small zoom values (potential crash source!)
//    If newScale will be too small (e.g. < 0.001), the BSP-Tree crashed.
void ImageView::wheelEvent( QWheelEvent* event )
{
    const bool ctrlHeld = event->modifiers() & Qt::ControlModifier;

    // Distinguish touchpad smooth-scroll from physical mouse wheel.
    //
    // Primary signal: device()->type().  Reliable on macOS and X11.
    //
    // Secondary signal (Wayland guard): physical mouse wheels always produce
    // angleDelta in exact multiples of 120 (one notch = 15°, 8 units/°).
    // Touchpad smooth-scroll sends arbitrary small values.  On Wayland some
    // compositors merge all pointer devices under a single logical device and
    // may report type TouchPad for a physical mouse; the step-size check
    // overrides that mis-classification.
    const QPoint angle = event->angleDelta();
    const bool angleIsDiscreteStep = !angle.isNull() &&
        (angle.x() % 120 == 0) && (angle.y() % 120 == 0);
    const bool deviceIsTouchpad = event->device() &&
        event->device()->type() == QInputDevice::DeviceType::TouchPad;
    const bool isTouchpad = deviceIsTouchpad && !angleIsDiscreteStep;

    if ( isTouchpad && !ctrlHeld ) {
        // Touchpad two-finger swipe → pan
        const QPoint px = event->pixelDelta();
        if ( !px.isNull() ) {
            horizontalScrollBar()->setValue(horizontalScrollBar()->value() - px.x());
            verticalScrollBar()->setValue(verticalScrollBar()->value()     - px.y());
        } else {
            // Touchpad without pixelDelta (rare) → use angleDelta scaled down
            horizontalScrollBar()->setValue(
                horizontalScrollBar()->value() - angle.x() / 4);
            verticalScrollBar()->setValue(
                verticalScrollBar()->value()   - angle.y() / 4);
        }
        event->accept();
        return;
    }

    // Mouse wheel or Ctrl+touchpad → zoom.
    // Wayland fallback: some compositors omit wl_pointer.axis_discrete so Qt
    // leaves angleDelta at zero; use pixelDelta.y() direction in that case.
    int delta = angle.y();
    if ( delta == 0 )
        delta = event->pixelDelta().y();
    if ( delta != 0 && ImageView::scaleScene(delta > 0 ? +1 : -1) )
        event->accept();
    else
        event->ignore();
}

bool ImageView::event( QEvent* e )
{
    // macOS + Windows: pinch delivered as QNativeGestureEvent (incremental factor)
    if ( e->type() == QEvent::NativeGesture ) {
        auto* ge = static_cast<QNativeGestureEvent*>(e);
        if ( ge->gestureType() == Qt::ZoomNativeGesture ) {
            const qreal factor   = 1.0 + ge->value();
            const qreal newScale = transform().m11() * factor;
            if ( newScale >= 0.01 && newScale <= 100.0 ) {
                setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
                scale(factor, factor);
                updateLayerTransformModes();
                emit scaleChanged(transform().m11());
                emit viewportChanged(
                    mapToScene(viewport()->rect()).boundingRect(), sceneRect());
            }
            e->accept();
            return true;
        }
    }
    // Linux (X11/Wayland): pinch delivered as QPinchGesture via Qt gesture framework
    if ( e->type() == QEvent::Gesture ) {
        auto* ge = static_cast<QGestureEvent*>(e);
        if ( auto* pinch = static_cast<QPinchGesture*>(
                 ge->gesture(Qt::PinchGesture)) ) {
            const qreal factor   = pinch->scaleFactor();
            const qreal newScale = transform().m11() * factor;
            if ( newScale >= 0.01 && newScale <= 100.0 ) {
                setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
                scale(factor, factor);
                updateLayerTransformModes();
                emit scaleChanged(transform().m11());
                emit viewportChanged(
                    mapToScene(viewport()->rect()).boundingRect(), sceneRect());
            }
            ge->accept();
            return true;
        }
    }
    return QGraphicsView::event(e);
}

void ImageView::updateLayerTransformModes()
{
    if ( !scene() ) return;
    const auto zoomMode = transform().m11() < 1.0 ? Qt::SmoothTransformation : Qt::FastTransformation;
    const auto layerMode = EditorStyle::instance().transformationMode();
    for (auto* item : scene()->items()) {
        auto* pixmap = dynamic_cast<QGraphicsPixmapItem*>(item);
        if (!pixmap)
            continue;
        const auto* layer = dynamic_cast<const LayerItem*>(pixmap);
        pixmap->setTransformationMode(layer && layer->getType() != LayerItem::MainImage ? layerMode : zoomMode);
    }
}

bool ImageView::scaleScene( int direction )
{
  if ( scene() && !scene()->items().isEmpty() ) {
    constexpr qreal zoomFactor = 1.15;
    qreal factor = direction > 0 ? zoomFactor : 1.0 / zoomFactor;
    qreal currentScale = transform().m11();
    qreal newScale = currentScale * factor;
    if ( newScale < 0.01 || newScale > 100.0 ) {
      return false;
    }
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    scale(factor, factor);
    updateLayerTransformModes();
    emit scaleChanged(transform().m11());
    emit viewportChanged(mapToScene(viewport()->rect()).boundingRect(), sceneRect());
    return true;
  }
  return false;
}

void ImageView::scrollContentsBy( int dx, int dy )
{
    QGraphicsView::scrollContentsBy(dx, dy);
    emit viewportChanged(mapToScene(viewport()->rect()).boundingRect(), sceneRect());
}

void ImageView::resizeEvent( QResizeEvent* event )
{
    QGraphicsView::resizeEvent(event);
    emit viewportChanged(mapToScene(viewport()->rect()).boundingRect(), sceneRect());
}

void ImageView::leaveEvent( QEvent* event )
{
    m_mouseInCanvas = false;
    viewport()->update();
    QGraphicsView::leaveEvent(event);
}

void ImageView::enterEvent( QEnterEvent* event )
{
    m_mouseInCanvas = true;
    viewport()->update();
    QGraphicsView::enterEvent(event);
}

// --------------------------------- drawing ---------------------------------
void ImageView::drawForeground( QPainter* painter, const QRectF& )
{

    if ( !scene() )
        return;
        
    painter->save();

    // ----------------------------
    // LASSO
    // ----------------------------
    if ( m_selecting ) {
        QPen pen(Qt::white, 0, Qt::DashLine);
        painter->setPen(pen);
        painter->setBrush(Qt::NoBrush);
        painter->drawPath(m_selectionPath);
    }

    // ----------------------------
    // CROSSHAIR
    // ----------------------------
    if ( m_crosshairVisible && m_mouseInCanvas ) {
        QPen pen(Qt::red, 0);   // 0 = kosmetisch
        painter->setPen(pen);
        QRectF r = scene()->sceneRect();
        painter->drawLine(QPointF(m_cursorPos.x(), r.top()),
                          QPointF(m_cursorPos.x(), r.bottom()));
        painter->drawLine(QPointF(r.left(), m_cursorPos.y()),
                          QPointF(r.right(), m_cursorPos.y()));
    }

    // ----------------------------
    // BRUSH-VORSCHAU
    // ----------------------------
    if ( m_showBrushPreview && m_paintToolEnabled && m_mouseInCanvas ) {
        QPen outerPen(Qt::green, 0);
        outerPen.setCosmetic(true);
        painter->setPen(outerPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(m_cursorPos, m_brushRadius, m_brushRadius);
        // Hardness-Ring
        if ( m_brushHardness > 0.0 ) {
            qreal innerRadius = m_brushRadius * m_brushHardness;
            QPen innerPen(Qt::green, 0, Qt::DashLine);
            innerPen.setCosmetic(true);
            painter->setPen(innerPen);
            painter->drawEllipse(m_cursorPos, innerRadius, innerRadius);
        }
    }
    // Mask brush preview circle
    if ( m_maskTool != MaskTool::None && m_mouseInCanvas ) {
        QPen outerPen(Qt::white, 0);
        outerPen.setCosmetic(true);
        painter->setPen(outerPen);
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(m_cursorPos, m_maskBrushRadius, m_maskBrushRadius);
        QPen innerPen(Qt::black, 0, Qt::DashLine);
        innerPen.setCosmetic(true);
        painter->setPen(innerPen);
        painter->drawEllipse(m_cursorPos, m_maskBrushRadius + 1, m_maskBrushRadius + 1);
    }
    
    painter->restore();
    
}

// ---------------------------- Selectior -----------------------------
void ImageView::clearSelection()
{
    m_selectionPath = QPainterPath();
    viewport()->update();
}

// ---------------------------- Layer methods -----------------------------
void ImageView::setLayerVisible( int layerVisibleOp )
{
  qCDebug(logEditor) << "ImageView::setLayerVisible(): layerVisibleOp =" << layerVisibleOp << ", m_oldVisibleLayerItemNum =" << m_oldVisibleLayerItemNum;
  {
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow != nullptr ) {
     if ( layerVisibleOp == 1 ) { // make all layers visible
      m_oldVisibleLayerItemNum = -1;
      for ( int i=0 ; i<m_layers.size() ; i++ ) {
        if ( m_layers[i]->m_item ) {
         m_layers[i]->m_visible = true;
         m_layers[i]->m_item->setVisible(true);
        }
      }
      mainWindow->updateLayerList();
      IMainSystem::instance()->showMessage(QString("Made all %1 layers visible").arg(m_layers.size()));
     } else if ( layerVisibleOp == 2 ) { // hide selected layer
      for ( int i=0 ; i<m_layers.size() ; i++ ) {
        if ( m_layers[i]->m_item ) {
          if ( m_layers[i]->m_item->isSelected() ) {
            m_oldVisibleLayerItemNum = i;
            bool isVisible = m_layers[i]->m_visible;
            m_layers[i]->m_visible = !isVisible;
            m_layers[i]->m_item->setVisible(!isVisible);
            mainWindow->updateLayerList();
            IMainSystem::instance()->showMessage(QString("%1 layer %2").arg(isVisible?"Hide":"Show").arg(m_layers[i]->name()));
            return;
          } else if ( i == m_oldVisibleLayerItemNum ) {
            LayerItem *layerItem = dynamic_cast<LayerItem*>(m_layers[i]->m_item);
            if ( layerItem != nullptr ) {
             m_oldVisibleLayerItemNum = -1;
             m_layers[i]->m_visible = true;
             layerItem->setVisible(true);
             layerItem->setIsSelected(9,true);
             mainWindow->updateLayerList();
             layerItem->setCageVisible(9,true);
             IMainSystem::instance()->showMessage(QString("Made layer %1 visible again").arg(i));
            }
          }
        }
      }
     }
     IMainSystem::instance()->showMessage("No layer selected");
    }
  }
}

LayerItem* ImageView::getLayerItem( const QString& name )
{
  qCDebug(logEditor) << "ImageView::getLayerItem(): name =" << name;
  {
    for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
      auto* layer = dynamic_cast<LayerItem*>(item);
      if ( layer && layer->name().endsWith(name,Qt::CaseInsensitive) ) return layer;
    }
    return nullptr;
  }
}

LayerItem* ImageView::getLayerItem( int id )
{
  for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
     auto* layer = dynamic_cast<LayerItem*>(item);
     if ( layer && layer->id() == id ) return layer;
  }
  return nullptr;
}

LayerItem* ImageView::getSelectedItem( bool isActiveCageItem )
{
  qCDebug(logEditor) << "ImageView::getSelectedItem(): isActiveCageItem =" << isActiveCageItem;
  {
    if ( isActiveCageItem ) {
     for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
       auto* layer = dynamic_cast<LayerItem*>(item);
       if ( layer && layer->getType() != LayerItem::MainImage ) {
         if ( layer->hasActiveCage() && layer->isCageWarp() && layer->cageEnabled() ) {
           return layer;
         }
       }
     }
    } else {
     for ( auto* item : m_scene->items() ) {
        auto* layer = dynamic_cast<LayerItem*>(item);
        if ( layer && layer->isSelected() ) {
          return layer;
        }
     }
    }
    return nullptr;
  }
}

void ImageView::setPolygonOperationMode( LayerItem::OperationMode mode )
{
  qCDebug(logEditor) << "ImageView::setPolygonOperationMode(): mode =" << mode << ", m_polygonEnabled =" << m_polygonEnabled;
  {
    m_polygonOperationMode = mode; 
    QString todoText;
    switch ( mode ) {
     case LayerItem::OperationMode::MovePoint:
      todoText = "Select polygon point and move point";
      break;
     case LayerItem::OperationMode::AddPoint:
      todoText = "Double click near a polygon line to add a new polygon point";
      break;
     case LayerItem::OperationMode::DeletePoint:
      todoText = "Double click on polygon point to delete this point";
      break;
     case LayerItem::OperationMode::TranslatePolygon:
      todoText = "Click inside the polygon and move it by holding down the left mouse button";
      break;
     case LayerItem::OperationMode::SmoothPolygon:
      todoText = "Double click inside the polygon to enable Laplace smoothing";
      break;
     case LayerItem::OperationMode::ReducePolygon:
      todoText = "Double click inside the polygon to reduce number of polygon points";
      break;
     case LayerItem::OperationMode::DeletePolygon:
      todoText = "Double click inside the polygon to delete it";
      break;
     case LayerItem::OperationMode::Info:
      todoText = "Double-click the polygon to display its measurements.";
      break;
     default:
      todoText = "";
      break;
    }
    IMainSystem::instance()->showMessage(QString(todoText));
  }
}

void ImageView::initCageWarpForLayer( LayerItem *layerItem )
{
  qCDebug(logEditor) << "ImageView::initCageWarpForLayer(): layerItem =" << (layerItem?"ok":"null");
  {
    if ( !layerItem || layerItem->cageMesh().needUpdate() == false ) return;
    if ( layerItem->cageMesh().isInitialized() ) return;
    // --- initialize ---
    m_selectedLayer = layerItem;
    {
      const int cfgCols = EditorStyle::instance().cageGridCols();
      const int cols = qMax(3, cfgCols);
      int rows = cols;
      if (EditorStyle::instance().squareCageQuads()) {
        const QRectF br = layerItem->boundingRect();
        if (br.width() > 0 && cols > 1)
          rows = qMax(3, qRound(br.height() * (cols - 1) / br.width()) + 1);
      }
      layerItem->enableCage(cols, rows);
    }
    // --- setup ---
    if ( layerItem->hasActiveCage() ) {
      m_selectedCageLayer = layerItem;
      m_selectedCageLayer->setCageEditing( true );
      m_selectedCageLayer->setCageVisible(9,true);
      // this one actually makes the control points visible.
      m_selectedCageLayer->setCageVisible( LayerItem::OperationMode::CageWarp, true );
      m_cageBefore = layerItem->cageMesh().points();
      viewport()->update();
    } else {
      m_selectedCageLayer = nullptr;
      m_cageBefore.clear();
    }
    // --- create undo stack entry ---
    if ( m_selectedCageLayer != nullptr ) {
     qCDebug(logEditor) << "ImageView::initCageWarpForLayer(): Processing CageWarpCommand...";
     QVector<QPointF> cageAfter = m_selectedCageLayer->cageMesh().points();
     QVector<QPointF> cageBefore = m_selectedCageLayer->cageMesh().originalPoints();       
     if ( m_selectedCageLayer->getCageWarpCommand() == nullptr ) {
       int rows = m_selectedCageLayer->cageMesh().rows();
       int columns = m_selectedCageLayer->cageMesh().cols();
       m_undoStack->push( new CageWarpCommand(m_selectedCageLayer,
              cageBefore, cageAfter, m_selectedCageLayer->boundingRect(), m_selectedCageLayer->pos(), rows, columns ) );
     } else {
       m_selectedCageLayer->getCageWarpCommand()->pushNewWarpStep( m_selectedCageLayer->pos(), cageAfter );
       m_undoStack->resetClean();
     }
     if ( m_selectedCageLayer ) {
        // Skip the initial warp when no control point has been moved yet.
        // For an identity grid (points == originalPoints) the warp result equals
        // the input image — the full resample would be a no-op but costs O(w*h).
        const bool cageIsIdentity =
            m_selectedCageLayer->cageMesh().points() ==
            m_selectedCageLayer->cageMesh().originalPoints();
        if ( !cageIsIdentity ) {
          if (auto* command = m_selectedCageLayer->getCageWarpCommand()) {
            if (!command->render("ImageView::2", true).isNull())
                command->updateNewPos(m_selectedCageLayer->pos());
          }
        }
     }
     m_cageBefore.clear();
    } else {
     qCritical() << "ImageView::initCageWarpForLayer(): No selectedCageLayer";
    }
  }
}

void ImageView::setLayerOperationMode( LayerItem::OperationMode mode )
{
  qCDebug(logEditor) << "ImageView::setLayerOperationMode(): mode =" << mode << ", m_polygonEnabled =" << m_polygonEnabled;
  {
    const bool modeChanged = ( m_layerOperationMode != mode );
    // --- handle old mode ---
    if ( modeChanged ) {
      clearLayerColorEffects();
      if ( m_layerOperationMode == LayerItem::OperationMode::Scale ) {
        disableTransformMode();
      } else if ( m_layerOperationMode == LayerItem::OperationMode::Perspective ) {
        disablePerspectiveWarp();
      } else if ( m_layerOperationMode == LayerItem::OperationMode::CageWarp ) {
        m_selectedCageLayer = nullptr;
      }
    }
    // --- handle new mode ---
    m_layerOperationMode = mode; 
    if ( m_polygonEnabled ) {
      setPolygonEnabled(false);
    }
    
    // update message info
    if ( m_layerOperationMode == LayerItem::OperationMode::Translate ) {
     IMainSystem::instance()->showMessage("Enabled translate. Press and move left mouse button on active layer to translate layer");
    } else if ( m_layerOperationMode == LayerItem::OperationMode::Perspective ) {
     IMainSystem::instance()->showMessage("Enabled perspective warp. Double click on active layer to activate control grid");
    } else if ( m_layerOperationMode == LayerItem::OperationMode::Scale ) {
     IMainSystem::instance()->showMessage("Enabled scale. Double click on active layer to activate control grid");
    } else if ( m_layerOperationMode == LayerItem::OperationMode::Flip || m_layerOperationMode == LayerItem::OperationMode::Flop ) {
     IMainSystem::instance()->showMessage("Enabled mirror. Double click on active layer to mirror layer");
    } else if ( m_layerOperationMode == LayerItem::OperationMode::Rotate ) {
     IMainSystem::instance()->showMessage("Enabled rotation. Press and move left mouse button on active layer to rotate layer");
    } else if ( m_layerOperationMode == LayerItem::OperationMode::CageWarp ) {
     IMainSystem::instance()->showMessage("Enabled cage warp. Select and move a control grid point to warp layer");
    }
    
    // handle layer
    LayerItem *layer = getSelectedItem();
    if ( layer != nullptr ) {
      if ( m_layerOperationMode == LayerItem::OperationMode::CageWarp ) {
         if ( modeChanged ) {
           initCageWarpForLayer(layer);
         }
      } else if ( m_layerOperationMode == LayerItem::OperationMode::Scale ) {
         if ( modeChanged || !m_transformOverlay ) {
           setEnableTransformMode(layer);
         }
      } else if ( m_layerOperationMode == LayerItem::OperationMode::Perspective ) {
         if ( modeChanged || !m_perspectiveOverlay ) {
           setEnablePerspectiveWarp(layer);
         }
      } 
      layer->setOperationMode(mode);
    } else {
     layer = baseLayer();
     if ( layer != nullptr ) {
       layer->setOperationMode(mode);
     }
    }
  }
}

LayerItem* ImageView::baseLayer()
{
    for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
      auto* layer = dynamic_cast<LayerItem*>(item);
      if ( layer && layer->getType() == LayerItem::MainImage ) {
        return layer;
      }  
    }
    return nullptr;
}

void ImageView::clearLayers()
{
    // Null all raw LayerItem pointers before freeing the objects so that any
    // slot or signal triggered during or after deletion (e.g. indexChanged →
    // setSelectedLayer) cannot dereference a freed pointer.
    m_selectedLayer       = nullptr;
    m_selectedCageLayer   = nullptr;
    m_paintLayer          = nullptr;
    m_pivotDragLayer      = nullptr;
    m_pivotTranslateLayer = nullptr;
    m_pivotHoveredLayer   = nullptr;
    m_activePolygonItem   = nullptr;
    m_maskItem            = nullptr;
    m_selectedLayers.clear();

    qDeleteAll(m_layers);
    m_layers.clear();
}

void ImageView::createLassoLayer()
{
    createNewLayer(m_lassoPolygon,"Lasso Layer");
    emit lassoLayerAdded();
}

LassoCutCommand* ImageView::createNewLayer( const QPolygonF& polygon, const QString &name )
{
  qCDebug(logEditor) << "ImageView::createNewLayer(): name =" << name << ",  polygon_size =" 
                << polygon.size() << ", operationMode =" << m_layerOperationMode;
  {
    // --- switch to layer operation mode ---
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow != nullptr ) {
      mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
    }
    // --- get main image layer ---
    LayerItem* base = baseLayer();
    if ( !base || polygon.size() < 3 )
        return nullptr;
    // Use originalImage() so the cut pixels are in raw (pre-LUT) space.
    // applyDisplayAdjustments() then correctly applies the current colormap for the
    // first time; using image() (LUT-applied) would cause double-mapping.
    const QImage& src = base->originalImage();
    // --- prepare ---
    // Sample corners to detect the actual background colour (works after colormap changes
    // like Invert, where white background becomes black and vice-versa).
    auto sampleBg = [](const QImage& img) -> QColor {
        if ( img.isNull() || img.width() < 2 || img.height() < 2 )
            return Config::isWhiteBackgroundImage ? Qt::white : Qt::black;
        int r = 0, g = 0, b = 0;
        for ( const QPoint& p : { QPoint{0,0}, QPoint{img.width()-1,0},
                                   QPoint{0,img.height()-1}, QPoint{img.width()-1,img.height()-1} } ) {
            QColor c(img.pixel(p));
            r += c.red(); g += c.green(); b += c.blue();
        }
        return QColor(r/4, g/4, b/4);
    };
    QColor backgroundColor = sampleBg(src);
    QPolygonF polyF = QPolygonF(polygon.begin(), polygon.end());
    QRectF boundsF = polyF.boundingRect();
    QRect bounds = boundsF.toAlignedRect();
    QImage backup = src.copy(bounds);
    // --- create mask ---
    QImage mask(bounds.size(), QImage::Format_Alpha8);
    mask.fill(0);
    QPainter pm(&mask);
     pm.setRenderHint(QPainter::Antialiasing);
     pm.setBrush(backgroundColor); // Qt::white);
     pm.setPen(Qt::NoPen);
     // Polygon relativ zur Bounding-Box verschieben
     QPolygonF relativePoly = polyF;
     for ( int i=0; i<relativePoly.size(); ++i )
      relativePoly[i] -= bounds.topLeft();
     pm.drawPolygon(relativePoly);
    pm.end();
    // --- lasso fear ---
    if ( m_lassoFeatherRadius > 0 ) {
      mask = QImageUtils::blurAlphaMask(mask,m_lassoFeatherRadius);
    }
    // --- cut layer ---
    QImage cut(bounds.size(), QImage::Format_ARGB32_Premultiplied);
    cut.fill(Qt::transparent);
    if ( m_maskCutTool == MaskCutTool::Mask && m_maskLayer != nullptr ) {
     for ( int y=0; y<bounds.height(); ++y ) {
      uchar* m = mask.scanLine(y);
      unsigned int ypos = bounds.top() + y;
      for ( int x=0; x<bounds.width(); ++x ) {
       unsigned int xpos = bounds.left() + x;
       QPoint imgPos(xpos, ypos);
       QColor c = src.pixelColor(imgPos);
       if ( c != backgroundColor && m[x] > 0 && m_maskLayer->pixel(xpos,ypos) == 0 ) {
         c.setAlpha(m[x]); 
         cut.setPixelColor(x,y,c);
       }
      }
     }
    } else if ( m_maskCutTool == MaskCutTool::OnlyMask && m_maskLayer != nullptr ) {
     for ( int y=0; y<bounds.height(); ++y ) {
      uchar* m = mask.scanLine(y);
      unsigned int ypos = bounds.top() + y;
      for ( int x=0; x<bounds.width(); ++x ) {
       unsigned int xpos = bounds.left() + x;
       QPoint imgPos(xpos, ypos);
       QColor c = src.pixelColor(imgPos); 
       if ( c != backgroundColor && m[x] > 0 && m_maskLayer->pixel(xpos,ypos) != 0 ) {
         c.setAlpha(m[x]); 
         cut.setPixelColor(x,y,c);
       }
      }
     }
    } else if ( m_maskCutTool == MaskCutTool::Inpainting && m_maskLayer != nullptr ) {
     // Build hole mask: pixels inside lasso where the mask label is set
     QImage holeMask(src.size(), QImage::Format_Grayscale8);
     holeMask.fill(0);
     for ( int y = bounds.top(); y <= bounds.bottom(); ++y ) {
      const uchar* mrow = mask.constScanLine(y - bounds.top());
      for ( int x = bounds.left(); x <= bounds.right(); ++x ) {
        if ( mrow[x - bounds.left()] > 0 && m_maskLayer->pixel(x, y) != 0 )
          holeMask.setPixel(x, y, 255);
      }
     }
     IMainSystem::instance()->showMessage(tr("Running PatchMatch. Please wait…"));
     QApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
     QImage inpainted;
     {
         QFutureWatcher<QImage> watcher;
         QEventLoop loop;
         connect(&watcher, &QFutureWatcher<QImage>::finished, &loop, &QEventLoop::quit);
         watcher.setFuture(QtConcurrent::run([&src, &holeMask]() {
             return Inpainting::run(src, holeMask);
         }));
         loop.exec();
         inpainted = watcher.result();
     }
     IMainSystem::instance()->showMessage(tr("Inpainting done"));
     // Cut layer: inpainted fill for the hole, transparent elsewhere
     for ( int y = 0; y < bounds.height(); ++y ) {
      uchar* m = mask.scanLine(y);
      unsigned int ypos = bounds.top() + y;
      for ( int x = 0; x < bounds.width(); ++x ) {
        unsigned int xpos = bounds.left() + x;
        if ( m[x] > 0 && m_maskLayer->pixel(xpos, ypos) != 0 )
          cut.setPixelColor(x, y, inpainted.pixelColor(xpos, ypos));
      }
     }
    } else if ( m_maskCutTool == MaskCutTool::Copy && m_maskLayer != nullptr ) {
     // --- testing ---
     // src  = mainImage
     // mask = m = maskImage -> area under polygon
     // m_maskLayer = class data
     // cut = the cut layer itself
     for ( int y=0; y<bounds.height(); ++y ) {
      uchar* m = mask.scanLine(y);
      unsigned int ypos = bounds.top() + y;
      for ( int x=0; x<bounds.width(); ++x ) {
       unsigned int xpos = bounds.left() + x;
       QPoint imgPos(xpos, ypos);
       QColor c = src.pixelColor(imgPos);
       if ( c != backgroundColor && m[x] > 0 ) {
         if ( m_maskLayer->pixel(xpos,ypos) != 0 ) {
          int index = m_maskLayer->pixel(xpos,ypos);
          int alpha = index == 1 ? 0 : ( index > 2 ? 128 : 255 );  // 1 := cut, >2 := copy 
          c.setAlpha(alpha);
          cut.setPixelColor(x,y,c);
         } else {
          c.setAlpha(m[x]); 
          cut.setPixelColor(x,y,c);
         }
       }
      }
     }
     // --- --- --- --- ---
    } else {
     for ( int y=0; y<bounds.height(); ++y ) {
      uchar* m = mask.scanLine(y);
      unsigned int ypos = bounds.top() + y;
      for ( int x=0; x<bounds.width(); ++x ) {
        QPoint imgPos(bounds.left() + x, ypos);
        QColor c = src.pixelColor(imgPos);
        if ( c != backgroundColor && m[x] > 0 ) {
         // results in border artefacts: c.setAlpha(m[x]); cut.setPixelColor(x,y,c);
         cut.setPixelColor(x,y,c);
        }
      }
     }
    }
    // --- Neues LayerItem ---
    int nidx = 0;
    for ( int i=0 ; i<m_layers.size() ; i++ ) {
      nidx = m_layers[i]->id() > nidx ? m_layers[i]->id() : nidx;
    }
    nidx += 1;
    Layer* layer = new Layer(nidx,cut);
    layer->m_name = QString("%1 %2").arg(name).arg(nidx);
    layer->m_creator = name;
    layer->m_bounds = bounds;
    LayerItem* newLayer = new LayerItem(layer->m_name,cut);
    newLayer->setParent(m_parent);
    newLayer->setIndex(nidx);
    newLayer->setLayer(layer);
    newLayer->setUndoStack(m_undoStack);
    LassoCutCommand* cmd = new LassoCutCommand(base, newLayer, bounds, cut, nidx, name);
    m_suppressIndexChangedAdjustments = true;
    m_undoStack->push(cmd);
    m_suppressIndexChangedAdjustments = false;
    newLayer->setPos(base->mapToScene(bounds.topLeft()));
    newLayer->setZValue(base->zValue()+1);
    // newLayer->setShowGreenBorder(true); // falls vorhanden
    // ITEM ALREADY IN SCENE: m_scene->addItem(newLayer);
    base->updatePixmap();
    layer->m_item = newLayer;
    m_layers.push_back(layer);
    // --- Set new active layer ---
    setActiveLayer(layer->m_name);
    // Apply current colormap/brightness/contrast to the newly created layer.
    applyDisplayAdjustments();
    // --- Ready ---
    return cmd;
  }
}

// Renders all visible scene layers into a flat RGB32 image in base-image pixel coords.
// Layer positions and transforms are applied via sceneTransform().
QImage ImageView::compositeVisible()
{
    LayerItem* base = baseLayer();
    if ( !base ) return {};

    QImage result = base->image().convertToFormat(QImage::Format_RGB32);

    bool invertible = false;
    QTransform sceneToBase = base->sceneTransform().inverted(&invertible);
    if ( !invertible ) return result;

    QPainter p(&result);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setRenderHint(QPainter::Antialiasing);

    // Paint LassoLayer items bottom-to-top over the base image
    const auto items = m_scene->items(Qt::AscendingOrder);
    for ( auto* item : items ) {
        auto* layer = dynamic_cast<LayerItem*>(item);
        if ( !layer || !layer->isVisible() ) continue;
        if ( layer->getType() == LayerItem::MainImage ) continue;
        p.save();
        // item-local → scene → base-pixel
        p.setTransform(layer->sceneTransform() * sceneToBase);
        p.drawImage(QPointF(0, 0), layer->image());
        p.restore();
    }
    p.end();
    return result;
}

// ----------------------------------------------------------------------------
QImage ImageView::compositeVisibleRaw()
{
    LayerItem* base = baseLayer();
    if ( !base ) return {};

    QImage result = base->originalImage().convertToFormat(QImage::Format_RGB32);

    bool invertible = false;
    QTransform sceneToBase = base->sceneTransform().inverted(&invertible);
    if ( !invertible ) return result;

    QPainter p(&result);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setRenderHint(QPainter::Antialiasing);

    const auto items = m_scene->items(Qt::AscendingOrder);
    for ( auto* item : items ) {
        auto* layer = dynamic_cast<LayerItem*>(item);
        if ( !layer || !layer->isVisible() ) continue;
        if ( layer->getType() == LayerItem::MainImage ) continue;
        p.save();
        p.setTransform(layer->sceneTransform() * sceneToBase);
        p.drawImage(QPointF(0, 0), layer->originalImage());
        p.restore();
    }
    p.end();
    return result;
}

void ImageView::applyInpainting()
{
    LayerItem* base = baseLayer();
    if ( !base || !m_maskLayer ) return;

    QImage src = compositeVisibleRaw();
    if ( src.isNull() ) return;

    // Collect which labels are present in the mask (excluding 0)
    QSet<uchar> presentLabels;
    for ( int y = 0; y < src.height(); ++y )
        for ( int x = 0; x < src.width(); ++x ) {
            uchar v = m_maskLayer->pixel(x, y);
            if ( v ) presentLabels.insert(v);
        }

    if ( presentLabels.isEmpty() ) {
        IMainSystem::instance()->showMessage( tr("No mask painted — nothing to inpaint") );
        return;
    }

    // Build hole mask from the current label only
    QImage holeMask( src.size(), QImage::Format_Grayscale8 );
    holeMask.fill(0);
    bool hasHole = false;
    for ( int y = 0; y < src.height(); ++y ) {
        uchar* hrow = holeMask.scanLine(y);
        for ( int x = 0; x < src.width(); ++x ) {
            if ( m_maskLayer->pixel(x, y) == m_currentMaskLabel ) {
                hrow[x] = 255;
                hasHole  = true;
            }
        }
    }
    if ( !hasHole ) {
        IMainSystem::instance()->showMessage(
            tr("Current label has no painted pixels — nothing to inpaint") );
        return;
    }

    // ── Options dialog ───────────────────────────────────────────────────────
    auto estimateBg = [&]() -> int {
        const int sz = qMin(10, qMin(src.width(), src.height()));
        QList<int> samples;
        samples.reserve(sz * sz * 4);
        for ( int y = 0; y < sz; ++y )
            for ( int x = 0; x < sz; ++x ) {
                auto s = [&](int px, int py){ samples << qGray(src.pixel(px, py)); };
                s(x,                    y);
                s(src.width()-1-x,      y);
                s(x,                    src.height()-1-y);
                s(src.width()-1-x,      src.height()-1-y);
            }
        std::sort(samples.begin(), samples.end());
        return samples[samples.size() / 2];
    };

    // Check LaMa availability once (cached result)
    const bool lamaOk = LaMaInpainting::isAvailable();

    QDialog dlg(dynamic_cast<QWidget*>(m_parent));
    dlg.setWindowTitle(tr("Inpainting"));
    dlg.setMinimumWidth(460);
    QVBoxLayout* vlay = new QVBoxLayout(&dlg);

    // ── Method selection ──────────────────────────────────────────────────────
    QGroupBox* gbMethod = new QGroupBox(tr("Method"));
    QVBoxLayout* vMethod = new QVBoxLayout(gbMethod);
    QComboBox* cbMethod = new QComboBox();
    cbMethod->addItem(tr("Classic (PatchMatch)"), 0);
    if ( lamaOk )
        cbMethod->addItem(tr("LaMa  (AI — Resolution-robust Large Mask Inpainting)"), 1);
    else
        cbMethod->addItem(tr("LaMa  (not available — lama.onnx missing, see tooltip)"), 1);
    cbMethod->setToolTip(tr("LaMa ONNX model not found.\n"
                             "Download lama_fp32.onnx and place it at:\n"
                             "%1").arg(LaMaInpainting::defaultModelPath()));
    if ( lamaOk ) {
        cbMethod->setCurrentIndex(1); // default to LaMa when available
    } else {
        QStandardItemModel* sm = qobject_cast<QStandardItemModel*>(cbMethod->model());
        if ( sm ) sm->item(1)->setEnabled(false);
    }
    vMethod->addWidget(cbMethod);
    vlay->addWidget(gbMethod);

    // ── Reference region (PatchMatch only) ───────────────────────────────────
    QList<uchar> otherLabels;
    for ( uchar l : presentLabels )
        if ( l != m_currentMaskLabel ) otherLabels.append(l);
    std::sort(otherLabels.begin(), otherLabels.end());

    QGroupBox* gbRef = new QGroupBox(tr("Use reference region as texture source"));
    gbRef->setCheckable(true);
    gbRef->setChecked(false);
    gbRef->setEnabled(!otherLabels.isEmpty());
    QFormLayout* formRef = new QFormLayout(gbRef);

    QComboBox* cbRefLabel = new QComboBox();
    for ( uchar l : otherLabels ) {
        QPixmap swatch(16, 16);
        swatch.fill(m_maskItem ? m_maskItem->labelColor(l) : Qt::gray);
        cbRefLabel->addItem(QIcon(swatch), tr("Label %1").arg(l), int(l));
    }
    formRef->addRow(tr("Reference label:"), cbRefLabel);
    vlay->addWidget(gbRef);

    // ── Background filter (PatchMatch only) ───────────────────────────────────
    QGroupBox* gbFilter = new QGroupBox(tr("Only replace pixels near background value"));
    gbFilter->setCheckable(true);
    gbFilter->setChecked(false);
    QFormLayout* formBg = new QFormLayout(gbFilter);

    QSpinBox* sbBg = new QSpinBox();
    sbBg->setRange(0, 255);
    sbBg->setValue(estimateBg());
    formBg->addRow(tr("Background value (0–255):"), sbBg);

    QSpinBox* sbTol = new QSpinBox();
    sbTol->setRange(0, 255);
    sbTol->setValue(30);
    formBg->addRow(tr("Tolerance:"), sbTol);

    vlay->addWidget(gbFilter);

    // Hide PatchMatch-only options when LaMa is selected
    auto updateMethodVisibility = [&](int idx){
        bool pm = (idx == 0);
        gbRef->setVisible(pm);
        gbFilter->setVisible(pm);
        dlg.adjustSize();
    };
    connect(cbMethod, QOverload<int>::of(&QComboBox::currentIndexChanged),
            &dlg, updateMethodVisibility);
    updateMethodVisibility(cbMethod->currentIndex());

    QDialogButtonBox* btns = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    vlay->addWidget(btns);

    if ( dlg.exec() != QDialog::Accepted ) return;

    InpaintParams p;
    p.useLama   = (cbMethod->currentData().toInt() == 1);
    p.useRef    = gbRef->isChecked() && !otherLabels.isEmpty();
    p.refLabel  = cbRefLabel->currentData().toInt();
    p.useFilter = gbFilter->isChecked();
    p.bgValue   = sbBg->value();
    p.bgTol     = sbTol->value();

    const QString modelName = p.useLama ? tr("LaMa (AI)") : tr("Classic (PatchMatch)");
    QProgressDialog progress(tr("Running inpainting — %1. Please wait…").arg(modelName),
                             QString(), 0, 0,
                             dynamic_cast<QWidget*>(m_parent));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setMinimumWidth(480);
    progress.setValue(0);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    if ( executeInpainting(p, src, holeMask) )
        emit inpaintingCompleted();
    QApplication::restoreOverrideCursor();
}

// ----------------------------------------------------------------------------
bool ImageView::executeInpainting(const InpaintParams& p, const QImage& src, QImage& holeMask)
{
    LayerItem* base = baseLayer();
    if ( !base ) return false;

    // ── Optional background filter ────────────────────────────────────────────
    if ( p.useFilter ) {
        const int bgVal = p.bgValue;
        const int tol   = p.bgTol;
        bool anyLeft = false;
        for ( int y = 0; y < src.height(); ++y ) {
            uchar* hrow = holeMask.scanLine(y);
            for ( int x = 0; x < src.width(); ++x ) {
                if ( !hrow[x] ) continue;
                if ( std::abs(qGray(src.pixel(x, y)) - bgVal) > tol )
                    hrow[x] = 0;
                else
                    anyLeft = true;
            }
        }
        if ( !anyLeft ) {
            IMainSystem::instance()->showMessage(
                tr("No pixels near background value found in mask") );
            return false;
        }
    }

    // ── LaMa path ────────────────────────────────────────────────────────────
    if ( p.useLama ) {
        IMainSystem::instance()->showMessage(
            tr("Running LaMa. Please wait…") );
        QApplication::processEvents( QEventLoop::ExcludeUserInputEvents );
        const QString mpath = EditorStyle::instance().lamaModelPath().isEmpty()
                              ? LaMaInpainting::defaultModelPath()
                              : EditorStyle::instance().lamaModelPath();
        // Run the blocking ONNX inference in a background thread so the main
        // event loop stays alive — cursor animation and repaints keep working.
        QString errMsg;
        QImage inpainted;
        {
            QFutureWatcher<QImage> watcher;
            QEventLoop loop;
            connect(&watcher, &QFutureWatcher<QImage>::finished, &loop, &QEventLoop::quit);
            watcher.setFuture(QtConcurrent::run([&src, &holeMask, &mpath, &errMsg]() {
                return LaMaInpainting::run(src, holeMask, mpath, &errMsg);
            }));
            loop.exec();
            inpainted = watcher.result();
        }
        if ( inpainted.isNull() ) {
            IMainSystem::instance()->showMessage( tr("LaMa failed: ") + errMsg );
            QMessageBox::warning( dynamic_cast<QWidget*>(m_parent),
                                  tr("LaMa Inpainting"), errMsg );
            return false;
        }
        {
            int hx0 = src.width(), hy0 = src.height(), hx1 = 0, hy1 = 0;
            for ( int y = 0; y < src.height(); ++y ) {
                const uchar* hrow = holeMask.constScanLine(y);
                for ( int x = 0; x < src.width(); ++x )
                    if ( hrow[x] ) {
                        hx0=qMin(hx0,x); hy0=qMin(hy0,y);
                        hx1=qMax(hx1,x); hy1=qMax(hy1,y);
                    }
            }
            QRect holeBounds( hx0, hy0, hx1-hx0+1, hy1-hy0+1 );
            QImage cut( holeBounds.size(), QImage::Format_ARGB32 );
            cut.fill(Qt::transparent);
            for ( int y = 0; y < holeBounds.height(); ++y ) {
                int sy = hy0+y;
                const uchar* hrow = holeMask.constScanLine(sy);
                for ( int x = 0; x < holeBounds.width(); ++x ) {
                    int sx = hx0+x;
                    if ( hrow[sx] )
                        cut.setPixelColor(x, y, inpainted.pixelColor(sx, sy));
                }
            }
            alphaBleed(cut);
            int nidx = 0;
            for ( int i = 0; i < m_layers.size(); ++i ) nidx = qMax(nidx, m_layers[i]->id());
            nidx += 1;
            Layer* layer = new Layer(nidx, cut);
            layer->m_name = QString("Inpaint %1").arg(nidx);
            layer->m_creator = "Inpainting";
            layer->m_modelName = QFileInfo(mpath).fileName();
            layer->m_bounds = holeBounds;
            LayerItem* newLayer = new LayerItem(layer->m_name, cut);
            newLayer->setParent(m_parent); newLayer->setIndex(nidx);
            newLayer->setLayer(layer); newLayer->setUndoStack(m_undoStack);
            QImage emptyBackup(holeBounds.size(), QImage::Format_ARGB32);
            emptyBackup.fill(Qt::transparent);
            LassoCutCommand* cmd = new LassoCutCommand(base, newLayer, holeBounds, emptyBackup, nidx, "Inpainting");
            cmd->setSilent(true); m_undoStack->push(cmd); cmd->setSilent(false);
            if (base->scene()) base->scene()->addItem(newLayer);
            newLayer->setVisible(true); newLayer->setInActive(false);
            newLayer->setPos(base->mapToScene(holeBounds.topLeft()));
            newLayer->setZValue(base->zValue()+1);
            newLayer->setFlag(QGraphicsItem::ItemIsMovable, false);
            newLayer->resetDragStartPos();
            layer->m_item = newLayer; m_layers.push_back(layer);
            setActiveLayer(layer->m_name);
            applyDisplayAdjustments();
            emit lassoLayerAdded();
            for (int y=holeBounds.top(); y<=holeBounds.bottom(); ++y) {
                const uchar* hrow = holeMask.constScanLine(y);
                for (int x=holeBounds.left(); x<=holeBounds.right(); ++x)
                    if (hrow[x]) m_maskLayer->setPixel(x,y,0);
            }
            if (m_maskItem) m_maskItem->maskUpdated(holeBounds);
            IMainSystem::instance()->showMessage(tr("LaMa inpainting done"));
        }
        return true;
    }

    // ── Build optional source mask from reference label ───────────────────────
    QImage sourceMask;
    if ( p.useRef ) {
        uchar refLabel = uchar(p.refLabel);
        sourceMask = QImage( src.size(), QImage::Format_Grayscale8 );
        sourceMask.fill(0);
        for ( int y = 0; y < src.height(); ++y ) {
            uchar* srow = sourceMask.scanLine(y);
            for ( int x = 0; x < src.width(); ++x )
                if ( m_maskLayer->pixel(x, y) == refLabel )
                    srow[x] = 255;
        }
    }

    IMainSystem::instance()->showMessage( tr("Running PatchMatch. Please wait…") );
    QApplication::processEvents( QEventLoop::ExcludeUserInputEvents );

    // Run the blocking PatchMatch in a background thread — same pattern as LaMa.
    QImage inpainted;
    {
        QFutureWatcher<QImage> watcher;
        QEventLoop loop;
        connect(&watcher, &QFutureWatcher<QImage>::finished, &loop, &QEventLoop::quit);
        watcher.setFuture(QtConcurrent::run([&src, &holeMask, &sourceMask]() {
            return Inpainting::run(src, holeMask, sourceMask);
        }));
        loop.exec();
        inpainted = watcher.result();
    }

    int hx0 = src.width(), hy0 = src.height(), hx1 = 0, hy1 = 0;
    for ( int y = 0; y < src.height(); ++y ) {
        const uchar* hrow = holeMask.constScanLine(y);
        for ( int x = 0; x < src.width(); ++x ) {
            if ( hrow[x] ) {
                hx0 = qMin(hx0, x); hy0 = qMin(hy0, y);
                hx1 = qMax(hx1, x); hy1 = qMax(hy1, y);
            }
        }
    }
    QRect holeBounds( hx0, hy0, hx1 - hx0 + 1, hy1 - hy0 + 1 );

    QImage cut( holeBounds.size(), QImage::Format_ARGB32 );
    cut.fill( Qt::transparent );
    for ( int y = 0; y < holeBounds.height(); ++y ) {
        int sy = hy0 + y;
        const uchar* hrow = holeMask.constScanLine(sy);
        for ( int x = 0; x < holeBounds.width(); ++x ) {
            int sx = hx0 + x;
            if ( hrow[sx] )
                cut.setPixelColor( x, y, inpainted.pixelColor(sx, sy) );
        }
    }
    alphaBleed(cut);

    int nidx = 0;
    for ( int i = 0; i < m_layers.size(); ++i )
        nidx = qMax( nidx, m_layers[i]->id() );
    nidx += 1;

    Layer* layer = new Layer( nidx, cut );
    layer->m_name      = QString("Inpaint %1").arg(nidx);
    layer->m_creator   = "Inpainting";
    layer->m_modelName = "PatchMatch";
    layer->m_bounds    = holeBounds;

    LayerItem* newLayer = new LayerItem( layer->m_name, cut );
    newLayer->setParent( m_parent );
    newLayer->setIndex( nidx );
    newLayer->setLayer( layer );
    newLayer->setUndoStack( m_undoStack );

    QImage emptyBackup( holeBounds.size(), QImage::Format_ARGB32 );
    emptyBackup.fill( Qt::transparent );
    LassoCutCommand* cmd = new LassoCutCommand( base, newLayer, holeBounds, emptyBackup, nidx, "Inpainting" );
    cmd->setSilent( true );
    m_undoStack->push( cmd );
    cmd->setSilent( false );

    if ( base->scene() )
        base->scene()->addItem( newLayer );
    newLayer->setVisible( true );
    newLayer->setInActive( false );
    newLayer->setPos( base->mapToScene(holeBounds.topLeft()) );
    newLayer->setZValue( base->zValue() + 1 );
    newLayer->setFlag( QGraphicsItem::ItemIsMovable, false );
    newLayer->resetDragStartPos();
    layer->m_item = newLayer;
    m_layers.push_back( layer );

    setActiveLayer( layer->m_name );
    applyDisplayAdjustments();
    emit lassoLayerAdded();

    for ( int y = holeBounds.top(); y <= holeBounds.bottom(); ++y ) {
        const uchar* hrow = holeMask.constScanLine(y);
        for ( int x = holeBounds.left(); x <= holeBounds.right(); ++x )
            if ( hrow[x] )
                m_maskLayer->setPixel( x, y, 0 );
    }
    if ( m_maskItem )
        m_maskItem->maskUpdated( holeBounds );

    IMainSystem::instance()->showMessage( tr("Inpainting done") );
    return true;
}

// ----------------------------------------------------------------------------
void ImageView::setInpaintModel(int idx)
{
    m_inpaintParams.useLama = (idx == 1);
}

// ----------------------------------------------------------------------------
void ImageView::applyInpaintingDirect()
{
    LayerItem* base = baseLayer();
    if ( !base || !m_maskLayer ) return;

    // Qt-controlled progress dialog (indeterminate range) shows and animates
    // immediately — unlike Qt::WaitCursor whose animation depends on the
    // compositor pipeline and may start with a delay.
    // setMinimumDuration(0) suppresses the built-in show-delay.
    const QString modelName = m_inpaintParams.useLama ? tr("LaMa (AI)") : tr("Classic (PatchMatch)");
    QProgressDialog progress(tr("Running inpainting — %1. Please wait…").arg(modelName),
                             QString(), 0, 0,
                             dynamic_cast<QWidget*>(m_parent));
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setMinimumWidth(480);
    progress.setValue(0);
    QApplication::setOverrideCursor(Qt::WaitCursor);

    QImage src = compositeVisibleRaw();
    if ( src.isNull() ) {
        QApplication::restoreOverrideCursor();
        return;
    }

    QImage holeMask( src.size(), QImage::Format_Grayscale8 );
    holeMask.fill(0);
    bool hasHole = false;
    for ( int y = 0; y < src.height(); ++y ) {
        uchar* hrow = holeMask.scanLine(y);
        for ( int x = 0; x < src.width(); ++x )
            if ( m_maskLayer->pixel(x, y) == m_currentMaskLabel ) {
                hrow[x] = 255;
                hasHole  = true;
            }
    }
    if ( !hasHole ) {
        QApplication::restoreOverrideCursor();
        IMainSystem::instance()->showMessage(
            tr("Current label has no painted pixels — nothing to inpaint") );
        return;
    }
    if ( executeInpainting(m_inpaintParams, src, holeMask) )
        emit inpaintingCompleted();
    QApplication::restoreOverrideCursor();
}

// ----------------------------------------------------------------------------
void ImageView::showInpaintOptions()
{
    if ( m_inpaintParams.useLama ) {
        IMainSystem::instance()->showMessage(
            tr("LaMa: no configurable parameters") );
        QMessageBox::information( dynamic_cast<QWidget*>(m_parent),
            tr("LaMa Options"),
            tr("LaMa has no configurable parameters.\n"
               "The model fills the painted region automatically.") );
        return;
    }

    // PatchMatch: scan for other labels
    QList<uchar> otherLabels;
    if ( m_maskLayer ) {
        QSet<uchar> present;
        LayerItem* base = baseLayer();
        const int W = base ? base->image().width()  : 0;
        const int H = base ? base->image().height() : 0;
        for ( int y = 0; y < H; ++y )
            for ( int x = 0; x < W; ++x ) {
                uchar v = m_maskLayer->pixel(x, y);
                if ( v ) present.insert(v);
            }
        for ( uchar l : present )
            if ( l != m_currentMaskLabel ) otherLabels.append(l);
        std::sort(otherLabels.begin(), otherLabels.end());
    }

    QDialog dlg( dynamic_cast<QWidget*>(m_parent) );
    dlg.setWindowTitle( tr("PatchMatch Options") );
    dlg.setMinimumWidth(400);
    QVBoxLayout* vlay = new QVBoxLayout(&dlg);

    QGroupBox* gbRef = new QGroupBox( tr("Use reference region as texture source") );
    gbRef->setCheckable(true);
    gbRef->setChecked( m_inpaintParams.useRef && !otherLabels.isEmpty() );
    gbRef->setEnabled( !otherLabels.isEmpty() );
    QFormLayout* formRef = new QFormLayout(gbRef);
    QComboBox* cbRefLabel = new QComboBox();
    for ( uchar l : otherLabels ) {
        QPixmap swatch(16, 16);
        swatch.fill( m_maskItem ? m_maskItem->labelColor(l) : Qt::gray );
        cbRefLabel->addItem( QIcon(swatch), tr("Label %1").arg(l), int(l) );
        if ( l == uchar(m_inpaintParams.refLabel) )
            cbRefLabel->setCurrentIndex( cbRefLabel->count() - 1 );
    }
    formRef->addRow( tr("Reference label:"), cbRefLabel );
    vlay->addWidget(gbRef);

    QGroupBox* gbFilter = new QGroupBox( tr("Only replace pixels near background value") );
    gbFilter->setCheckable(true);
    gbFilter->setChecked( m_inpaintParams.useFilter );
    QFormLayout* formBg = new QFormLayout(gbFilter);
    QSpinBox* sbBg = new QSpinBox();
    sbBg->setRange(0, 255);
    sbBg->setValue( m_inpaintParams.bgValue );
    formBg->addRow( tr("Background value (0–255):"), sbBg );
    QSpinBox* sbTol = new QSpinBox();
    sbTol->setRange(0, 255);
    sbTol->setValue( m_inpaintParams.bgTol );
    formBg->addRow( tr("Tolerance:"), sbTol );
    vlay->addWidget(gbFilter);

    QDialogButtonBox* btns = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel );
    connect(btns, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(btns, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    vlay->addWidget(btns);

    if ( dlg.exec() != QDialog::Accepted ) return;

    m_inpaintParams.useRef    = gbRef->isChecked() && !otherLabels.isEmpty();
    m_inpaintParams.refLabel  = cbRefLabel->currentData().toInt();
    m_inpaintParams.useFilter = gbFilter->isChecked();
    m_inpaintParams.bgValue   = sbBg->value();
    m_inpaintParams.bgTol     = sbTol->value();
}

// ---------------------------- --------------- -----------------------------
// ---------------------------- CageWarp methods ----------------------------
// ---------------------------- --------------- -----------------------------
// ToDo: 
//   + increase/decrease needs an udate
//   + reset not yet implemented
// ---------------------------- --------------- -----------------------------

void ImageView::enableCageLayer( LayerItem *layer, bool isEnabled )
{
  if ( !layer ) return;
  m_selectedCageLayer = isEnabled ? layer : nullptr;
}

void ImageView::setCageWarpReset()
{
  qCDebug(logEditor) << "ImageView::setCageWarpReset(): Processing...";
  {
    if ( !m_selectedLayer || !m_selectedLayer->hasActiveCage() ) return;
    m_selectedLayer->resetCageToPixmap();
  }
}

void ImageView::setPerspectiveWarpReset()
{
  qCDebug(logEditor) << "ImageView::setPerspectiveWarpReset(): Processing...";
  {
    if ( !m_perspectiveOverlay )
        return;
    m_perspectiveOverlay->resetWarp();
  }
}

void ImageView::setIncreaseNumberOfCageControlPoints() 
{
  qCDebug(logEditor) << "ImageView::setIncreaseNumberOfCageControlPoints(): layer =" << (m_selectedLayer ? true : false);
  {
   if ( !m_selectedLayer ) return;
   {
     if ( !m_selectedLayer->hasActiveCage() ) {
       qWarning() << "ImageView::setIncreaseNumberOfCageControlPoints(): No active Cage available.";
       return;
     }
     auto* command = m_selectedLayer->getCageWarpCommand();
     if ( command ) {
       int n = m_selectedLayer->changeNumberOfActiveCagePoints(+1);
       if (n != 0) {
         m_selectedLayer->getCageWarpCommand()->setNumberOfRowsAndColumns(
             m_selectedLayer->cageMesh().cols(), m_selectedLayer->cageMesh().rows());
         viewport()->update();
       }
     } else {
      qCritical() << "ImageView::setIncreaseNumberOfCageControlPoints(): No CageWarpCommand available!";
     }
   }
  }
}

void ImageView::setDecreaseNumberOfCageControlPoints() 
{
   if ( !m_selectedLayer || !m_selectedLayer->hasActiveCage() ) return;
   auto* command = m_selectedLayer->getCageWarpCommand();
   if ( command ) {
    int n = m_selectedLayer->changeNumberOfActiveCagePoints(-1);
    if (n != 0) {
      m_selectedLayer->getCageWarpCommand()->setNumberOfRowsAndColumns(
          m_selectedLayer->cageMesh().cols(), m_selectedLayer->cageMesh().rows());
      // No applyCageWarp here: the grid resize bilinearly interpolates control
      // points so the deformation shape is preserved. The existing pixmap remains
      // visually correct; a full warp is triggered automatically on the first
      // point move (warpPartial falls back when prevPoints size mismatches).
      viewport()->update();
    }
   }
}

void ImageView::setNumberOfCageControlPoints( int nControlPoints ) 
{
  qCDebug(logEditor) << "ImageView::setNumberOfCageControlPoints(): nControlPoints=" << nControlPoints;
  {
    for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
      auto* layer = dynamic_cast<LayerItem*>(item);
      if ( layer && layer->getType() != LayerItem::MainImage ) {
        if ( layer->hasActiveCage() ) {
         layer->setNumberOfActiveCagePoints(nControlPoints);
         viewport()->update();
         return;
        }
      }
    }
  }
}

void ImageView::setCageWarpRelaxationSteps( int nRelaxationSteps )
{
  qCDebug(logEditor) << "ImageView::setCageWarpRelaxationSteps(): nRelaxationSteps=" << nRelaxationSteps;
  {
    LayerItem *layer = getSelectedItem(true);
    if ( layer != nullptr ) {
     layer->setCageWarpProperty(1,nRelaxationSteps);
    }
  }
}

void ImageView::setCageWarpStiffness( double stiffness )
{
  LayerItem *layer = getSelectedItem(true);
  if ( layer != nullptr ) {
    layer->setCageWarpProperty(2,stiffness);
  }
}

void ImageView::setCageWarpFixBoundary( bool isChecked )
{
  LayerItem *layer = getSelectedItem(true);
  if ( layer != nullptr ) {
    layer->setCageWarpProperty(3,isChecked);
  }
}

// ---------------------------- --------------- -----------------------------
// ---------------------------- Polygon methods -----------------------------
// ---------------------------- --------------- -----------------------------

void ImageView::setPolygonIndex( quint8 index, bool doUpdate ) 
{ 
  qCDebug(logEditor) << "ImageView::setPolygonIndex(): index =" << index << ", update =" << doUpdate;
  {
    m_polygonIndex = index; 
    if ( !doUpdate ) return;
    // >>>
    int visIndex = -1;
    bool foundAnyPolygon = false;
    QString polyName = QString("Polygon %1").arg(index);
    for ( EditablePolygon* polygon : m_editablePolygons ) {
      if ( !polygon ) continue;
      try {
        if ( polygon->name() == polyName ) {
            polygon->setVisible(true);
            IMainSystem* system = IMainSystem::instance();
            if ( system ) {
             system->showMessage(QString("Selected %1").arg(polyName));
            }
            visIndex = -2;
            foundAnyPolygon = true;
        } else {
            polygon->setVisible(false);
        }
      } catch (...) {
        qDebug() << "FATAL ERROR: Polygon-Object is invalid!";
      }
    }
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow ) {
     if ( foundAnyPolygon == false ) {
       mainWindow->showMessage(QString("No selectable polygon %1 found").arg(index));
     }
     mainWindow->setPolygonOperationMode(visIndex);
     if ( !m_polygonEnabled )
       mainWindow->setPolygonOperationMode( foundAnyPolygon ? -4 : -3 );
    }

    // find polygon
    
     for ( auto* item : m_scene->items() ) {
      auto* editablePolygon = dynamic_cast<EditablePolygonItem*>(item);
      if ( editablePolygon && !editablePolygon->polygon()->layer() ) {
        // qDebug() << " + polygon_name: " << editablePolygon->name() << ", hasLayer =" << editablePolygon->polygon()->layer();
        if ( editablePolygon->name() == polyName == true ) {
         m_activePolygonItem = editablePolygon;
         editablePolygon->polygon()->setSelected(true);
         editablePolygon->visibilityChangedTo(true);
         if ( mainWindow ) {
           mainWindow->setPolygonOperationMode(-4);  // ensure combobox is enabled
           mainWindow->setPolygonOperationMode((int)LayerItem::OperationMode::MovePoint);
         }
        } else {
         editablePolygon->polygon()->setSelected(false);
         editablePolygon->visibilityChangedTo(false);
        }
      }
     }
     
    const EditablePolygonCommand* selectedPolygon = nullptr;
    int targetStackIndex = -1;
    for (int i = m_undoStack->count() - 1; i >= 0; --i) {
      const auto* cmd = dynamic_cast<const EditablePolygonCommand*>(m_undoStack->command(i));
      if (cmd && cmd->name() == polyName) {
        selectedPolygon = cmd;
        targetStackIndex = i;
        break;
      }
    }

    // Show the polygon in its original history context.
    if (selectedPolygon && !m_navigatingPolygonStack) {
      const QScopedValueRollback<bool> preventRecursiveNavigation(m_navigatingPolygonStack, true);
      m_undoStack->setIndex(targetStackIndex + 1);
    }
    if (!m_polygonEnabled || !m_activePolygon)
      emit polygonLayerStateChanged(selectedPolygon != nullptr, selectedPolygon && selectedPolygon->childLayerId() > 0);
  }
}

void ImageView::deletePolygon(const QString& name)
{
  qCDebug(logEditor) << "ImageView::deletePolygon(): name =" << name;
  {
    // Confirmation
    QMessageBox dlg(this);
    dlg.setWindowTitle(tr("Delete polygon"));
    dlg.setText(tr("Delete polygon \"%1\" and its associated cut layer?\n\nAll history entries for this polygon will be permanently removed.").arg(name));
    dlg.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
    {
        QPixmap iconPx(48, 48);
        iconPx.fill(Qt::transparent);
        QPainter p(&iconPx);
        p.setRenderHint(QPainter::Antialiasing);
        p.setBrush(QColor(60, 120, 200));
        p.setPen(Qt::NoPen);
        p.drawEllipse(iconPx.rect().adjusted(1, 1, -1, -1));
        p.setPen(Qt::white);
        p.setFont(QFont("Arial", 26, QFont::Bold));
        p.drawText(iconPx.rect(), Qt::AlignCenter, "?");
        p.end();
        dlg.setIconPixmap(iconPx);
    }
    if ( dlg.exec() != QMessageBox::Yes ) return;

    // Find EditablePolygonCommand for this polygon
    EditablePolygonCommand* polyCmd = nullptr;
    for ( int i = 0; i < m_undoStack->count(); ++i ) {
      auto* cmd = dynamic_cast<EditablePolygonCommand*>(const_cast<QUndoCommand*>(m_undoStack->command(i)));
      if ( cmd && cmd->name() == name ) { polyCmd = cmd; break; }
    }
    if ( !polyCmd ) return;

    const int cutLayerId = polyCmd->childLayerId();

    // Find LassoCutCommand for this polygon's layer
    LassoCutCommand* lassoCmd = nullptr;
    if ( cutLayerId >= 0 ) {
      for ( int i = 0; i < m_undoStack->count(); ++i ) {
        auto* cmd = dynamic_cast<LassoCutCommand*>(const_cast<QUndoCommand*>(m_undoStack->command(i)));
        if ( cmd && cmd->layerId() == cutLayerId ) { lassoCmd = cmd; break; }
      }
    }

    // Clone the ENTIRE stack (applied + redo-future), excluding only this polygon's commands.
    // Navigate to the fully-applied state first: setPolygonIndex may have navigated the stack
    // backward (to show the polygon in context), making later commands appear as "redo-future"
    // even though the user never Ctrl+Z'd them.  Applying all commands here ensures newIndex
    // counts every non-polygon command as applied, so the image is correct after deletion.
    const int totalCount = m_undoStack->count();  // applied + redo-future
    m_undoStack->setIndex(totalCount);             // apply all commands
    const int currentIndex = m_undoStack->index(); // = totalCount (all applied)

    std::vector<std::unique_ptr<AbstractCommand>> commandsToReplay;
    int newIndex = 0;  // how many non-polygon commands sit in the applied range

    for ( int i = 0; i < totalCount; ++i ) {
      const auto* cmd = dynamic_cast<const AbstractCommand*>(m_undoStack->command(i));
      if ( !cmd ) continue;
      // Skip EditablePolygonCommand for THIS polygon
      if ( const auto* pc = dynamic_cast<const EditablePolygonCommand*>(cmd) )
        if ( pc->name() == name ) continue;
      // Skip ALL commands that operate on the cut layer (move, transform, paint, etc.)
      if ( cutLayerId >= 0 && cmd->layer() && cmd->layer()->id() == cutLayerId )
        continue;
      auto* clone = cmd->clone();
      if ( !clone ) {
        qWarning() << "ImageView::deletePolygon(): uncloneable command at index" << i << "skipped";
        continue;
      }
      commandsToReplay.emplace_back(clone);
      if ( i < currentIndex ) ++newIndex;  // count the applied non-polygon commands
    }

    // Null dangling pointers BEFORE clear() destroys the command objects
    m_activePolygonItem = nullptr;
    m_editablePolygons.clear();

    // Undo all applied commands (scene → base state), then wipe the entire stack.
    // setIndex(0) calls undo() on every applied command including the polygon ones.
    m_undoStack->setIndex(0);
    m_undoStack->clear();   // deletes polyCmd, lassoCmd, and all other command objects

    // Mark the cut layer as deleted so the layer panel hides it
    if ( cutLayerId >= 0 ) {
      for ( auto* layer : m_layers ) {
        if ( layer && layer->id() == cutLayerId ) {
          layer->m_deleted = true;
          break;
        }
      }
    }

    // Rebuild the stack from all clones — push() calls redo() on each, so after this
    // every clone is "applied" and the stack index equals commandsToReplay.size().
    for ( auto& clone : commandsToReplay )
      m_undoStack->push(clone.release());

    // Restore the original applied/redo-future split.
    // newIndex applied commands should be active; the rest go back to the redo future.
    m_undoStack->setIndex(newIndex);

    // Re-populate the polygon tracking list from the rebuilt stack
    for ( int i = 0; i < m_undoStack->count(); ++i ) {
      auto* pc = dynamic_cast<EditablePolygonCommand*>(const_cast<QUndoCommand*>(m_undoStack->command(i)));
      if ( pc && pc->model() ) pushEditablePolygon(pc->model());
    }

    MainWindow* mw = dynamic_cast<MainWindow*>(m_parent);
    if ( mw ) {
      mw->setPolygonOperationMode(-1);
      mw->updateLayerList();
    }
    emit polygonLayerStateChanged(false, false);
    emit polygonNeedsUpdate(false);
  }
}

EditablePolygonCommand* ImageView::getPolygonUndoCommand( const QString& name, bool isSelected )
{
  qCDebug(logEditor) << "ImageView::getPolygonUndoCommand(): name =" << name << ", isSelected =" << isSelected;
  {
   if ( name == "" ) {
    if ( isSelected == true ) {
     for ( int i = 0; i < m_undoStack->count(); ++i ) {
        const QUndoCommand* baseCmd = m_undoStack->command(i);
        auto polyCmd = dynamic_cast<const EditablePolygonCommand*>(baseCmd);
        if ( polyCmd && polyCmd->isSelected() ) {
         return const_cast<EditablePolygonCommand*>(polyCmd);
        }
     }
     return nullptr;
    }
    const QUndoCommand* cmd = m_undoStack->command(m_undoStack->index() - 1);
    EditablePolygonCommand* polyCmd = const_cast<EditablePolygonCommand*>(
        dynamic_cast<const EditablePolygonCommand*>(cmd)
    );
    return polyCmd;
   }
   for ( int i = m_undoStack->count() - 1; i >= 0; --i ) {
    const QUndoCommand* cmd = m_undoStack->command(i);
    qCDebug(logEditor) << cmd->text();
    if ( cmd->text() == name ) {
       return const_cast<EditablePolygonCommand*>(
           dynamic_cast<const EditablePolygonCommand*>(cmd)
       );
    }
   }
   return nullptr;
  }
}

int ImageView::getActiveCutLayerId() const
{
    const QString activeName = QString("Editable Polygon %1").arg(m_polygonIndex);
    for ( int i = m_undoStack->count() - 1; i >= 0; --i ) {
        const auto* cmd = dynamic_cast<const EditablePolygonCommand*>(m_undoStack->command(i));
        if ( cmd && cmd->text() == activeName )
            return cmd->childLayerId();
    }
    return -1;
}

int ImageView::getActivePolygonCmdStackIndex() const
{
    const QString activeName = QString("Editable Polygon %1").arg(m_polygonIndex);
    for ( int i = m_undoStack->count() - 1; i >= 0; --i ) {
        const auto* cmd = dynamic_cast<const EditablePolygonCommand*>(m_undoStack->command(i));
        if ( cmd && cmd->text() == activeName )
            return i;
    }
    return -1;
}

void ImageView::undoPolygonOperation()
{
  qCDebug(logEditor) << "ImageView::undoPolygonOperation(): polygonIndex =" << m_polygonIndex;
  {
    EditablePolygonCommand* polyCmd = ImageView::getPolygonUndoCommand(QString("Editable Polygon %1").arg(m_polygonIndex));
    if ( polyCmd == nullptr )
      return;
    EditablePolygon *polygon = polyCmd->model();
    if ( polygon != nullptr ) {
     polygon->undoStack()->undo();
    }
  }
}

void ImageView::redoPolygonOperation()
{
  qCDebug(logEditor) << "ImageView::redoPolygonOperation(): polygonIndex =" << m_polygonIndex;
  {
    EditablePolygonCommand* polyCmd = ImageView::getPolygonUndoCommand(QString("Editable Polygon %1").arg(m_polygonIndex));
    if ( polyCmd == nullptr )
      return;
    EditablePolygon *polygon = polyCmd->model();
    if ( polygon != nullptr ) {
     polygon->undoStack()->redo();
    }
  }
}

void ImageView::undoCageWarpOperation()
{
    LayerItem* layer = m_selectedCageLayer ? m_selectedCageLayer : getSelectedItem(true);
    if ( layer && layer->cageEditStack() )
        layer->cageEditStack()->undo();
}

void ImageView::redoCageWarpOperation()
{
    LayerItem* layer = m_selectedCageLayer ? m_selectedCageLayer : getSelectedItem(true);
    if ( layer && layer->cageEditStack() )
        layer->cageEditStack()->redo();
}

void ImageView::createPolygonLayer()
{
  qCDebug(logEditor) << "ImageView::createPolygonLayer(): polygonIndex =" << m_polygonIndex;
  {
    // Close any open active polygon before creating the layer
    if ( m_activePolygon != nullptr ) {
      LayerItem *layer = baseLayer();
      if ( layer != nullptr ) {
        finishPolygonDrawing(layer);
      }
    }
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow != nullptr ) {
      mainWindow->setMainOperationMode(MainWindow::MainOperationMode::ImageLayer);
    }
    EditablePolygonCommand* polyCmd = ImageView::getPolygonUndoCommand(
        QString("Editable Polygon %1").arg(m_polygonIndex), true);
    if ( polyCmd == nullptr ) {
      qWarning() << "ImageView::createPolygonLayer(): No polygon " << m_polygonIndex << " found";
      return;
    }
    if (polyCmd->childLayerId() > 0) {
      updatePolygonLayer();
      return;
    }
    qCDebug(logEditor) << "ImageView::createPolygonLayer(): polygon name =" << polyCmd->name();
    EditablePolygon *editablePolygon = polyCmd->model();
    if ( editablePolygon != nullptr ) {
      // Polygon selection can rewind history for preview. Keep later edits
      // before pushing the replacement cut, which would discard the redo tail.
      {
        const QScopedValueRollback<bool> preventPolygonNavigation(m_navigatingPolygonStack, true);
        m_undoStack->setIndex(m_undoStack->count());
      }
      LassoCutCommand *layerCut = createNewLayer(editablePolygon->polygon(),
                                                  QString("%1 Layer").arg(polyCmd->name()));
      if ( layerCut != nullptr ) {
        layerCut->setController(polyCmd);
        editablePolygon->setLayer();
        editablePolygon->setVisible(false);
        polyCmd->setChildLayerId(layerCut->layerId());
        connect(editablePolygon, &EditablePolygon::changed, this, [this, polyCmd](){
          if ( polyCmd->childLayerId() >= 0 )
            emit polygonNeedsUpdate(true);
        });
        emit polygonLayerStateChanged(true, true);
        emit polygonNeedsUpdate(false);
      }
      emit lassoLayerAdded();
    }
  }
}

// Directly updates the pixel content of the existing polygon cut layer to match
// the current (modified) polygon shape.
//
// Strategy: step the undo stack back to the position immediately after the
// LassoCutCommand, modify the source and cut layer images, update the
// LassoCutCommand's stored backup, then re-advance the undo stack to its
// previous tip so that all subsequent commands (MoveLayer, TransformLayer,
// etc.) are re-applied on top of the new content.  No new stack entry is created.
void ImageView::updatePolygonLayer()
{
  qCDebug(logEditor) << "ImageView::updatePolygonLayer(): polygonIndex =" << m_polygonIndex;
  {
    // 1. Find the EditablePolygonCommand for this polygon
    EditablePolygonCommand* polyCmd = ImageView::getPolygonUndoCommand(
        QString("Editable Polygon %1").arg(m_polygonIndex), true);
    if ( !polyCmd || polyCmd->childLayerId() < 0 ) {
      qWarning() << "ImageView::updatePolygonLayer(): polygon or childLayerId not found";
      return;
    }
    EditablePolygon* editablePolygon = polyCmd->model();
    if ( !editablePolygon ) return;

    // 2. Find the cut layer and its LassoCutCommand in the undo stack
    int cutLayerId  = polyCmd->childLayerId();
    LayerItem* srcLayer = baseLayer();
    LayerItem* cutLayer = nullptr;
    for ( Layer* l : m_layers ) {
      LayerItem* li = dynamic_cast<LayerItem*>(l->m_item);
      if ( li && li->id() == cutLayerId ) { cutLayer = li; break; }
    }
    int lassoCmdIdx = -1;
    LassoCutCommand* lassoCmd = nullptr;
    for ( int i = 0; i < m_undoStack->count(); ++i ) {
      auto* lc = const_cast<LassoCutCommand*>(
          dynamic_cast<const LassoCutCommand*>(m_undoStack->command(i)));
      if ( lc && lc->layerId() == cutLayerId ) { lassoCmd = lc; lassoCmdIdx = i; break; }
    }
    if ( !srcLayer || !cutLayer || !lassoCmd || lassoCmdIdx < 0 ) {
      qWarning() << "ImageView::updatePolygonLayer(): cannot find srcLayer/cutLayer/lassoCmd";
      return;
    }

    // 3. Restore the source pixels that were removed by the old cut.
    //    Use originalImage() (raw, pre-LUT) so that the restored and rebuilt images
    //    stay in raw space; applyDisplayAdjustments() will apply the colormap once
    //    at the end. Using image() (LUT-applied) here would corrupt m_originalImage
    //    with double-mapped values when a colormap is active.
    QImage restoredSrc = srcLayer->originalImage().copy();
    const QImage& oldBackup = lassoCmd->backup();
    const QRect&  oldBounds = lassoCmd->rect();
    for ( int y = 0; y < oldBackup.height(); ++y ) {
      for ( int x = 0; x < oldBackup.width(); ++x ) {
        QColor px = oldBackup.pixelColor(x, y);
        if ( px.alpha() > 0 )
          restoredSrc.setPixelColor(oldBounds.x() + x, oldBounds.y() + y, px);
      }
    }

    // 5. Compute new cut using the current polygon shape
    QPolygonF polyF(editablePolygon->polygon());
    if ( polyF.size() < 3 )
      return;
    QRect newBounds = polyF.boundingRect().toAlignedRect();
    // Sample image corners to detect the actual background colour
    // (avoids relying on the static Config flag which may not reflect the real background).
    QColor backgroundColor = Qt::black;
    if ( !restoredSrc.isNull() && restoredSrc.width() >= 2 && restoredSrc.height() >= 2 ) {
        int r = 0, g = 0, b = 0;
        for ( const QPoint& p : { QPoint{0,0}, QPoint{restoredSrc.width()-1,0},
                                   QPoint{0,restoredSrc.height()-1},
                                   QPoint{restoredSrc.width()-1,restoredSrc.height()-1} } ) {
            QColor c(restoredSrc.pixel(p));
            r += c.red(); g += c.green(); b += c.blue();
        }
        backgroundColor = QColor(r/4, g/4, b/4);
    }

    // Rasterise polygon into an alpha mask (255 = inside, 0 = outside).
    // Always use Qt::white as brush so the alpha component (255) is written to
    // the Format_Alpha8 image regardless of the image background mode.
    QImage mask(newBounds.size(), QImage::Format_Alpha8);
    mask.fill(0);
    {
      QPainter pm(&mask);
      pm.setRenderHint(QPainter::Antialiasing);
      pm.setBrush(Qt::white);
      pm.setPen(Qt::NoPen);
      QPolygonF relPoly = polyF;
      for ( int i = 0; i < relPoly.size(); ++i ) relPoly[i] -= newBounds.topLeft();
      pm.drawPolygon(relPoly);
      pm.end();
    }
    if ( m_lassoFeatherRadius > 0 )
      mask = QImageUtils::blurAlphaMask(mask, m_lassoFeatherRadius);

    // Build cut-layer image: polygon pixels only (transparent outside)
    QImage newCutImage(newBounds.size(), QImage::Format_ARGB32_Premultiplied);
    newCutImage.fill(Qt::transparent);
    for ( int y = 0; y < newBounds.height(); ++y ) {
      const uchar* m = mask.constScanLine(y);
      int ypos = newBounds.top() + y;
      for ( int x = 0; x < newBounds.width(); ++x ) {
        if ( m[x] == 0 ) continue;
        QColor c = restoredSrc.pixelColor(newBounds.left() + x, ypos);
        if ( c != backgroundColor )
          newCutImage.setPixelColor(x, y, c);
      }
    }

    // Build new source image: apply the new cut (blank polygon area)
    QImage newSrcImage = restoredSrc.copy();
    for ( int y = 0; y < newBounds.height(); ++y ) {
      const uchar* m = mask.constScanLine(y);
      int ypos = newBounds.top() + y;
      for ( int x = 0; x < newBounds.width(); ++x ) {
        if ( m[x] > 128 )
          newSrcImage.setPixelColor(newBounds.x() + x, ypos, backgroundColor);
      }
    }

    // 6. Apply the new source/cut images.
    //
    // Strategy: step the undo stack back to just after the LassoCutCommand so
    // that all subsequent commands (MoveLayer, TransformLayer, …) are undone,
    // patch source and cut layer in that clean state, then re-advance the stack
    // so those commands re-execute on the new image content.  This is the only
    // way to correctly re-apply baked image transforms (TransformLayerCommand
    // calls setImageTransform which re-bakes the rotation/scale from m_originalImage).
    m_undoStack->setIndex(lassoCmdIdx + 1);   // undo MoveLayer, TransformLayer, …

    // Store raw pixels in m_originalImage so applyDisplayAdjustments() can derive
    // the correct LUT-applied display values. Do NOT use setImage() here — that would
    // bypass the LUT and leave m_originalImage stale, causing the next
    // applyDisplayAdjustments() call to overwrite the update with old values.
    srcLayer->setOriginalImage(newSrcImage);
    srcLayer->update();

    // Update the cut layer image without touching position — subsequent commands
    // will re-apply positions / transforms when setIndex(count()) redoes them.
    // newCutImage is now raw (built from originalImage()), so setOriginalImage is correct.
    cutLayer->setOriginalImage(newCutImage);
    cutLayer->setImage(newCutImage);
    cutLayer->updatePixmap();
    cutLayer->update();
    // If a CageWarpCommand for this layer sits above lassoCmdIdx in the stack,
    // its cage mesh still holds the old source image.  Clear it so that the
    // upcoming setIndex(count()) redo picks up the new pixels instead of the stale cache.
    cutLayer->cageMesh().clearImage();

    // Update the stored backup so that undoing the LassoCutCommand later
    // correctly restores the new cut content.
    // Save old bounds (by value) before updateData() overwrites m_bounds.
    const QRect preDeltaBounds = lassoCmd->rect();
    lassoCmd->updateData(newCutImage, newBounds);

    // If the bounding box shifted, fix the cut layer's position and update all
    // subsequent commands that store absolute scene positions for this layer so
    // that undo/redo navigation does not shift the layer.
    const QPointF posDelta = srcLayer->mapToScene(QPointF(newBounds.topLeft()))
                           - srcLayer->mapToScene(QPointF(preDeltaBounds.topLeft()));
    if ( !posDelta.isNull() ) {
        cutLayer->setPos(srcLayer->mapToScene(QPointF(newBounds.topLeft())));
        for ( int i = lassoCmdIdx + 1; i < m_undoStack->count(); ++i ) {
            const QUndoCommand* base = m_undoStack->command(i);
            if ( auto* mc = const_cast<MoveLayerCommand*>(
                        dynamic_cast<const MoveLayerCommand*>(base)) ) {
                if ( mc->layer() == cutLayer ) mc->shiftPositions(posDelta);
            } else if ( auto* tc = const_cast<TransformLayerCommand*>(
                        dynamic_cast<const TransformLayerCommand*>(base)) ) {
                if ( tc->layer() == cutLayer ) tc->shiftPositions(posDelta);
            }
        }
    }

    // Hide the editable polygon overlay — same as LassoCutCommand::redo() does.
    polyCmd->setVisible(false);

    // Re-advance the stack: this redoes MoveLayer, TransformLayer, … on the new
    // image content, restoring correct positions and re-baking any image transform.
    // Always go to the end of the stack so any operations that were undone by a
    // combobox polygon selection are also re-applied.
    m_undoStack->setIndex(m_undoStack->count());

    // Apply the current colormap/brightness/contrast to all layers now that
    // m_originalImage has been updated with raw pixel data.
    applyDisplayAdjustments();

    // Force a full scene repaint so changes become visible immediately.
    if ( m_scene ) m_scene->update();

    emit polygonNeedsUpdate(false);

    MainWindow* mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow ) mainWindow->updateLayerList();

    IMainSystem::instance()->showMessage(
        QString("Updated %1 layer — new size (%2×%3)")
            .arg(polyCmd->name()).arg(newBounds.width()).arg(newBounds.height()));
  }
}

// finalize polygon drawing
void ImageView::finishPolygonDrawing( LayerItem* layer )
{
  qCDebug(logEditor) << "ImageView::finishPolygonDrawing(): polygonIndex =" << m_polygonIndex << ", nEditablePolygons =" << m_editablePolygons.size();
  {
    if ( !m_activePolygon || m_activePolygon->pointCount() < 3 ) {
        if ( MainWindow *mw = dynamic_cast<MainWindow*>(m_parent) )
            mw->setPolygonActionText(tr("Create new polygon"));
        return;
    }
    QColor color = QColor(255,0,0);
    MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
    if ( mainWindow != nullptr ) {
      mainWindow->setPolygonOperationMode(-2);
      mainWindow->setPolygonActionText(tr("Create new layer from polygon"));
      mainWindow->setMainOperationMode(MainWindow::MainOperationMode::CreatePolygon);
      int index = mainWindow->activePolygon(m_activePolygon->name());
      if ( index >= 0 ) {
        QVector<QColor> colors = defaultMaskColors();
        color = colors[(index+1)%colors.length()];
      }
    }
    setOnlySelectedPolygon(m_activePolygon->name());
    QPolygonF poly = m_activePolygon->polygon();
    if (m_activePolygonItem) {
      scene()->removeItem(m_activePolygonItem);
      m_activePolygonItem->deleteLater();
      m_activePolygonItem = nullptr;
    }
    // delete m_activePolygon;
    m_activePolygon = nullptr;
    EditablePolygonCommand *polyCmd = new EditablePolygonCommand(layer,scene(),poly,QString("Polygon %1").arg(m_polygonIndex)); // m_editablePolygons.size()));
    polyCmd->setColor(color);
    m_undoStack->push(polyCmd);
  }
}

void ImageView::setOnlySelectedPolygon( const QString& name )
{
  qCDebug(logEditor) << "ImageView::setOnlySelectedPolygon(): name =" << name;
  {
     for ( int i = m_undoStack->count() - 1; i >= 0; --i ) {
      const QUndoCommand* cmd = m_undoStack->command(i);
      EditablePolygonCommand *polyCmd = const_cast<EditablePolygonCommand*>(dynamic_cast<const EditablePolygonCommand*>(cmd));
      if ( polyCmd != nullptr ) {
        polyCmd->setSelected(polyCmd->name() == name);
      }
     }
  }
}

void ImageView::setPolygonEnabled( bool enabled )
{ 
  qCDebug(logEditor) << "ImageView::setPolygonEnabled(): npolygons =" << m_editablePolygons.size() << ", enabled =" << enabled;
  {
   LayerItem *layer = baseLayer();
   if ( layer != nullptr ) {
    m_polygonEnabled = enabled;
    if ( m_polygonEnabled ) {
     MainWindow *mainWindow = dynamic_cast<MainWindow*>(m_parent);
     if ( mainWindow == nullptr ) return;
     mainWindow->setPolygonOperationMode(-3);
     int polygonIndex = mainWindow->activePolygon("");
     // check whether index is already in use
     for ( EditablePolygon* polygon : m_editablePolygons ) {
      if ( polygon && polygon->index() == polygonIndex ) {
        mainWindow->showMessage(QString("Polygon %1 already used.").arg(polygonIndex),1);    
        return;
      }
     }
     setActiveLayer(QString("None"));
     QString name = QString("Polygon %1").arg(polygonIndex); // 1+m_editablePolygons.size());
     m_polygonIndex = polygonIndex;
     m_activePolygon = new EditablePolygon("ImageView::setPolygonEnabled()",name);
     connect(m_activePolygon, &EditablePolygon::changed, this, [this, poly = m_activePolygon](){
       if ( poly->index() != m_polygonIndex ) return;
       EditablePolygonCommand* cmd = getPolygonUndoCommand(
           QString("Editable Polygon %1").arg(m_polygonIndex), true);
       if ( cmd && cmd->childLayerId() >= 0 )
         emit polygonNeedsUpdate(true);
     });
     m_editablePolygons.push_back(m_activePolygon);
     m_activePolygonItem = new EditablePolygonItem(m_activePolygon,layer);
     m_activePolygonItem->setColor(QColor(255,0,0));
     m_activePolygonItem->setName(name);
    } else {
     finishPolygonDrawing(layer);
    }
   }
  }
}

int ImageView::pushEditablePolygon( EditablePolygon* editablePolygon )
{
    if ( !editablePolygon ) return 0;
    qCDebug(logEditor) << "ImageView::pushEditablePolygon): name =" << editablePolygon->name();
    for ( int i=0 ; i<m_editablePolygons.size() ; i++ ) {
      if ( m_editablePolygons[i]->name() == editablePolygon->name() ) {
        return -m_editablePolygons.size();
      }
    }
    m_editablePolygons.push_back(editablePolygon);
    connect(editablePolygon, &EditablePolygon::changed, this, [this, poly = editablePolygon](){
      if ( poly->index() != m_polygonIndex ) return;
      EditablePolygonCommand* cmd = getPolygonUndoCommand(
          QString("Editable Polygon %1").arg(m_polygonIndex), true);
      if ( cmd && cmd->childLayerId() >= 0 )
        emit polygonNeedsUpdate(true);
    });
    return m_editablePolygons.size();
}

int ImageView::getNextFreePolygonIndex( void )
{
  QSet<int> indices;
  for ( EditablePolygon* polygon : m_editablePolygons ) {
    indices.insert(polygon->index());
  }
  QSet<int> indexSet(indices.begin(), indices.end());
  for ( int i=1 ; i<=50 ; ++i ) {
    if ( !indexSet.contains(i) ) {
      return i;
    }
  }
  return 0;
}

// ---------------------------- --------------- -----------------------------
// ---------------------------- Perspective free scale ----------------------
// ---------------------------- --------------- -----------------------------
void ImageView::setCageVisible( LayerItem* layer, LayerItem::OperationMode mode, bool isVisible )
{
  qCDebug(logEditor) << "ImageView::setCageVisible(): mode =" << mode << ", visible =" << isVisible;	
  {
    if ( mode == LayerItem::OperationMode::Scale ) {
      if ( m_transformOverlay == nullptr && isVisible == true ) {
        m_transformOverlay = new TransformOverlay(layer,m_undoStack);
        scene()->addItem(m_transformOverlay);
      }
      if ( m_transformOverlay != nullptr ) {
        m_transformOverlay->updateOverlay();
        m_transformOverlay->setVisible(isVisible);
      }
    } else if ( mode == LayerItem::OperationMode::Perspective ) {
      if ( m_perspectiveOverlay != nullptr ) {
        m_perspectiveOverlay->setVisible(isVisible);
      }
    }
  }
}

void ImageView::setOnlyCageVisible( int ident )
{
  qCDebug(logEditor) << "ImageView::setOnlyCageVisible(): ident =" << ident;
  {
   for ( auto* item : m_scene->items(Qt::DescendingOrder) ) {
    auto* layer = dynamic_cast<LayerItem*>(item);
    if ( layer ) {
      bool isVisible = ( layer->id() == ident && layer->operationMode() == LayerItem::OperationMode::CageWarp ) ? true : false ;
      layer->setCageVisible( 10, isVisible);
    }
   }
  }
}

// ---------------------------- --------------- -----------------------------
// ---------------------------- Perspective free scale ----------------------
// ---------------------------- --------------- -----------------------------
void ImageView::setEnableTransformMode( LayerItem* layer )
{
  qCDebug(logEditor) << "ImageView::setEnableTransformMode(): layer =" << (layer != nullptr ? layer->name() : "NULL");
  {
    if ( !scene() || !layer )
      return;
    if ( m_transformOverlay ) {
      scene()->removeItem(m_transformOverlay);
      delete m_transformOverlay;
      m_transformOverlay = nullptr;
    }
    m_transformOverlay = new TransformOverlay(layer,m_undoStack);
    scene()->addItem(m_transformOverlay);
    m_transformOverlay->updateOverlay();
  }
}

void ImageView::disableTransformMode()
{
  qCDebug(logEditor) << "ImageView::disableTransformMode(): Processing...";
  {
    if ( !m_transformOverlay )
      return;
    scene()->removeItem(m_transformOverlay);
    delete m_transformOverlay;
    m_transformOverlay = nullptr;
  }
}

// ---------------------------- --------------- -----------------------------
// ---------------------------- Perspective warp -------------------------
// ---------------------------- --------------- -----------------------------

void ImageView::setEnablePerspectiveWarp( LayerItem* layer )
{
  qCDebug(logEditor) << "ImageView::setEnablePerspectiveWarp(): layer =" << (layer != nullptr ? layer->name() : "NULL");
  {
    if ( !scene() || !layer )
        return;
    if ( m_perspectiveOverlay ) {
        scene()->removeItem(m_perspectiveOverlay);
        delete m_perspectiveOverlay;
        m_perspectiveOverlay = nullptr;
    }
    m_perspectiveOverlay = new PerspectiveOverlay(layer, m_undoStack);
    scene()->addItem(m_perspectiveOverlay);
    // NOT REQUIRED: m_perspectiveOverlay->updateOverlay();
  }
}

void ImageView::disablePerspectiveWarp()
{
    if ( !m_perspectiveOverlay )
        return;
    scene()->removeItem(m_perspectiveOverlay);
    delete m_perspectiveOverlay;
    m_perspectiveOverlay = nullptr;
}

// ---------------------------- --------------- -----------------------------
// ---------------------------- --------------- -----------------------------

void ImageView::setOverlayVisibility( int overlayType, bool isVisible )
{
  qCDebug(logEditor) << "ImageView::setOverlayVisibility(): type =" << overlayType << ", visible =" << isVisible;
  {
    if ( overlayType == 1 && m_transformOverlay != nullptr ) {
      m_transformOverlay->setVisible(isVisible);
    } else if ( overlayType == 2 && m_perspectiveOverlay != nullptr ) {
     m_perspectiveOverlay->setVisible(isVisible);
    }
  }
}
