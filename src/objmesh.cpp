/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#include "objmesh.h"

#include "stlmesh.h"

#include <QByteArray>
#include <QFile>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace
{
// A thumbnail needs a fraction of the geometry, so a file larger than this is
// read up to the limit instead of being loaded whole.
constexpr qint64 kMaxObjBytes = 256 * 1024 * 1024;
// Positions are kept for the whole file because faces may refer to any of
// them. Roughly 48 MB at the cap, which no real model comes close to.
constexpr int kMaxVertices = 4000000;

bool isBlank(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
}

/// True if [p, end) starts with \p keyword followed by a separator.
bool startsWith(const char *p, const char *end, const char *keyword)
{
    const size_t length = std::strlen(keyword);
    if (size_t(end - p) < length || std::memcmp(p, keyword, length) != 0)
        return false;
    return p + length == end || isBlank(p[length]);
}

/// Reads \p count floats from [p, end), returning how many were read. Never
/// parses across \p end, which fences one line off from the next.
int readFloats(const char *p, const char *end, float *values, int count)
{
    for (int i = 0; i < count; ++i) {
        while (p < end && isBlank(*p))
            ++p;
        if (p >= end)
            return i;
        char *next = nullptr;
        const float value = std::strtof(p, &next);
        if (next == p || next > end || !std::isfinite(value))
            return i;
        values[i] = value;
        p = next;
    }
    return count;
}

/// True if the file starts like an export from Blender. Its exporter writes
/// `# Blender <version>` in the first lines and uses Y as up by default.
bool hasBlenderHeader(const QByteArray &data)
{
    const QByteArray head = data.left(4096);
    return head.contains("Blender") || head.contains("blender.org");
}

/// Maps a vertex from Y-up onto the Z-up the renderer draws, keeping the front
/// of the model towards the camera: (x, y, z) becomes (x, -z, y).
QVector3D toZUp(const QVector3D &v)
{
    return QVector3D(v.x(), -v.z(), v.y());
}

/// True if the model stands along Y instead of Z.
///
/// OBJ stores no up axis. Blender, the exporter most OBJ files come from, writes
/// Y as up by default, while CAD and 3D-printing tools write Z, as the renderer
/// expects. A model usually rests on the plane of the origin, so the lower
/// bound that sits nearer to zero points at the up axis; when both axes look
/// alike, the Blender header decides.
bool isYUp(const QVector<QVector3D> &vertices, bool blenderHeader)
{
    if (vertices.isEmpty())
        return false;

    QVector3D min = vertices.first();
    QVector3D max = min;
    for (const QVector3D &v : vertices) {
        min.setX(std::min(min.x(), v.x()));
        min.setY(std::min(min.y(), v.y()));
        min.setZ(std::min(min.z(), v.z()));
        max.setX(std::max(max.x(), v.x()));
        max.setY(std::max(max.y(), v.y()));
        max.setZ(std::max(max.z(), v.z()));
    }

    // 1 for an axis whose model touches the zero plane, 0 for one it straddles.
    auto floorScore = [](float low, float extent) {
        return extent > 0.0f ? 1.0 - std::min(1.0, std::abs(double(low)) / double(extent)) : 0.0;
    };
    const double yScore = floorScore(min.y(), max.y() - min.y());
    const double zScore = floorScore(min.z(), max.z() - min.z());

    constexpr double kDecisive = 0.15;
    if (std::abs(yScore - zScore) >= kDecisive)
        return yScore > zScore;
    return blenderHeader;
}

/// Resolves the position indices of one `f` line and fans them into triangles.
void readFace(const char *p, const char *end, const QVector<QVector3D> &vertices, QVector<int> &indices, StlMesh &mesh)
{
    indices.clear();
    while (p < end) {
        while (p < end && isBlank(*p))
            ++p;
        if (p >= end)
            break;

        // One token is "v", "v/vt", "v//vn" or "v/vt/vn"; only the position
        // index in front of the first slash matters here.
        const char *const tokenStart = p;
        while (p < end && !isBlank(*p))
            ++p;

        char *next = nullptr;
        const long index = std::strtol(tokenStart, &next, 10);
        if (next == tokenStart || next > p || index == 0)
            continue;

        // OBJ counts from 1, and a negative index counts back from the vertices
        // read so far.
        const int resolved = index > 0 ? int(index - 1) : int(vertices.size()) + int(index);
        if (resolved >= 0 && resolved < vertices.size())
            indices.append(resolved);
    }

    for (int i = 1; i + 1 < indices.size(); ++i)
        mesh.addTriangle(vertices.at(indices.at(0)), vertices.at(indices.at(i)), vertices.at(indices.at(i + 1)));
}
}

bool appendObjMesh(const QString &path, StlMesh &mesh)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;

    const QByteArray data = file.read(kMaxObjBytes);
    if (data.isEmpty())
        return false;

    QVector<QVector3D> vertices;
    QVector<int> indices;
    const char *cursor = data.constData();
    const char *const end = cursor + data.size();

    while (cursor < end) {
        const char *lineEnd = static_cast<const char *>(std::memchr(cursor, '\n', size_t(end - cursor)));
        if (!lineEnd)
            lineEnd = end;

        const char *p = cursor;
        while (p < lineEnd && isBlank(*p))
            ++p;

        if (startsWith(p, lineEnd, "v")) {
            float values[3];
            if (vertices.size() < kMaxVertices && readFloats(p + 1, lineEnd, values, 3) == 3)
                vertices.append(QVector3D(values[0], values[1], values[2]));
        } else if (startsWith(p, lineEnd, "f")) {
            readFace(p + 1, lineEnd, vertices, indices, mesh);
        }

        cursor = lineEnd < end ? lineEnd + 1 : end;
    }

    if (isYUp(vertices, hasBlenderHeader(data))) {
        for (QVector3D &vertex : mesh.triangles)
            vertex = toZUp(vertex);
    }

    // addTriangle already decimates a dense mesh while loading; this catches
    // the case of a model that is just under the budget.
    mesh.simplify();
    return !mesh.isEmpty();
}
