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

#include "CagePerspectiveWarp.h"

#include "../layer/CageMesh.h"

#include <QtConcurrentMap>
#include <QPolygonF>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <QTransform>
#include <numeric>
#include <vector>

namespace CagePerspectiveWarp {

const char* interpolationName(QuadInterpolation interpolation)
{
    switch (interpolation) {
    case QuadInterpolation::Nearest: return "nearest";
    case QuadInterpolation::Linear: return "linear";
    case QuadInterpolation::MitchellNetravali: return "bicubic";
    }
    return "linear";
}

std::optional<QuadInterpolation> interpolationFromName(const QString& name)
{
    for (const auto interpolation : {QuadInterpolation::Nearest, QuadInterpolation::Linear,
                                     QuadInterpolation::MitchellNetravali}) {
        if (name.compare(QLatin1String(interpolationName(interpolation)), Qt::CaseInsensitive) == 0)
            return interpolation;
    }
    return std::nullopt;
}

std::array<qreal, 4> mitchellWeights(qreal fraction)
{
    // Mitchell–Netravali with B = C = 1/3.
    const auto kernel = [](qreal distance) {
        if (distance < 1)
            return ((21 * distance - 36) * distance * distance + 16) / 18;
        const qreal remaining = 2 - distance;
        return remaining * remaining * (8 - 7 * distance) / 18;
    };
    return {kernel(1 + fraction), kernel(fraction), kernel(1 - fraction), kernel(2 - fraction)};
}

namespace {

qreal cross(const QPointF& a, const QPointF& b)
{
    return a.x() * b.y() - a.y() * b.x();
}

Patch makePatch(const std::array<QPointF, 4>& dst, int count,
                const std::array<QPointF, 4>& src)
{
    const QPointF u = dst[1] - dst[0];
    const QPointF v = dst[count - 1] - dst[0];
    const QPointF twist = count == 4 ? dst[2] - dst[0] - u - v : QPointF();
    const QPointF sourceU = src[1] - src[0];
    const QPointF sourceV = src[count - 1] - src[0];
    const QPointF sourceTwist = count == 4 ? src[2] - src[0] - sourceU - sourceV : QPointF();
    qreal left = dst[0].x(), right = left, top = dst[0].y(), bottom = top;
    for (int i = 1; i < count; ++i) {
        left = qMin(left, dst[i].x());
        right = qMax(right, dst[i].x());
        top = qMin(top, dst[i].y());
        bottom = qMax(bottom, dst[i].y());
    }
    return {dst, count, src[0], sourceU, sourceV, sourceTwist, u, v, twist,
            cross(u, v), cross(twist, v), std::nullopt,
            QRectF(QPointF(left, top), QPointF(right, bottom))};
}

} // namespace

void addCell(const std::array<QPointF, 4>& dst, const std::array<QPointF, 4>& src,
             QuadModel model, std::vector<Patch>& patches)
{
    const auto area = [&](int a, int b, int c) {
        return cross(dst[b] - dst[a], dst[c] - dst[a]);
    };
    const qreal a = area(0, 1, 2);
    const qreal b = area(0, 2, 3);
    const qreal c = area(0, 1, 3);
    const qreal d = area(1, 2, 3);
    const auto sameWinding = [](qreal first, qreal second) {
        return (first > 0 && second > 0) || (first < 0 && second < 0);
    };
    const bool diagonal02 = sameWinding(a, b);
    const bool diagonal13 = sameWinding(c, d);

    const bool convex = diagonal02 && diagonal13 && sameWinding(a, c);
    if (convex && model == QuadModel::Triangles) {
        const QPointF targetCenter = (dst[0] + dst[1] + dst[2] + dst[3]) / 4.0;
        const QPointF sourceCenter = (src[0] + src[1] + src[2] + src[3]) / 4.0;
        // Anchor the affine triangles at the bilinear cell center so the
        // deformation does not favor either diagonal.
        for (int i = 0; i < 4; ++i) {
            const int next = (i + 1) % 4;
            patches.push_back(makePatch({dst[i], dst[next], targetCenter, {}}, 3,
                                        {src[i], src[next], sourceCenter, {}}));
        }
        return;
    }
    if (convex) {
        auto patch = makePatch(dst, 4, src);
        if (model == QuadModel::BilinearQuads) {
            patches.push_back(patch);
            return;
        }
        QTransform homography;
        const QPolygonF sourceQuad({src[0], src[1], src[2], src[3]});
        const QPolygonF targetQuad({dst[0], dst[1], dst[2], dst[3]});
        if (QTransform::quadToQuad(targetQuad, sourceQuad, homography)) {
            patch.homography = homography;
            patches.push_back(patch);
            return;
        }
    }

    // Use an interior diagonal for the triangle model and for cells without
    // a valid quad inverse. The triangles agree along their shared edge.
    const auto triangle = [&](int i, int j, int k) {
        if (area(i, j, k) != 0)
            patches.push_back(makePatch({dst[i], dst[j], dst[k], {}}, 3,
                                        {src[i], src[j], src[k], {}}));
    };
    if (diagonal13) {
        triangle(0, 1, 3);
        triangle(1, 2, 3);
    } else {
        triangle(0, 1, 2);
        triangle(0, 2, 3);
    }
}

bool contains(const Patch& patch, const QPointF& point)
{
    if (!patch.bounds.contains(point))
        return false;
    for (int i = 0; i < patch.count; ++i) {
        const auto& a = patch.corners[i];
        const auto& b = patch.corners[(i + 1) % patch.count];
        if (cross(b - a, point - a) * patch.area < 0)
            return false;
    }
    return true;
}

QPointF mapToSource(const Patch& patch, const QPointF& point)
{
    const QPointF p = point - patch.corners[0];
    qreal u, v;
    if (patch.twist.isNull()) {
        u = cross(p, patch.axisV) / patch.area;
        v = cross(patch.axisU, p) / patch.area;
    } else {
        // Invert the bilinear target map. Winding selects the stable root.
        const qreal b = patch.area + cross(p, patch.twist);
        const qreal c = cross(p, patch.axisU);
        const qreal det = qMax(qreal(0), b * b - 4 * patch.quadratic * c);
        v = -2 * c / (b + std::copysign(std::sqrt(det), patch.area));
        const QPointF uAxis = patch.axisU + v * patch.twist;
        const QPointF q = p - v * patch.axisV;
        u = QPointF::dotProduct(q, uAxis) / QPointF::dotProduct(uAxis, uAxis);
    }

    QPointF source = patch.sourceOrigin + u * patch.sourceU + v * patch.sourceV
                   + u * v * patch.sourceTwist;
    if (patch.homography && !patch.twist.isNull()) {
        // Adjacent cells share a linear edge parameter. The homography
        // influences the interior while both sides sample the same edge.
        const QPointF projective = patch.homography->map(point);
        const qreal uClamped = qBound(qreal(0), u, qreal(1));
        const qreal vClamped = qBound(qreal(0), v, qreal(1));
        source.rx() += 4 * vClamped * (1 - vClamped) * (projective.x() - source.x());
        source.ry() += 4 * uClamped * (1 - uClamped) * (projective.y() - source.y());
    }
    return source;
}

namespace {

int pixelBoundary(qreal edge, int limit)
{
    return int(std::ceil(qBound(qreal(0), edge - 0.5, qreal(limit))));
}

struct Source {
    const uchar* bits;
    qsizetype stride;
    int width, height;
};

QRgb sample(const Source& src, const QPointF& position, QuadInterpolation interpolation)
{
    if (interpolation == QuadInterpolation::Nearest) {
        const int x = int(qBound(qreal(0), position.x(), qreal(src.width - 1)));
        const int y = int(qBound(qreal(0), position.y(), qreal(src.height - 1)));
        return reinterpret_cast<const QRgb*>(src.bits + y * src.stride)[x];
    }

    const qreal x = qBound(qreal(0), position.x() - 0.5, qreal(src.width - 1));
    const qreal y = qBound(qreal(0), position.y() - 0.5, qreal(src.height - 1));
    const int x0 = int(x), y0 = int(y);
    if (interpolation == QuadInterpolation::MitchellNetravali) {
        const auto weightsX = mitchellWeights(x - x0);
        const auto weightsY = mitchellWeights(y - y0);
        qreal red = 0, green = 0, blue = 0, alpha = 0;
        for (int j = 0; j < 4; ++j) {
            const int py = qBound(0, y0 + j - 1, src.height - 1);
            const auto* row = reinterpret_cast<const QRgb*>(src.bits + py * src.stride);
            for (int i = 0; i < 4; ++i) {
                const int px = qBound(0, x0 + i - 1, src.width - 1);
                const QRgb pixel = row[px];
                const qreal weight = weightsX[i] * weightsY[j];
                red += weight * qRed(pixel);
                green += weight * qGreen(pixel);
                blue += weight * qBlue(pixel);
                alpha += weight * qAlpha(pixel);
            }
        }
        // Keep RGB valid for premultiplied alpha, including kernel overshoot.
        const int a = qBound(0, qRound(alpha), 255);
        return qRgba(qBound(0, qRound(red), a), qBound(0, qRound(green), a),
                     qBound(0, qRound(blue), a), a);
    }

    const int x1 = qMin(x0 + 1, src.width - 1);
    const int y1 = qMin(y0 + 1, src.height - 1);
    const int dx = qRound((x - x0) * 256), dy = qRound((y - y0) * 256);
    const auto* row0 = reinterpret_cast<const QRgb*>(src.bits + y0 * src.stride);
    const auto* row1 = reinterpret_cast<const QRgb*>(src.bits + y1 * src.stride);
    const QRgb a = row0[x0], b = row0[x1], c = row1[x0], d = row1[x1];
    const auto channel = [&](int shift) {
        const int top = (256 - dx) * ((a >> shift) & 255) + dx * ((b >> shift) & 255);
        const int bottom = (256 - dx) * ((c >> shift) & 255) + dx * ((d >> shift) & 255);
        return ((256 - dy) * top + dy * bottom + 32768) >> 16;
    };
    return qRgba(channel(16), channel(8), channel(0), channel(24));
}

void paintRow(const Patch& patch, const Source& src, QRgb* row, int y, int outputWidth,
              QuadInterpolation interpolation)
{
    const qreal scanY = y + 0.5;
    std::array<qreal, 2> crossings{};
    int count = 0;
    for (int i = 0; i < patch.count; ++i) {
        const QPointF& a = patch.corners[i];
        const QPointF& b = patch.corners[(i + 1) % patch.count];
        if ((a.y() <= scanY && scanY < b.y()) || (b.y() <= scanY && scanY < a.y())) {
            if (count == 2)
                return;
            // Use the same directed edge in adjacent cells to round crossings identically.
            const bool ascending = a.y() < b.y();
            const QPointF& low = ascending ? a : b;
            const QPointF& high = ascending ? b : a;
            crossings[count++] = low.x() + (scanY - low.y()) * (high.x() - low.x()) / (high.y() - low.y());
        }
    }
    if (count != 2)
        return;

    const int left = pixelBoundary(qMin(crossings[0], crossings[1]), outputWidth);
    const int right = pixelBoundary(qMax(crossings[0], crossings[1]), outputWidth);
    QPointF p(left + 0.5 - patch.corners[0].x(), scanY - patch.corners[0].y());
    if (patch.twist.isNull() && patch.sourceTwist.isNull()) {
        QPointF point = patch.sourceOrigin + cross(p, patch.axisV) / patch.area * patch.sourceU
                       + cross(patch.axisU, p) / patch.area * patch.sourceV;
        const QPointF step = (patch.axisV.y() * patch.sourceU - patch.axisU.y() * patch.sourceV) / patch.area;
        for (int x = left; x < right; ++x, point += step)
            row[x] = sample(src, point, interpolation);
        return;
    }

    for (int x = left; x < right; ++x)
        row[x] = sample(src, mapToSource(patch, QPointF(x + 0.5, scanY)), interpolation);
}

} // namespace

QSize outputSize(const QRectF& cageBounds)
{
    const qreal width = std::ceil(cageBounds.width());
    const qreal height = std::ceil(cageBounds.height());
    constexpr int limit = std::numeric_limits<int>::max();
    if (!(width > 0 && height > 0 && width < limit && height < limit))
        return {};
    return QSize(int(width), int(height));
}

QImage warpByCage(const QImage& input, const CageMesh& mesh,
                  QuadModel model, QuadInterpolation interpolation)
{
    const int cols = mesh.cols(), rows = mesh.rows();
    const auto& points = mesh.points();
    if (cols < 2 || rows < 2 || points.size() != qsizetype(cols) * rows || input.isNull())
        return {};

    const QRectF bounds = QPolygonF(points).boundingRect();
    const QSize size = outputSize(bounds);
    if (size.isEmpty())
        return {};

    const QImage source = input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QImage result(size, QImage::Format_ARGB32_Premultiplied);
    if (source.isNull() || result.isNull())
        return {};

    const QPointF origin = bounds.topLeft();
    const qreal width = source.width() / qreal(cols - 1);
    const qreal height = source.height() / qreal(rows - 1);
    std::vector<Patch> patches;
    for (int r = 0; r < rows - 1; ++r) {
        for (int c = 0; c < cols - 1; ++c) {
            const int i = r * cols + c;
            addCell({points[i] - origin, points[i + 1] - origin,
                     points[i + cols + 1] - origin, points[i + cols] - origin},
                    {QPointF(c * width, r * height), QPointF((c + 1) * width, r * height),
                     QPointF((c + 1) * width, (r + 1) * height), QPointF(c * width, (r + 1) * height)},
                    model, patches);
        }
    }
    if (patches.empty())
        return {};

    std::vector<std::vector<const Patch*>> scanlines(size.height());
    for (const Patch& patch : patches) {
        qreal top = patch.corners[0].y();
        qreal bottom = top;
        for (int i = 1; i < patch.count; ++i) {
            top = qMin(top, patch.corners[i].y());
            bottom = qMax(bottom, patch.corners[i].y());
        }
        const int end = pixelBoundary(bottom, size.height());
        for (int y = pixelBoundary(top, size.height()); y < end; ++y)
            scanlines[y].push_back(&patch);
    }

    result.fill(Qt::transparent);
    const Source src{source.constBits(), source.bytesPerLine(), source.width(), source.height()};
    uchar* const pixels = result.bits();
    const qsizetype stride = result.bytesPerLine();
    constexpr int blockHeight = 16;
    std::vector<int> blocks((size.height() + blockHeight - 1) / blockHeight);
    std::iota(blocks.begin(), blocks.end(), 0);
    const auto paintBlock = [&](int block) {
        const int first = block * blockHeight;
        const int end = qMin(first + blockHeight, size.height());
        for (int y = first; y < end; ++y) {
            auto* row = reinterpret_cast<QRgb*>(pixels + y * stride);
            for (const Patch* patch : scanlines[y])
                paintRow(*patch, src, row, y, size.width(), interpolation);
        }
    };
    if (qint64(size.width()) * size.height() >= 256 * 1024)
        QtConcurrent::blockingMap(blocks, paintBlock);
    else
        for (int block : blocks)
            paintBlock(block);
    return result;
}

} // namespace CagePerspectiveWarp
