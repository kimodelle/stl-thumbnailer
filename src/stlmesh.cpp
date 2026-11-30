/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#include "stlmesh.h"

#include <QFile>
#include <QHash>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace
{
// Upper bound on triangles kept in memory. Denser models are simplified by
// merging vertices on a grid, which keeps the surface closed instead of
// punching holes into it.
constexpr int kMaxTriangles = 80000;
constexpr qint64 kBinaryHeaderSize = 84;
constexpr qint64 kBinaryRecordSize = 50;
constexpr qint64 kMaxAsciiBytes = 64 * 1024 * 1024;
constexpr int kReadBatchRecords = 8192;

bool isFinite(const QVector3D &v)
{
    return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z());
}

/// Reads the three vertices that follow the 12-byte normal of a binary record.
bool readVertices(const char *record, QVector3D vertices[3])
{
    float values[9];
    std::memcpy(values, record, sizeof(values));
    for (int i = 0; i < 3; ++i) {
        vertices[i] = QVector3D(values[i * 3], values[i * 3 + 1], values[i * 3 + 2]);
        if (!isFinite(vertices[i]))
            return false;
    }
    return true;
}
}

StlMesh StlMesh::fromFile(const QString &path)
{
    StlMesh mesh;

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return mesh;

    const qint64 fileSize = file.size();
    const QByteArray header = file.read(kBinaryHeaderSize);

    quint32 declaredTriangles = 0;
    if (header.size() == kBinaryHeaderSize)
        std::memcpy(&declaredTriangles, header.constData() + 80, sizeof(declaredTriangles));

    // The exact record size is the reliable binary/ASCII discriminator: binary
    // files may also start with "solid", but their length is always 84 + 50 * n.
    const bool binaryBySize = declaredTriangles > 0
        && kBinaryHeaderSize + qint64(declaredTriangles) * kBinaryRecordSize == fileSize;

    auto loadBinary = [&](quint32 triangleCount) {
        if (triangleCount == 0)
            return;
        file.seek(kBinaryHeaderSize);
        quint32 remaining = triangleCount;
        while (remaining > 0) {
            const int wanted = int(std::min<quint32>(remaining, kReadBatchRecords));
            const QByteArray batch = file.read(qint64(wanted) * kBinaryRecordSize);
            const int records = int(batch.size() / kBinaryRecordSize);
            for (int i = 0; i < records; ++i) {
                QVector3D vertices[3];
                if (readVertices(batch.constData() + qint64(i) * kBinaryRecordSize + 12, vertices))
                    mesh.appendTriangle(vertices[0], vertices[1], vertices[2]);
            }
            if (records < wanted)
                break;
            remaining -= quint32(wanted);
        }
    };

    auto loadAscii = [&]() {
        file.seek(0);
        const QByteArray data = file.read(kMaxAsciiBytes);
        const char *cursor = data.constData();
        const char *const end = cursor + data.size();
        static const QByteArray vertexToken("vertex");

        QVector3D pending[3];
        int pendingCount = 0;
        while (cursor < end) {
            const char *hit = std::search(cursor, end, vertexToken.constData(), vertexToken.constData() + vertexToken.size());
            if (hit == end)
                break;
            cursor = hit + vertexToken.size();

            float values[3];
            bool ok = true;
            for (float &value : values) {
                char *next = nullptr;
                value = std::strtof(cursor, &next);
                if (next == cursor || !std::isfinite(value)) {
                    ok = false;
                    break;
                }
                cursor = next;
            }
            if (!ok)
                continue;

            pending[pendingCount++] = QVector3D(values[0], values[1], values[2]);
            if (pendingCount == 3) {
                mesh.appendTriangle(pending[0], pending[1], pending[2]);
                pendingCount = 0;
            }
        }
    };

    if (binaryBySize) {
        loadBinary(declaredTriangles);
    } else {
        if (header.startsWith("solid"))
            loadAscii();
        // Tolerate binary files whose length does not match the declared count
        // (trailing data, truncated files, headers starting with "solid").
        // Requiring a plausible triangle count keeps arbitrary non-STL data
        // from being read as floats.
        if (mesh.isEmpty() && fileSize > kBinaryHeaderSize) {
            const quint64 available = quint64(fileSize - kBinaryHeaderSize) / kBinaryRecordSize;
            const bool plausible = declaredTriangles > 0
                && quint64(declaredTriangles) <= available + available / 4 + 16;
            if (plausible)
                loadBinary(quint32(std::min<quint64>(declaredTriangles, available)));
        }
    }

    return mesh;
}

void StlMesh::addTriangle(const QVector3D &a, const QVector3D &b, const QVector3D &c)
{
    appendTriangle(a, b, c);
}

void StlMesh::simplify()
{
    for (int pass = 0; pass < 8 && triangleCount() > kMaxTriangles; ++pass)
        decimate();
}

void StlMesh::appendTriangle(const QVector3D &a, const QVector3D &b, const QVector3D &c)
{
    if (!isFinite(a) || !isFinite(b) || !isFinite(c))
        return;

    triangles.append(a);
    triangles.append(b);
    triangles.append(c);

    if (triangleCount() > kMaxTriangles)
        decimate();
}

void StlMesh::decimate()
{
    const int target = std::max(100, kMaxTriangles / 2);
    const int count = triangleCount();

    // Bounding box and surface area of the current mesh.
    QVector3D min(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
    QVector3D max(-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max());
    double area = 0.0;
    for (int i = 0; i + 2 < triangles.size(); i += 3) {
        const QVector3D &a = triangles.at(i);
        const QVector3D &b = triangles.at(i + 1);
        const QVector3D &c = triangles.at(i + 2);
        for (const QVector3D &v : {a, b, c}) {
            min.setX(std::min(min.x(), v.x()));
            min.setY(std::min(min.y(), v.y()));
            min.setZ(std::min(min.z(), v.z()));
            max.setX(std::max(max.x(), v.x()));
            max.setY(std::max(max.y(), v.y()));
            max.setZ(std::max(max.z(), v.z()));
        }
        area += 0.5 * QVector3D::crossProduct(b - a, c - a).length();
    }

    const QVector3D extent = max - min;
    if (extent.x() <= 0.0f && extent.y() <= 0.0f && extent.z() <= 0.0f) {
        // Keep every other triangle as a last resort; the thumbnail is
        // degenerate anyway.
        QVector<QVector3D> kept;
        kept.reserve(((count + 1) / 2) * 3);
        for (int i = 0; i < count; i += 2) {
            kept.append(triangles.at(i * 3));
            kept.append(triangles.at(i * 3 + 1));
            kept.append(triangles.at(i * 3 + 2));
        }
        triangles = std::move(kept);
        return;
    }

    struct Cell {
        QVector3D sum;
        int count;
        QVector3D point() const
        {
            return sum / float(count);
        }
    };

    // For a coarse surface, triangles ≈ area / cellSize², which gives a good
    // first guess for the grid that will hit the target triangle count.
    double cellSize = area > 0.0 ? std::sqrt(area / target) : double(std::max({extent.x(), extent.y(), extent.z()})) / 32.0;
    QVector<QVector3D> simplified;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const double inverse = 1.0 / std::max(cellSize, 1e-12);

        auto cellKey = [&](const QVector3D &v) -> quint64 {
            auto axis = [&](float value, float origin) -> quint64 {
                const double index = (double(value) - double(origin)) * inverse;
                return quint64(std::clamp<int>(int(index), 0, (1 << 20) - 1));
            };
            return (axis(v.x(), min.x()) << 40) | (axis(v.y(), min.y()) << 20) | axis(v.z(), min.z());
        };

        QHash<quint64, Cell> cells;
        cells.reserve(count);
        for (const QVector3D &vertex : triangles) {
            auto it = cells.find(cellKey(vertex));
            if (it == cells.end()) {
                cells.insert(cellKey(vertex), Cell{vertex, 1});
            } else {
                it->sum += vertex;
                ++it->count;
            }
        }

        simplified.clear();
        simplified.reserve(target * 3);
        QVector3D merged[3];
        for (int i = 0; i + 2 < triangles.size(); i += 3) {
            for (int k = 0; k < 3; ++k)
                merged[k] = cells.value(cellKey(triangles.at(i + k))).point();
            // Exactly collapsed triangles cover nothing. The check is exact on
            // purpose: merged vertices are identical or not, so it does not
            // depend on the model's unit scale.
            if (QVector3D::crossProduct(merged[1] - merged[0], merged[2] - merged[0]).lengthSquared() == 0.0f)
                continue;
            simplified.append(merged[0]);
            simplified.append(merged[1]);
            simplified.append(merged[2]);
        }

        if (simplified.size() / 3 <= target)
            break;
        cellSize *= 1.6;
    }

    // Guarantee a real reduction: otherwise the next triangle appended would
    // immediately trigger decimation again.
    if (simplified.size() / 3 > kMaxTriangles * 3 / 4) {
        QVector<QVector3D> strided;
        strided.reserve(simplified.size() / 2);
        for (int i = 0; i < simplified.size() / 3; i += 2) {
            strided.append(simplified.at(i * 3));
            strided.append(simplified.at(i * 3 + 1));
            strided.append(simplified.at(i * 3 + 2));
        }
        simplified = std::move(strided);
    }

    if (simplified.size() >= 3)
        triangles = std::move(simplified);
}
