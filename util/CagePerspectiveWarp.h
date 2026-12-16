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
*/

#pragma once

#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QTransform>
#include <array>
#include <optional>
#include <vector>
class CageMesh;

namespace CagePerspectiveWarp {

QSize outputSize(const QRectF& cageBounds);

enum class QuadModel { HomographicQuads, BilinearQuads, Triangles };
enum class QuadInterpolation { Nearest, Linear, MitchellNetravali };

const char* interpolationName(QuadInterpolation interpolation);
std::optional<QuadInterpolation> interpolationFromName(const QString& name);
// Weights at offsets -1, 0, 1, 2 from the floor of a sample coordinate.
std::array<qreal, 4> mitchellWeights(qreal fraction);
enum class Backend { Cpu, OpenGLBilinear, OpenGLCatmullRom };

struct RenderSettings {
    QuadModel model;
    QuadInterpolation interpolation;
    Backend backend;
};

struct Patch {
    std::array<QPointF, 4> corners;
    int count;
    QPointF sourceOrigin, sourceU, sourceV, sourceTwist;
    QPointF axisU, axisV, twist;
    qreal area, quadratic;
    std::optional<QTransform> homography;
    QRectF bounds;
};

void addCell(const std::array<QPointF, 4>& target, const std::array<QPointF, 4>& source,
             QuadModel model, std::vector<Patch>& patches);
bool contains(const Patch& patch, const QPointF& point);
QPointF mapToSource(const Patch& patch, const QPointF& point);

QImage warpByCage(const QImage& src, const CageMesh& cageMesh,
                  QuadModel model, QuadInterpolation interpolation);

} // namespace CagePerspectiveWarp
