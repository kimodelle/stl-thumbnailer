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
#include <limits>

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

/// Component \p axis of \p v, with 0 for x, 1 for y and 2 for z.
float component(const QVector3D &v, int axis)
{
    return axis == 0 ? v.x() : axis == 1 ? v.y() : v.z();
}

bool isLetter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/// Reads a comment that names an up axis, such as `# up axis: Y`.
/// Returns 1 for Y up, -1 for Z up, and 0 if the comment names neither.
int axisNamedUp(const QByteArray &comment)
{
    static const char *const markers[] = {"up axis", "upaxis"};
    for (const char *marker : markers) {
        const int at = comment.indexOf(marker);
        if (at < 0)
            continue;
        for (int i = at + int(std::strlen(marker)); i < comment.size(); ++i) {
            const char c = comment.at(i);
            // Only a lone letter is an axis name; skip words like "is".
            const bool lone = i + 1 >= comment.size() || !isLetter(comment.at(i + 1));
            if (lone && c == 'y')
                return 1;
            if (lone && c == 'z')
                return -1;
        }
    }
    return 0;
}

/// The up axis the header comments of \p data name: 1 for Y up, -1 for Z up,
/// and 0 for none. An up-axis note wins over the name of the exporter. Game
/// engines and DCC tools mostly write Y, CAD tools mostly Z.
int declaredUpAxis(const QByteArray &data)
{
    // The exporters the test files showed writing Y as up.
    static const char *const yUpTools[] = {"blender", "milkshape 3d"};
    // The one the test files showed writing Z as up.
    static const char *const zUpTools[] = {"max2obj"};

    // Only comments count; an object or material name could hold anything.
    QList<QByteArray> comments;
    const QList<QByteArray> lines = data.left(4096).toLower().split('\n');
    for (const QByteArray &rawLine : lines) {
        const QByteArray line = rawLine.trimmed();
        if (line.startsWith('#'))
            comments.append(line);
    }

    // An up-axis note says more than the name of the tool that wrote it.
    for (const QByteArray &comment : comments) {
        const int axis = axisNamedUp(comment);
        if (axis != 0)
            return axis > 0;
    }
    for (const QByteArray &comment : comments) {
        for (const char *tool : yUpTools) {
            if (comment.contains(tool))
                return 1;
        }
        for (const char *tool : zUpTools) {
            if (comment.contains(tool))
                return -1;
        }
    }
    return 0;
}

/// How much of the model's footprint the bottom 5% of one axis covers, from 0
/// (a point or a line) to 1 (the whole width and depth). A model that stands
/// on a flat base fills its footprint there; a side of a model does not.
double baseCoverage(const QVector<QVector3D> &vertices, int axis, const QVector3D &min, const QVector3D &max)
{
    const int acrossA = 0;
    const int acrossB = axis == 1 ? 2 : 1;
    const float slabTop = component(min, axis) + 0.05f * (component(max, axis) - component(min, axis));

    float loA = std::numeric_limits<float>::infinity();
    float hiA = -loA;
    float loB = loA;
    float hiB = -loA;
    for (const QVector3D &v : vertices) {
        if (component(v, axis) > slabTop)
            continue;
        const float a = component(v, acrossA);
        const float b = component(v, acrossB);
        loA = std::min(loA, a);
        hiA = std::max(hiA, a);
        loB = std::min(loB, b);
        hiB = std::max(hiB, b);
    }

    const float widthA = component(max, acrossA) - component(min, acrossA);
    const float widthB = component(max, acrossB) - component(min, acrossB);
    if (!(widthA > 0.0f) || !(widthB > 0.0f))
        return 0.0;
    return double((hiA - loA) / widthA) * double((hiB - loB) / widthB);
}

/// Maps a vertex from Y-up onto the Z-up the renderer draws, keeping the front
/// of the model towards the camera: (x, y, z) becomes (x, -z, y).
QVector3D toZUp(const QVector3D &v)
{
    return QVector3D(v.x(), -v.z(), v.y());
}

/// True if the model stands along Y instead of Z.
///
/// OBJ stores no up axis. Game engines and DCC tools mostly write Y as up, while
/// CAD and 3D-printing tools write Z, as the renderer expects. A model usually
/// rests on the plane of the origin, so the lower bound that sits nearer to zero
/// points at the up axis, and that overrules a header that says otherwise. When
/// that is not clear, the header decides: a file that states its axis, or names
/// the tool that wrote it, needs no guess. A headerless file shows its axis in
/// its base instead: the axis whose bottom covers more of the footprint is the
/// one it stands on, which also catches a model that sits centred, away from the
/// origin.
bool isYUp(const QVector<QVector3D> &vertices, int declaredUp)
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

    // 1 for an axis whose lower bound is on the zero plane, 0 for one it
    // straddles.
    auto floorScore = [](float low, float extent) {
        return extent > 0.0f ? 1.0 - std::min(1.0, std::abs(double(low)) / double(extent)) : 0.0;
    };
    const double yScore = floorScore(min.y(), max.y() - min.y());
    const double zScore = floorScore(min.z(), max.z() - min.z());

    // A model usually rests on the plane of the origin, so the lower bound
    // nearer to zero points at the up axis. The margin keeps a near tie, where
    // the bounds say nothing, out of the decision.
    constexpr double kDecisive = 0.15;
    if (std::abs(yScore - zScore) >= kDecisive)
        return yScore > zScore;

    // A file that names its axis says more than its base can.
    if (declaredUp != 0)
        return declaredUp > 0;

    // A headerless file that sits away from the origin, centred or not, shows
    // its axis in its base: the axis whose bottom covers more of the footprint
    // is the one it stands on. Two nearly equal scores come from small numbers
    // that decide nothing, so a near tie stays Z-up. That is also the answer
    // when both bottoms are narrow ends of the model, as when a prop stands on
    // a thin support: such a shape reads the same as a part that lies along Z,
    // so it keeps Z-up.
    constexpr double kBaseMargin = 0.05;
    const double yBase = baseCoverage(vertices, 1, min, max);
    const double zBase = baseCoverage(vertices, 2, min, max);
    return yBase - zBase >= kBaseMargin;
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

    if (isYUp(vertices, declaredUpAxis(data))) {
        for (QVector3D &vertex : mesh.triangles)
            vertex = toZUp(vertex);
    }

    // addTriangle already decimates a dense mesh while loading; this catches
    // the case of a model that is just under the budget.
    mesh.simplify();
    return !mesh.isEmpty();
}
