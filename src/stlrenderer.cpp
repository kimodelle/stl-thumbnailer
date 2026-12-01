/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#include "stlrenderer.h"

#include "stlmesh.h"

#include <QVector3D>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace
{
constexpr float kAmbient = 0.32f;
constexpr qreal kMargin = 0.94; // share of the frame the model may use
constexpr int kMaxRenderSide = 1024;

struct ViewTriangle {
    float x[3];
    float y[3];
    float z[3];
    float shade;
};

QVector3D normalized(const QVector3D &v)
{
    const float length = v.length();
    return length > 0.0f ? v / length : QVector3D();
}

QRgb shadeColor(float amount)
{
    // Neutral steel tone, readable on both light and dark backgrounds.
    const float factor = std::clamp(amount, 0.2f, 1.3f);
    auto channel = [factor](int value) {
        return std::clamp(int(std::lround(value * factor)), 0, 255);
    };
    return qRgba(channel(158), channel(168), channel(182), 255);
}
}

QImage renderStlThumbnail(const StlMesh &mesh, const QSize &size)
{
    if (mesh.isEmpty() || !size.isValid() || size.isEmpty())
        return QImage();

    // Bounding box, used to center and normalize the model.
    QVector3D min(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D max(-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max());
    for (const QVector3D &v : mesh.triangles) {
        min.setX(std::min(min.x(), v.x()));
        min.setY(std::min(min.y(), v.y()));
        min.setZ(std::min(min.z(), v.z()));
        max.setX(std::max(max.x(), v.x()));
        max.setY(std::max(max.y(), v.y()));
        max.setZ(std::max(max.z(), v.z()));
    }
    const QVector3D center = (min + max) * 0.5f;
    const float extent = std::max({max.x() - min.x(), max.y() - min.y(), max.z() - min.z()});
    const float modelScale = extent > 0.0f ? 2.0f / extent : 1.0f;

    // Three-quarter view: the camera sits at (1, -1, 0.9) looking at the
    // origin, with model Z treated as up.
    const QVector3D viewDir = normalized(QVector3D(1.0f, -1.0f, 0.9f));
    const QVector3D right = normalized(QVector3D::crossProduct(QVector3D(0.0f, 0.0f, 1.0f), viewDir));
    const QVector3D up = normalized(QVector3D::crossProduct(viewDir, right));
    const QVector3D light = normalized(QVector3D(-0.4f, 0.55f, 0.8f));

    std::vector<ViewTriangle> triangles;
    triangles.reserve(size_t(mesh.triangleCount()));
    float minX = std::numeric_limits<float>::max();
    float minY = std::numeric_limits<float>::max();
    float maxX = -std::numeric_limits<float>::max();
    float maxY = -std::numeric_limits<float>::max();

    for (int i = 0; i + 2 < mesh.triangles.size(); i += 3) {
        QVector3D view[3];
        for (int k = 0; k < 3; ++k) {
            const QVector3D p = (mesh.triangles.at(i + k) - center) * modelScale;
            view[k] = QVector3D(QVector3D::dotProduct(p, right), QVector3D::dotProduct(p, up), QVector3D::dotProduct(p, viewDir));
        }

        QVector3D normal = QVector3D::crossProduct(view[1] - view[0], view[2] - view[0]);
        const float normalLength = normal.length();
        if (normalLength > 0.0f)
            normal /= normalLength;
        // Faces are not back-face culled: simplification can flip the winding
        // of small triangles, and culling those leaves holes in the surface.
        // The depth buffer hides the back sides of closed models instead.

        ViewTriangle triangle;
        for (int k = 0; k < 3; ++k) {
            triangle.x[k] = view[k].x();
            triangle.y[k] = view[k].y();
            triangle.z[k] = view[k].z();
            minX = std::min(minX, view[k].x());
            minY = std::min(minY, view[k].y());
            maxX = std::max(maxX, view[k].x());
            maxY = std::max(maxY, view[k].y());
        }

        // Shading ignores the winding too, so flipped triangles blend in.
        const float diffuse = std::abs(QVector3D::dotProduct(normal, light));
        // A little fill light on steep faces keeps the silhouette readable.
        triangle.shade = kAmbient + 0.78f * diffuse + 0.1f * (1.0f - std::abs(normal.z()));
        triangles.push_back(triangle);
    }

    if (triangles.empty())
        return QImage();

    const qreal modelWidth = qreal(maxX) - qreal(minX);
    const qreal modelHeight = qreal(maxY) - qreal(minY);
    if (modelWidth <= 0.0 && modelHeight <= 0.0)
        return QImage();

    // Supersample small thumbnails; large requests are rendered as-is.
    const int supersample = std::max(size.width(), size.height()) <= 512 ? 2 : 1;
    const QSize renderSize(std::min(size.width() * supersample, kMaxRenderSide),
                           std::min(size.height() * supersample, kMaxRenderSide));

    const qreal frame = std::min(renderSize.width(), renderSize.height()) * kMargin;
    const qreal fit = std::min(modelWidth > 0.0 ? frame / modelWidth : std::numeric_limits<qreal>::max(),
                               modelHeight > 0.0 ? frame / modelHeight : std::numeric_limits<qreal>::max());

    const qreal halfWidth = renderSize.width() / 2.0;
    const qreal halfHeight = renderSize.height() / 2.0;
    const qreal centerX = (qreal(minX) + qreal(maxX)) / 2.0;
    const qreal centerY = (qreal(minY) + qreal(maxY)) / 2.0;

    QImage image(renderSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);

    const int width = renderSize.width();
    const int height = renderSize.height();
    // Depth buffer: -infinity is the empty background. Larger view-space z is
    // nearer to the camera, so a pixel keeps the largest z that covers it.
    std::vector<float> depth(size_t(width) * size_t(height), -std::numeric_limits<float>::infinity());
    QRgb *bits = reinterpret_cast<QRgb *>(image.bits());
    const qsizetype stride = image.bytesPerLine() / qsizetype(sizeof(QRgb));

    for (const ViewTriangle &triangle : triangles) {
        float px[3];
        float py[3];
        for (int k = 0; k < 3; ++k) {
            px[k] = float(halfWidth + fit * (qreal(triangle.x[k]) - centerX));
            py[k] = float(halfHeight - fit * (qreal(triangle.y[k]) - centerY));
        }

        // Barycentric coverage of the pixel centre. The signed area normalizes
        // both windings, so the test does not depend on triangle orientation.
        const float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
        if (std::abs(area) < 1e-9f)
            continue;

        const int x0 = std::max(0, int(std::floor(std::min({px[0], px[1], px[2]}))));
        const int x1 = std::min(width - 1, int(std::ceil(std::max({px[0], px[1], px[2]}))));
        const int y0 = std::max(0, int(std::floor(std::min({py[0], py[1], py[2]}))));
        const int y1 = std::min(height - 1, int(std::ceil(std::max({py[0], py[1], py[2]}))));
        if (x0 > x1 || y0 > y1)
            continue;

        const QRgb color = shadeColor(triangle.shade);

        for (int y = y0; y <= y1; ++y) {
            const float sampleY = float(y) + 0.5f;
            QRgb *row = bits + y * stride;
            float *depthRow = depth.data() + size_t(y) * size_t(width);
            for (int x = x0; x <= x1; ++x) {
                const float sampleX = float(x) + 0.5f;
                const float w0 = ((px[1] - sampleX) * (py[2] - sampleY) - (px[2] - sampleX) * (py[1] - sampleY)) / area;
                const float w1 = ((px[2] - sampleX) * (py[0] - sampleY) - (px[0] - sampleX) * (py[2] - sampleY)) / area;
                const float w2 = 1.0f - w0 - w1;
                // Inclusive edges: neighbouring triangles both cover the pixels
                // along their shared border, so no seams appear between them.
                if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f)
                    continue;

                const float z = w0 * triangle.z[0] + w1 * triangle.z[1] + w2 * triangle.z[2];
                if (z > depthRow[x]) {
                    depthRow[x] = z;
                    row[x] = color;
                }
            }
        }
    }

    if (renderSize != size)
        image = image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    return image;
}
