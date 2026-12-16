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

#include "CageControlPointItem.h"
#include "LayerItem.h"

#include "../core/Config.h"
#include "../core/IMainSystem.h"

#include <QGraphicsSceneMouseEvent>
#include <QGraphicsSceneHoverEvent>
#include <QPainter>

CageControlPointItem::CageControlPointItem( LayerItem* layer, int index )
    : QGraphicsRectItem(),
      m_layer(layer), m_index(index)
{
    setZValue(10001);
    setAcceptHoverEvents(true);
    refreshStyle();
}

void CageControlPointItem::refreshStyle()
{
    const int r = EditorStyle::instance().controlPointRadius();
    prepareGeometryChange();
    m_hoverCircleRadius = EditorStyle::instance().cageHoverCircleRadius();
    const int hitRadius = m_hovered ? r * 4 : r;
    setRect(-hitRadius, -hitRadius, hitRadius * 2, hitRadius * 2);
    setBrush(EditorStyle::instance().controlPointColor());
    update();
}

bool CageControlPointItem::sceneEvent(QEvent* event)
{
    if (event->type() == QEvent::UngrabMouse && m_dragging) {
        m_dragging = false;
        update();
    }
    return QGraphicsRectItem::sceneEvent(event);
}

void CageControlPointItem::mousePressEvent( QGraphicsSceneMouseEvent* e )
{
    qCDebug(logEditor) << "CageControlPointItem::mousePressEvent(): index =" << m_index;
    if (!m_layer || m_index < 0 || m_index >= m_layer->cageMesh().pointCount()) {
        e->ignore();
        return;
    }

    m_dragStartScene = m_layer->mapToScene(m_layer->cageMesh().point(m_index));
    m_clickOffsetScene = e->scenePos() - m_dragStartScene;
    m_layer->snapshotCageState();
    m_layer->setCageEditing(true);
    m_dragging = true;
    update();
    if (e->modifiers() & Qt::ControlModifier) {
        m_layer->setOpacity(EditorStyle::instance().layerOverlayOpacity());
        m_layer->setRedOverlay(true);
    }
    e->accept();
}

void CageControlPointItem::mouseMoveEvent( QGraphicsSceneMouseEvent* e )
{
    if (!m_layer || m_index < 0 || m_index >= m_layer->cageMesh().pointCount()) {
        e->ignore();
        return;
    }

    // Keep the grab offset in scene coordinates so rebasing the cage origin
    // during the drag does not change it. Every target includes all mouse motion
    // since the press, independent of how the previous target was snapped.
    m_layer->setCagePoint(m_index, e->scenePos() - m_clickOffsetScene);
    if (auto* ms = IMainSystem::instance()) {
        const QPointF actualPosition = m_layer->mapToScene(m_layer->cageMesh().point(m_index));
        const QPointF displacement = actualPosition - m_dragStartScene;
        ms->showMessage(QString("Layer %1: cage point %2 moved by (%3, %4) px")
            .arg(m_layer->name()).arg(m_index)
            .arg(qRound(displacement.x())).arg(qRound(displacement.y())));
    }
    e->accept();
}

void CageControlPointItem::mouseReleaseEvent( QGraphicsSceneMouseEvent* e )
{
  qCDebug(logEditor) << "CageControlPointItem::mouseReleaseEvent((): Processing...";
  m_dragging = false;
  update();
  {
    if ( m_layer == nullptr ) return;
    if ( !(e->modifiers() & Qt::ControlModifier) ) {
      m_layer->setOpacity(1.0);
      m_layer->setRedOverlay(false);
    }
    m_layer->setCageEditing(false);
    e->accept();
  }
}

QRectF CageControlPointItem::boundingRect() const
{
    const QRectF handle = QGraphicsRectItem::boundingRect();
    if (!m_hovered || m_hoverCircleRadius == 0)
        return handle;
    // Include the circle and its pen without enlarging the drag hit area.
    const qreal extent = m_hoverCircleRadius + 1.0;
    return handle.united(QRectF(-extent, -extent, 2 * extent, 2 * extent));
}

void CageControlPointItem::paint( QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget )
{
    // Suppress painting while keeping Qt's mouse grab and the handle's hit area.
    if (m_dragging && EditorStyle::instance().hideCageControlPointWhileDragging())
        return;

    if ( !m_hovered ) {
        QGraphicsRectItem::paint(painter, option, widget);
        return;
    }
    const int r = EditorStyle::instance().controlPointRadius();
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(pen());
    painter->setBrush(brush());
    painter->drawRect(-r * 2, -r * 2, r * 4, r * 4);
    if (m_hoverCircleRadius > 0) {
        painter->setPen(QPen(QColor(255, 220, 0, 200), 1.5));
        painter->setBrush(Qt::NoBrush);
        painter->drawEllipse(QPointF(0, 0), m_hoverCircleRadius, m_hoverCircleRadius);
    }
    painter->restore();
}

void CageControlPointItem::hoverEnterEvent( QGraphicsSceneHoverEvent* e )
{
    prepareGeometryChange();
    m_hovered = true;
    refreshStyle();
    e->accept();
}

void CageControlPointItem::hoverLeaveEvent( QGraphicsSceneHoverEvent* e )
{
    prepareGeometryChange();
    m_hovered = false;
    refreshStyle();
    e->accept();
}
