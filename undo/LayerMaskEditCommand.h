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

#include "AbstractCommand.h"

#include <QSize>

class QImage;

class LayerMaskEditCommand : public AbstractCommand
{
public:
    static LayerMaskEditCommand* create(LayerItem* layer, const QImage& before, const QImage& after);
    static LayerMaskEditCommand* fromJson(const QJsonObject& json, const QList<LayerItem*>& layers);

    AbstractCommand* clone() const override;
    int id() const override { return -1; }
    LayerItem* layer() const override { return m_layer; }
    QString type() const override { return QStringLiteral("LayerMaskEdit"); }
    QJsonObject toJson() const override;
    void undo() override;
    void redo() override;

private:
    struct Run {
        quint32 offset;
        quint32 length;
        quint8 before;
        quint8 after;
    };

    LayerMaskEditCommand(LayerItem* layer, QSize size, QList<Run> runs);
    void apply(bool redo);

    LayerItem* m_layer;
    QSize m_size;
    QList<Run> m_runs;
    bool m_hadImplicitMask = false;
};
