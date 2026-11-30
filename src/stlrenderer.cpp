/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#include "stlrenderer.h"

#include "stlmesh.h"

#include <QColor>
#include <QPainter>
#include <QPen>
#include <QPolygonF>
#include <QTransform>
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
    QPointF points[3];
    float depth;
    float shade;
};

QVector3D normalized(const QVector3D &v)
{
    const float length = v.length();
    return length > 0.0f ? v / length : QVector3D();
}

QColor shadeColor(float amount)
{
    // Neutral steel tone, readable on both light and dark backgrounds.
    const float factor = std::clamp(amount, 0.2f, 1.3f);
    auto channel = [factor](int value) {
        return std::clamp(int(std::lround(value * factor)), 0, 255);
    };
    return QColor(channel(158), channel(168), channel(182));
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
        // Depth sorting hides the back sides of closed models instead.

        ViewTriangle triangle;
        for (int k = 0; k < 3; ++k) {
            triangle.points[k] = QPointF(view[k].x(), view[k].y());
            minX = std::min(minX, view[k].x());
            minY = std::min(minY, view[k].y());
            maxX = std::max(maxX, view[k].x());
            maxY = std::max(maxY, view[k].y());
        }
        triangle.depth = (view[0].z() + view[1].z() + view[2].z()) / 3.0f;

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

    QTransform transform;
    transform.translate(renderSize.width() / 2.0, renderSize.height() / 2.0);
    transform.scale(fit, -fit);
    transform.translate(-(qreal(minX) + qreal(maxX)) / 2.0, -(qreal(minY) + qreal(maxY)) / 2.0);

    // Painter's algorithm: far triangles first.
    std::sort(triangles.begin(), triangles.end(), [](const ViewTriangle &a, const ViewTriangle &b) {
        return a.depth < b.depth;
    });

    QImage image(renderSize, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter painter(&image);
        // No per-polygon antialiasing: the antialiased edges of neighbouring
        // triangles leave pale seams all over a dense surface. The image is
        // supersampled below, which smooths the silhouette just as well.
        painter.setRenderHint(QPainter::Antialiasing, false);
        QPolygonF polygon;
        for (const ViewTriangle &triangle : triangles) {
            const QColor color = shadeColor(triangle.shade);
            painter.setBrush(color);
            painter.setPen(QPen(color, 0));

            const QPointF a = transform.map(triangle.points[0]);
            const QPointF b = transform.map(triangle.points[1]);
            const QPointF c = transform.map(triangle.points[2]);
            const QPointF centroid = (a + b + c) / 3.0;

            // Grow each triangle by half a pixel so neighbours stay glued
            // together even where the rasterizer rounds their shared edge
            // differently. Overdraw is invisible because the color is opaque.
            auto grown = [&centroid](const QPointF &point) {
                const QPointF delta = point - centroid;
                const qreal length = std::hypot(delta.x(), delta.y());
                return length > 0.0 ? point + delta / length * 0.6 : point;
            };

            polygon.clear();
            polygon << grown(a) << grown(b) << grown(c);
            painter.drawPolygon(polygon);
        }
    }

    if (renderSize != size)
        image = image.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);

    return image;
}
