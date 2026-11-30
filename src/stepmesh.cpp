/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT

    Minimal STEP (ISO 10303-21) geometry reader.

    A STEP file describes a solid as a set of faces, each carried by an
    analytic surface and bounded by loops of edge curves. A thumbnail only
    needs the visible surface, so this reader

      1. parses the entity table of the DATA section,
      2. samples the boundary curves of every face (lines, conics and
         B-splines, including the rational B-splines some exporters emit),
      3. maps those loops into the parameter space of the supporting surface,
         unwrapping the periodic parameters of cylinders, cones, spheres and
         tori,
      4. triangulates the loops there, holes included, and
      5. evaluates the surface on the resulting vertices, subdividing until
         the facets are small enough for a smooth silhouette.

    Faces on surface types this reader does not model (B-spline patches,
    surfaces of revolution, offsets, ...) are filled with the polygon spanned
    by their boundary, which keeps the silhouette right without guessing the
    interior.
*/

#include "stepmesh.h"

#include "stlmesh.h"

#include <QFile>
#include <QHash>
#include <QMatrix4x4>
#include <QPointF>
#include <QSet>
#include <QVector3D>
#include <QVector4D>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <limits>
#include <utility>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

constexpr qint64 kMaxFileBytes = 96LL * 1024 * 1024;
// Triangle budget for the whole model. Staying below the simplification
// threshold of the mesh keeps the tessellation regular: merging vertices on a
// grid (what simplification does) turns a finely sampled cylinder into long
// slivers.
constexpr int kTessellationBudget = 60000;
constexpr int kMaxFaceVertices = 40000;
// Curves are sampled at roughly this angular step.
constexpr double kArcStep = kPi / 16.0;
constexpr int kMaxCurvePoints = 128;

// ---------------------------------------------------------------------------
// ISO 10303-21 data model
// ---------------------------------------------------------------------------

struct Value
{
    enum Kind {
        Unset, // $, * or an unsupported token
        Number,
        String,
        Enum, // .T., .PLANE_ANGLE_UNIT.
        Reference,
        List,
        Typed, // LENGTH_MEASURE(1.0), PARAMETER_VALUE(0.5), ...
    };

    Kind kind = Unset;
    double number = 0.0;
    int reference = 0;
    QByteArray text;
    std::vector<Value> items;
};

struct Part
{
    QByteArray name;
    std::vector<Value> args;
};

/// One instance from the DATA section. Most instances have a single part;
/// exporters also emit complex instances such as
/// `( BOUNDED_CURVE() B_SPLINE_CURVE(...) RATIONAL_B_SPLINE_CURVE(...) )`.
struct Entity
{
    std::vector<Part> parts;
};

// ---------------------------------------------------------------------------
// Value helpers
// ---------------------------------------------------------------------------

double asNumber(const Value &value)
{
    switch (value.kind) {
    case Value::Number:
        return value.number;
    case Value::Typed:
        return value.items.empty() ? 0.0 : asNumber(value.items.front());
    default:
        return 0.0;
    }
}

bool asBool(const Value &value, bool fallback)
{
    if (value.kind == Value::Enum)
        return value.text == "T" || value.text == "TRUE";
    if (value.kind == Value::Typed && !value.items.empty())
        return asBool(value.items.front(), fallback);
    return fallback;
}

std::vector<double> numbersOf(const Value *list)
{
    std::vector<double> values;
    if (!list || list->kind != Value::List)
        return values;
    values.reserve(list->items.size());
    for (const Value &item : list->items)
        values.push_back(asNumber(item));
    return values;
}

std::vector<int> refsOf(const Value *list)
{
    std::vector<int> references;
    if (!list || list->kind != Value::List)
        return references;
    references.reserve(list->items.size());
    for (const Value &item : list->items) {
        if (item.kind == Value::Reference)
            references.push_back(item.reference);
    }
    return references;
}

// ---------------------------------------------------------------------------
// Geometry primitives
// ---------------------------------------------------------------------------

struct Frame
{
    QVector3D origin;
    QVector3D x{1.0f, 0.0f, 0.0f};
    QVector3D y{0.0f, 1.0f, 0.0f};
    QVector3D z{0.0f, 0.0f, 1.0f};
};

struct Surface
{
    enum Kind {
        Plane,
        Cylinder,
        Cone,
        Sphere,
        Torus,
        /// Unknown surface type: the face is filled with its boundary polygon.
        Fallback,
    };

    Kind kind = Fallback;
    Frame frame;
    double radius = 0.0; // cylinder and sphere radius, torus minor radius
    double major = 0.0; // torus major radius
    double angle = 0.0; // cone semi-angle

    bool periodic() const
    {
        return kind == Cylinder || kind == Cone || kind == Sphere || kind == Torus;
    }

    bool curved() const
    {
        return kind != Plane && kind != Fallback;
    }

    /// Maps a point on the surface to its (u, v) parameters.
    QPointF toParam(const QVector3D &point) const
    {
        const QVector3D local = point - frame.origin;
        const double u = std::atan2(double(QVector3D::dotProduct(local, frame.y)),
                                    double(QVector3D::dotProduct(local, frame.x)));
        switch (kind) {
        case Cylinder:
        case Cone:
            return QPointF(u, double(QVector3D::dotProduct(local, frame.z)));
        case Sphere: {
            const double length = local.length();
            const double v = length > 0.0
                ? std::asin(std::clamp(double(local.z()) / length, -1.0, 1.0))
                : 0.0;
            return QPointF(u, v);
        }
        case Torus: {
            const double radial = std::hypot(double(QVector3D::dotProduct(local, frame.x)),
                                             double(QVector3D::dotProduct(local, frame.y)))
                - major;
            return QPointF(u, std::atan2(double(local.z()), radial));
        }
        default:
            return QPointF(QVector3D::dotProduct(local, frame.x),
                           QVector3D::dotProduct(local, frame.y));
        }
    }

    /// Evaluates the analytic surface at (u, v).
    QVector3D eval(const QPointF &param) const
    {
        const double u = param.x();
        const double v = param.y();
        const float cu = float(std::cos(u));
        const float su = float(std::sin(u));
        switch (kind) {
        case Cylinder:
            return frame.origin + (frame.x * cu + frame.y * su) * float(radius) + frame.z * float(v);
        case Cone: {
            const double local = radius + v * std::tan(angle);
            return frame.origin + (frame.x * cu + frame.y * su) * float(local) + frame.z * float(v);
        }
        case Sphere: {
            const float cv = float(std::cos(v));
            return frame.origin
                + (frame.x * cu + frame.y * su) * float(radius * double(cv))
                + frame.z * float(radius * std::sin(v));
        }
        case Torus: {
            const double radial = major + radius * std::cos(v);
            return frame.origin + (frame.x * cu + frame.y * su) * float(radial)
                + frame.z * float(radius * std::sin(v));
        }
        default:
            return frame.origin + frame.x * float(u) + frame.y * float(v);
        }
    }
};

struct Spline
{
    int degree = 0;
    std::vector<QVector3D> positions;
    std::vector<double> weights; // empty for non-rational curves
    std::vector<double> knots;
};

QMatrix4x4 frameMatrix(const Frame &frame)
{
    QMatrix4x4 matrix;
    matrix.setColumn(0, QVector4D(frame.x, 0.0f));
    matrix.setColumn(1, QVector4D(frame.y, 0.0f));
    matrix.setColumn(2, QVector4D(frame.z, 0.0f));
    matrix.setColumn(3, QVector4D(frame.origin, 1.0f));
    return matrix;
}

/// One face placed in model space. Assemblies place the same face several
/// times, each with its own transform.
struct FaceInstance
{
    int face = 0;
    QMatrix4x4 transform;
};

// ---------------------------------------------------------------------------
// Polygon triangulation
// ---------------------------------------------------------------------------

/// Triangulates the domain spanned by \p rings inside the (u, v) plane.
///
/// The plane is cut into vertical slabs at every vertex's u coordinate and each
/// slab is filled between its boundary crossings, following the even-odd rule.
/// That handles concave outlines and any number of holes without merging them
/// into the outer ring, a step that is fragile exactly where a hole is tangent
/// to the boundary. \p addPoint creates a vertex, so the caller can evaluate
/// the supporting surface on it.
void triangulateDomain(const std::vector<std::vector<int>> &rings,
                       std::vector<QPointF> points,
                       const std::function<int(const QPointF &)> &addPoint,
                       std::vector<std::array<int, 3>> &triangles)
{
    if (rings.empty() || points.empty())
        return;

    struct Edge
    {
        int a = 0;
        int b = 0;
    };

    std::vector<Edge> edges;
    std::vector<double> cuts;
    for (const std::vector<int> &ring : rings) {
        for (size_t i = 0; i < ring.size(); ++i) {
            const int a = ring[i];
            const int b = ring[(i + 1) % ring.size()];
            cuts.push_back(points[size_t(a)].x());
            if (points[size_t(a)].x() != points[size_t(b)].x())
                edges.push_back({a, b});
        }
    }

    if (edges.empty())
        return;

    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    if (cuts.size() < 2)
        return;

    const auto yAt = [&points](const Edge &edge, double x) {
        const QPointF &a = points[size_t(edge.a)];
        const QPointF &b = points[size_t(edge.b)];
        const double t = (x - a.x()) / (b.x() - a.x());
        return a.y() + t * (b.y() - a.y());
    };

    struct Crossing
    {
        double y = 0.0;
        int edge = 0;
    };
    std::vector<Crossing> crossings;

    for (size_t slab = 0; slab + 1 < cuts.size(); ++slab) {
        const double left = cuts[slab];
        const double right = cuts[slab + 1];
        if (!(right > left))
            continue;

        // No vertex lies strictly inside a slab, so every edge crossing the
        // middle of the slab spans it from side to side.
        const double middle = 0.5 * (left + right);
        crossings.clear();
        for (size_t e = 0; e < edges.size(); ++e) {
            const QPointF &a = points[size_t(edges[e].a)];
            const QPointF &b = points[size_t(edges[e].b)];
            const double low = std::min(a.x(), b.x());
            const double high = std::max(a.x(), b.x());
            if (middle > low && middle < high)
                crossings.push_back({yAt(edges[e], middle), int(e)});
        }
        if (crossings.size() < 2)
            continue;

        std::sort(crossings.begin(), crossings.end(), [](const Crossing &first, const Crossing &second) {
            return first.y < second.y;
        });

        // Even-odd pairing: the first interval is inside the face, the next one
        // is a hole, and so on.
        for (size_t c = 0; c + 1 < crossings.size(); c += 2) {
            const Edge &low = edges[size_t(crossings[c].edge)];
            const Edge &high = edges[size_t(crossings[c + 1].edge)];

            const double lowLeft = yAt(low, left);
            const double lowRight = yAt(low, right);
            const double highLeft = yAt(high, left);
            const double highRight = yAt(high, right);
            if (lowLeft >= highLeft && lowRight >= highRight)
                continue;

            const int bottomLeft = addPoint(QPointF(left, lowLeft));
            const int bottomRight = addPoint(QPointF(right, lowRight));
            const int topRight = addPoint(QPointF(right, highRight));
            const int topLeft = addPoint(QPointF(left, highLeft));

            triangles.push_back({bottomLeft, bottomRight, topRight});
            triangles.push_back({bottomLeft, topRight, topLeft});
        }
    }
}

/// Splits every triangle whose longest 3D edge exceeds \p maxEdge, evaluating
/// the surface at the new vertices.
void refineCurvedSurface(const Surface &surface,
                         std::vector<QVector3D> &positions,
                         std::vector<QPointF> &params,
                         std::vector<std::array<int, 3>> &triangles,
                         double maxEdge)
{
    for (int pass = 0; pass < 6; ++pass) {
        bool split = false;
        std::vector<std::array<int, 3>> refined;
        refined.reserve(triangles.size() * 4);
        QHash<quint64, int> midpoints;

        for (const std::array<int, 3> &triangle : triangles) {
            double longest = 0.0;
            for (int i = 0; i < 3; ++i) {
                longest = std::max(longest,
                                   double((positions[size_t(triangle[i])]
                                           - positions[size_t(triangle[(i + 1) % 3])])
                                              .length()));
            }
            if (longest <= maxEdge || int(positions.size()) >= kMaxFaceVertices) {
                refined.push_back(triangle);
                continue;
            }

            split = true;
            int middle[3];
            for (int i = 0; i < 3; ++i) {
                int a = triangle[i];
                int b = triangle[(i + 1) % 3];
                if (a > b)
                    std::swap(a, b);
                const quint64 key = (quint64(quint32(a)) << 32) | quint32(b);
                const auto cached = midpoints.constFind(key);
                if (cached == midpoints.constEnd()) {
                    const QPointF param = (params[size_t(triangle[i])]
                                           + params[size_t(triangle[(i + 1) % 3])])
                        / 2.0;
                    const int index = int(positions.size());
                    positions.push_back(surface.eval(param));
                    params.push_back(param);
                    midpoints.insert(key, index);
                    middle[i] = index;
                } else {
                    middle[i] = cached.value();
                }
            }

            refined.push_back({triangle[0], middle[0], middle[2]});
            refined.push_back({middle[0], triangle[1], middle[1]});
            refined.push_back({middle[2], middle[1], triangle[2]});
            refined.push_back({middle[0], middle[1], middle[2]});
        }

        triangles = std::move(refined);
        if (!split)
            break;
    }
}

// ---------------------------------------------------------------------------
// STEP reader
// ---------------------------------------------------------------------------

struct FaceData
{
    Surface surface;
    std::vector<std::vector<QVector3D>> loops; // loops.front() is the outer one
};

class StepReader
{
public:
    bool load(const QByteArray &data);
    bool appendMeshes(StlMesh &mesh) const;

private:
    // --- parsing -----------------------------------------------------------
    bool parseEntity();
    bool parseTyped(Part &part);
    bool parseValueList(std::vector<Value> &items);
    bool parseValue(Value &value);
    bool parseString(QByteArray &text);
    bool parseEnum(QByteArray &text);
    void skipSpace();
    void skipString();
    void skipComment();
    char peek() const;
    static bool isIdentifier(char c);

    // --- entity access -----------------------------------------------------
    const Entity *at(int reference) const;
    static const Part *findPart(const Entity *entity, const char *name);
    static const Part *firstPart(const Entity *entity);
    static const Value *arg(const std::vector<Value> &args, int index);
    static double numberAt(const std::vector<Value> &args, int index, double fallback);
    static int refAt(const std::vector<Value> &args, int index);
    static bool boolAt(const std::vector<Value> &args, int index, bool fallback);

    QVector3D pointAt(int reference) const;
    QVector3D vertexPoint(int reference) const;
    QVector3D directionAt(int reference) const;
    Frame readFrame(int reference) const;

    // --- geometry ----------------------------------------------------------
    Surface readSurface(int reference) const;
    std::vector<QVector3D> sampleCurve(int reference,
                                       const QVector3D &start,
                                       const QVector3D &end,
                                       bool forward) const;
    std::vector<QVector3D> sampleConic(const Entity *entity,
                                       const QVector3D &start,
                                       const QVector3D &end,
                                       bool forward) const;
    std::vector<QVector3D> sampleSpline(const Entity *entity,
                                        const QVector3D &start,
                                        const QVector3D &end) const;
    bool readSpline(const Entity *entity, Spline &spline) const;
    QVector3D evalSpline(const Spline &spline, double u) const;

    std::vector<QVector3D> sampleEdge(int reference) const;
    bool sampleLoop(int reference, std::vector<QVector3D> &points) const;
    bool sampleBounds(const Value *bounds,
                      std::vector<std::vector<QVector3D>> &loops,
                      int &outerIndex) const;

    bool buildFace(int reference, FaceData &face) const;
    void shellFaces(int reference, std::vector<int> &faces) const;
    void representationItems(int reference,
                             std::vector<int> &faces,
                             std::vector<int> &mappedItems) const;
    QMatrix4x4 readTransform(int reference) const;
    void collectFaces(std::vector<FaceData> &faces) const;
    void appendFace(StlMesh &mesh, const FaceData &face, double maxEdge) const;

    QHash<int, Entity> m_entities;
    const char *m_cursor = nullptr;
    const char *m_end = nullptr;
};

// ---------------------------------------------------------------------------
// Parsing
// ---------------------------------------------------------------------------

bool StepReader::isIdentifier(char c)
{
    const unsigned char uc = static_cast<unsigned char>(c);
    return std::isalnum(uc) != 0 || c == '_';
}

char StepReader::peek() const
{
    return m_cursor < m_end ? *m_cursor : '\0';
}

void StepReader::skipSpace()
{
    while (m_cursor < m_end) {
        const char c = *m_cursor;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ++m_cursor;
            continue;
        }
        if (c == '/' && m_cursor + 1 < m_end && m_cursor[1] == '*') {
            skipComment();
            continue;
        }
        break;
    }
}

void StepReader::skipComment()
{
    m_cursor += 2;
    while (m_cursor + 1 < m_end && !(m_cursor[0] == '*' && m_cursor[1] == '/'))
        ++m_cursor;
    m_cursor = std::min(m_cursor + 2, m_end);
}

void StepReader::skipString()
{
    const char quote = *m_cursor++;
    while (m_cursor < m_end) {
        if (*m_cursor == quote) {
            ++m_cursor;
            if (m_cursor < m_end && *m_cursor == quote) {
                ++m_cursor;
                continue;
            }
            return;
        }
        ++m_cursor;
    }
}

bool StepReader::parseString(QByteArray &text)
{
    const char quote = *m_cursor++;
    text.clear();
    while (m_cursor < m_end) {
        const char c = *m_cursor++;
        if (c == quote) {
            if (m_cursor < m_end && *m_cursor == quote) {
                text.append(quote);
                ++m_cursor;
                continue;
            }
            return true;
        }
        if (c != '\\') {
            text.append(c);
            continue;
        }

        // ISO 10303-21 string escapes. Only the encodings that appear in names
        // matter here, the rest is passed through unchanged.
        if (m_cursor + 5 < m_end && std::strncmp(m_cursor, "X2\\", 3) == 0) {
            m_cursor += 3;
            while (m_cursor + 3 < m_end && std::strncmp(m_cursor, "\\X0\\", 4) != 0) {
                const QByteArray hex(m_cursor, 4);
                bool ok = false;
                const uint unit = hex.toUInt(&ok, 16);
                if (ok) {
                    const QChar character{ushort(unit)};
                    text.append(QString(&character, 1).toUtf8());
                }
                m_cursor += 4;
            }
            if (m_cursor + 3 < m_end)
                m_cursor += 4;
        } else if (m_cursor + 2 < m_end && m_cursor[0] == 'X' && m_cursor[1] == '\\') {
            const QByteArray hex(m_cursor + 2, 2);
            bool ok = false;
            const uint byte = hex.toUInt(&ok, 16);
            if (ok)
                text.append(char(byte));
            m_cursor += 4;
        } else if (m_cursor < m_end) {
            text.append(*m_cursor++);
        }
    }
    return false;
}

bool StepReader::parseEnum(QByteArray &text)
{
    ++m_cursor; // leading dot
    const char *start = m_cursor;
    while (m_cursor < m_end && *m_cursor != '.')
        ++m_cursor;
    if (m_cursor >= m_end)
        return false;
    text = QByteArray(start, int(m_cursor - start));
    ++m_cursor; // trailing dot
    return true;
}

bool StepReader::parseValue(Value &value)
{
    skipSpace();
    const char c = peek();

    if (c == '\'' || c == '"') {
        value.kind = Value::String;
        return parseString(value.text);
    }
    if (c == '#') {
        ++m_cursor;
        char *end = nullptr;
        const long reference = std::strtol(m_cursor, &end, 10);
        if (end == m_cursor)
            return false;
        m_cursor = end;
        value.kind = Value::Reference;
        value.reference = int(reference);
        return true;
    }
    if (c == '(') {
        ++m_cursor;
        value.kind = Value::List;
        return parseValueList(value.items);
    }
    if (c == '$' || c == '*') {
        ++m_cursor;
        value.kind = Value::Unset;
        return true;
    }
    if (std::isalpha(static_cast<unsigned char>(c)) != 0 || c == '_') {
        // Typed parameter, for example LENGTH_MEASURE(1.0). Digits are not
        // identifiers: 0., 1.E0 and friends are plain numbers.
        const char *start = m_cursor;
        while (m_cursor < m_end && isIdentifier(*m_cursor))
            ++m_cursor;
        value.kind = Value::Typed;
        value.text = QByteArray(start, int(m_cursor - start));
        skipSpace();
        if (peek() != '(')
            return true;
        ++m_cursor;
        return parseValueList(value.items);
    }
    if (c == '.' && m_cursor + 1 < m_end
        && std::isalpha(static_cast<unsigned char>(m_cursor[1])) != 0) {
        value.kind = Value::Enum;
        return parseEnum(value.text);
    }

    char *end = nullptr;
    const double number = std::strtod(m_cursor, &end);
    if (end == m_cursor)
        return false;
    m_cursor = end;
    value.kind = Value::Number;
    value.number = number;
    return true;
}

bool StepReader::parseValueList(std::vector<Value> &items)
{
    while (true) {
        skipSpace();
        if (peek() == ')') {
            ++m_cursor;
            return true;
        }
        if (m_cursor >= m_end)
            return false;

        Value value;
        if (!parseValue(value))
            return false;
        items.push_back(std::move(value));

        skipSpace();
        if (peek() == ',') {
            ++m_cursor;
            continue;
        }
        if (peek() == ')') {
            ++m_cursor;
            return true;
        }
        return false;
    }
}

bool StepReader::parseTyped(Part &part)
{
    const char *start = m_cursor;
    while (m_cursor < m_end && isIdentifier(*m_cursor))
        ++m_cursor;
    if (m_cursor == start)
        return false;
    part.name = QByteArray(start, int(m_cursor - start));
    skipSpace();
    if (peek() != '(')
        return false;
    ++m_cursor;
    return parseValueList(part.args);
}

bool StepReader::parseEntity()
{
    ++m_cursor; // '#'
    char *end = nullptr;
    const long reference = std::strtol(m_cursor, &end, 10);
    if (end == m_cursor)
        return false;
    m_cursor = end;
    skipSpace();
    if (peek() != '=')
        return false;
    ++m_cursor;
    skipSpace();

    Entity entity;
    if (peek() == '(') {
        ++m_cursor;
        while (true) {
            skipSpace();
            if (peek() == ')') {
                ++m_cursor;
                break;
            }
            if (m_cursor >= m_end)
                return false;
            Part part;
            if (!parseTyped(part))
                return false;
            entity.parts.push_back(std::move(part));
        }
    } else {
        Part part;
        if (!parseTyped(part))
            return false;
        entity.parts.push_back(std::move(part));
    }

    skipSpace();
    if (peek() == ';')
        ++m_cursor;

    if (!entity.parts.empty())
        m_entities.insert(int(reference), std::move(entity));
    return true;
}

bool StepReader::load(const QByteArray &data)
{
    m_cursor = data.constData();
    m_end = m_cursor + data.size();

    while (m_cursor < m_end) {
        const char c = *m_cursor;
        if (c == '\'' || c == '"') {
            skipString();
            continue;
        }
        if (c == '/' && m_cursor + 1 < m_end && m_cursor[1] == '*') {
            skipComment();
            continue;
        }
        if (c == '#') {
            if (!parseEntity())
                return false;
            continue;
        }
        ++m_cursor;
    }

    return !m_entities.isEmpty();
}

// ---------------------------------------------------------------------------
// Entity access
// ---------------------------------------------------------------------------

const Entity *StepReader::at(int reference) const
{
    const auto it = m_entities.constFind(reference);
    return it == m_entities.constEnd() ? nullptr : &it.value();
}

const Part *StepReader::findPart(const Entity *entity, const char *name)
{
    if (!entity)
        return nullptr;
    for (const Part &part : entity->parts) {
        if (part.name == name)
            return &part;
    }
    return nullptr;
}

const Part *StepReader::firstPart(const Entity *entity)
{
    if (!entity || entity->parts.empty())
        return nullptr;
    return &entity->parts.front();
}

const Value *StepReader::arg(const std::vector<Value> &args, int index)
{
    if (index < 0 || index >= int(args.size()))
        return nullptr;
    return &args[size_t(index)];
}

double StepReader::numberAt(const std::vector<Value> &args, int index, double fallback)
{
    const Value *value = arg(args, index);
    return value ? asNumber(*value) : fallback;
}

int StepReader::refAt(const std::vector<Value> &args, int index)
{
    const Value *value = arg(args, index);
    return value && value->kind == Value::Reference ? value->reference : 0;
}

bool StepReader::boolAt(const std::vector<Value> &args, int index, bool fallback)
{
    const Value *value = arg(args, index);
    return value ? asBool(*value, fallback) : fallback;
}

QVector3D StepReader::pointAt(int reference) const
{
    const Entity *entity = at(reference);
    const Part *part = findPart(entity, "CARTESIAN_POINT");
    if (!part)
        return QVector3D();

    const Value *coordinates = arg(part->args, 1);
    if (!coordinates || coordinates->kind != Value::List)
        return QVector3D();

    double values[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < 3 && i < coordinates->items.size(); ++i)
        values[i] = asNumber(coordinates->items[i]);
    return QVector3D(float(values[0]), float(values[1]), float(values[2]));
}

QVector3D StepReader::vertexPoint(int reference) const
{
    const Entity *entity = at(reference);
    if (!entity)
        return QVector3D();

    if (const Part *vertex = findPart(entity, "VERTEX_POINT"))
        return pointAt(refAt(vertex->args, 1));
    return pointAt(reference);
}

QVector3D StepReader::directionAt(int reference) const
{
    const Entity *entity = at(reference);
    if (!entity)
        return QVector3D();

    if (const Part *vector = findPart(entity, "VECTOR")) {
        const QVector3D direction = directionAt(refAt(vector->args, 1));
        return direction * float(numberAt(vector->args, 2, 1.0));
    }

    const Part *part = findPart(entity, "DIRECTION");
    if (!part)
        return QVector3D();

    const Value *coordinates = arg(part->args, 1);
    if (!coordinates || coordinates->kind != Value::List)
        return QVector3D();

    double values[3] = {0.0, 0.0, 0.0};
    for (size_t i = 0; i < 3 && i < coordinates->items.size(); ++i)
        values[i] = asNumber(coordinates->items[i]);
    return QVector3D(float(values[0]), float(values[1]), float(values[2]));
}

Frame StepReader::readFrame(int reference) const
{
    Frame frame;
    const Entity *entity = at(reference);
    if (!entity)
        return frame;

    const Part *placement = findPart(entity, "AXIS2_PLACEMENT_3D");
    if (!placement)
        return frame;

    frame.origin = pointAt(refAt(placement->args, 1));

    QVector3D z = directionAt(refAt(placement->args, 2));
    if (z.lengthSquared() < 1e-12f)
        z = QVector3D(0.0f, 0.0f, 1.0f);
    z.normalize();

    QVector3D x = directionAt(refAt(placement->args, 3));
    x -= z * QVector3D::dotProduct(x, z);
    if (x.lengthSquared() < 1e-12f) {
        const QVector3D helper = std::abs(z.z()) < 0.9f ? QVector3D(0.0f, 0.0f, 1.0f)
                                                        : QVector3D(1.0f, 0.0f, 0.0f);
        x = helper - z * QVector3D::dotProduct(helper, z);
    }
    x.normalize();

    frame.z = z;
    frame.x = x;
    frame.y = QVector3D::crossProduct(z, x).normalized();
    return frame;
}

// ---------------------------------------------------------------------------
// Surfaces
// ---------------------------------------------------------------------------

Surface StepReader::readSurface(int reference) const
{
    Surface surface;
    const Entity *entity = at(reference);
    if (!entity)
        return surface;

    if (const Part *part = findPart(entity, "PLANE")) {
        surface.kind = Surface::Plane;
        surface.frame = readFrame(refAt(part->args, 1));
    } else if (const Part *part = findPart(entity, "CYLINDRICAL_SURFACE")) {
        surface.kind = Surface::Cylinder;
        surface.frame = readFrame(refAt(part->args, 1));
        surface.radius = numberAt(part->args, 2, 0.0);
    } else if (const Part *part = findPart(entity, "CONICAL_SURFACE")) {
        surface.kind = Surface::Cone;
        surface.frame = readFrame(refAt(part->args, 1));
        surface.radius = numberAt(part->args, 2, 0.0);
        surface.angle = std::clamp(numberAt(part->args, 3, 0.0),
                                   -(kPi / 2.0 - 0.01),
                                   kPi / 2.0 - 0.01);
    } else if (const Part *part = findPart(entity, "SPHERICAL_SURFACE")) {
        surface.kind = Surface::Sphere;
        surface.frame = readFrame(refAt(part->args, 1));
        surface.radius = numberAt(part->args, 2, 0.0);
    } else if (const Part *part = findPart(entity, "TOROIDAL_SURFACE")) {
        surface.kind = Surface::Torus;
        surface.frame = readFrame(refAt(part->args, 1));
        surface.major = numberAt(part->args, 2, 0.0);
        surface.radius = numberAt(part->args, 3, 0.0);
    } else if (const Part *part = findPart(entity, "RECTANGULAR_TRIMMED_SURFACE")) {
        surface = readSurface(refAt(part->args, 1));
    }

    if ((surface.kind == Surface::Cylinder || surface.kind == Surface::Sphere
         || surface.kind == Surface::Torus)
        && surface.radius <= 0.0) {
        surface.kind = Surface::Fallback;
    }
    return surface;
}

// ---------------------------------------------------------------------------
// Curves
// ---------------------------------------------------------------------------

bool StepReader::readSpline(const Entity *entity, Spline &spline) const
{
    const Part *base = findPart(entity, "B_SPLINE_CURVE");
    if (!base)
        return false;

    // Exporters write either the full argument list or the compact one used
    // inside complex instances, so pick the values by kind, not by position.
    std::vector<int> controlPoints;
    for (const Value &value : base->args) {
        if (value.kind == Value::Number && spline.degree == 0)
            spline.degree = int(value.number);
        else if (value.kind == Value::List && controlPoints.empty())
            controlPoints = refsOf(&value);
    }
    if (spline.degree < 1 || controlPoints.size() < size_t(spline.degree) + 1)
        return false;

    spline.positions.reserve(controlPoints.size());
    for (int reference : controlPoints)
        spline.positions.push_back(vertexPoint(reference));

    std::vector<std::vector<double>> numberLists;
    if (const Part *knots = findPart(entity, "B_SPLINE_CURVE_WITH_KNOTS")) {
        for (const Value &value : knots->args) {
            if (value.kind != Value::List || value.items.empty())
                continue;
            bool allNumbers = true;
            for (const Value &item : value.items) {
                if (item.kind != Value::Number) {
                    allNumbers = false;
                    break;
                }
            }
            if (allNumbers)
                numberLists.push_back(numbersOf(&value));
        }
    }

    if (numberLists.size() >= 2) {
        const std::vector<double> &multiplicities = numberLists[0];
        const std::vector<double> &values = numberLists[1];
        for (size_t i = 0; i < values.size() && i < multiplicities.size(); ++i) {
            const int count = std::max(1, int(multiplicities[i]));
            for (int k = 0; k < count && spline.knots.size() < 4096; ++k)
                spline.knots.push_back(values[i]);
        }
    }

    if (const Part *rational = findPart(entity, "RATIONAL_B_SPLINE_CURVE")) {
        for (const Value &value : rational->args) {
            if (value.kind == Value::List && !value.items.empty()) {
                spline.weights = numbersOf(&value);
                break;
            }
        }
        if (spline.weights.size() != spline.positions.size())
            spline.weights.clear();
    }

    const size_t expected = spline.positions.size() + size_t(spline.degree) + 1;
    if (spline.knots.size() != expected) {
        // Uniform clamped knots, which is what the plain B_SPLINE_CURVE form
        // implies.
        const int degree = std::min(spline.degree, int(spline.positions.size()) - 1);
        const int spans = int(spline.positions.size()) - degree;
        spline.degree = degree;
        spline.knots.clear();
        spline.knots.insert(spline.knots.end(), size_t(degree) + 1, 0.0);
        for (int i = 1; i < spans; ++i)
            spline.knots.push_back(double(i) / double(spans));
        spline.knots.insert(spline.knots.end(), size_t(degree) + 1, 1.0);
    }

    return spline.knots.size() == spline.positions.size() + size_t(spline.degree) + 1;
}

QVector3D StepReader::evalSpline(const Spline &spline, double u) const
{
    const int degree = spline.degree;
    const int last = int(spline.positions.size()) - 1;
    const double first = spline.knots[size_t(degree)];
    const double end = spline.knots[size_t(last + 1)];

    int span = last;
    if (u <= first) {
        span = degree;
    } else if (u < end) {
        for (int i = degree; i <= last; ++i) {
            if (u >= spline.knots[size_t(i)] && u < spline.knots[size_t(i + 1)]) {
                span = i;
                break;
            }
        }
    }

    std::vector<double> basis(size_t(degree) + 1, 0.0);
    std::vector<double> left(size_t(degree) + 1, 0.0);
    std::vector<double> right(size_t(degree) + 1, 0.0);
    basis[0] = 1.0;
    for (int j = 1; j <= degree; ++j) {
        left[size_t(j)] = u - spline.knots[size_t(span + 1 - j)];
        right[size_t(j)] = spline.knots[size_t(span + j)] - u;
        double saved = 0.0;
        for (int r = 0; r < j; ++r) {
            const double denominator = right[size_t(r + 1)] + left[size_t(j - r)];
            const double temp = denominator != 0.0 ? basis[size_t(r)] / denominator : 0.0;
            basis[size_t(r)] = saved + right[size_t(r + 1)] * temp;
            saved = left[size_t(j - r)] * temp;
        }
        basis[size_t(j)] = saved;
    }

    QVector3D point;
    double total = 0.0;
    for (int i = 0; i <= degree; ++i) {
        const int index = span - degree + i;
        if (index < 0 || index > last)
            continue;
        const double weight = (spline.weights.empty() ? 1.0 : spline.weights[size_t(index)])
            * basis[size_t(i)];
        point += spline.positions[size_t(index)] * float(weight);
        total += weight;
    }
    if (std::abs(total) > 1e-12)
        point /= float(total);
    return point;
}

std::vector<QVector3D> StepReader::sampleConic(const Entity *entity,
                                               const QVector3D &start,
                                               const QVector3D &end,
                                               bool forward) const
{
    const bool circle = findPart(entity, "CIRCLE") != nullptr;
    const Part *part = circle ? findPart(entity, "CIRCLE") : findPart(entity, "ELLIPSE");
    if (!part)
        return {start, end};

    const Frame frame = readFrame(refAt(part->args, 1));
    const double radius = std::max(1e-9, numberAt(part->args, 2, 0.0));
    const double secondRadius = circle ? radius : std::max(1e-9, numberAt(part->args, 3, 0.0));

    const auto angleOf = [&](const QVector3D &point) {
        const QVector3D local = point - frame.origin;
        return std::atan2(double(QVector3D::dotProduct(local, frame.y)) / secondRadius,
                          double(QVector3D::dotProduct(local, frame.x)) / radius);
    };

    const double startAngle = angleOf(start);
    double sweep = 0.0;
    const float closedTolerance = 1e-6f * std::max(1.0f, start.lengthSquared());
    if ((start - end).lengthSquared() <= closedTolerance) {
        // A closed edge covers the whole circle.
        sweep = forward ? kTwoPi : -kTwoPi;
    } else {
        sweep = angleOf(end) - startAngle;
        if (forward) {
            while (sweep <= 0.0)
                sweep += kTwoPi;
        } else {
            while (sweep >= 0.0)
                sweep -= kTwoPi;
        }
    }

    const int steps = std::clamp(int(std::ceil(std::abs(sweep) / kArcStep)), 4, kMaxCurvePoints);
    std::vector<QVector3D> points;
    points.reserve(size_t(steps) + 1);
    for (int i = 0; i <= steps; ++i) {
        const double angle = startAngle + sweep * (double(i) / double(steps));
        points.push_back(frame.origin
                         + frame.x * float(radius * std::cos(angle))
                         + frame.y * float(secondRadius * std::sin(angle)));
    }
    points.front() = start;
    points.back() = end;
    return points;
}

std::vector<QVector3D> StepReader::sampleSpline(const Entity *entity,
                                                const QVector3D &start,
                                                const QVector3D &end) const
{
    Spline spline;
    if (!readSpline(entity, spline))
        return {start, end};

    const double first = spline.knots[size_t(spline.degree)];
    const double last = spline.knots[spline.positions.size()];
    if (!(last > first))
        return {start, end};

    const int steps = std::clamp(int(spline.positions.size()) * 4, 8, 96);
    std::vector<QVector3D> points;
    points.reserve(size_t(steps) + 1);
    for (int i = 0; i <= steps; ++i)
        points.push_back(evalSpline(spline, first + (last - first) * double(i) / double(steps)));

    // The control points may run either way along the edge.
    if ((points.front() - start).lengthSquared() > (points.back() - start).lengthSquared())
        std::reverse(points.begin(), points.end());

    points.front() = start;
    points.back() = end;
    return points;
}

std::vector<QVector3D> StepReader::sampleCurve(int reference,
                                               const QVector3D &start,
                                               const QVector3D &end,
                                               bool forward) const
{
    const Entity *entity = at(reference);
    if (!entity)
        return {start, end};

    // SURFACE_CURVE and SEAM_CURVE wrap the real 3D curve in their first
    // argument; the other arguments are 2D parametric curves.
    if (const Part *surfaceCurve = findPart(entity, "SURFACE_CURVE"))
        return sampleCurve(refAt(surfaceCurve->args, 1), start, end, forward);

    if (findPart(entity, "CIRCLE") || findPart(entity, "ELLIPSE"))
        return sampleConic(entity, start, end, forward);

    if (findPart(entity, "B_SPLINE_CURVE") || findPart(entity, "B_SPLINE_CURVE_WITH_KNOTS"))
        return sampleSpline(entity, start, end);

    if (const Part *polyline = findPart(entity, "POLYLINE")) {
        std::vector<QVector3D> points;
        for (int pointReference : refsOf(arg(polyline->args, 1)))
            points.push_back(pointAt(pointReference));
        if (points.size() >= 2)
            return points;
    }

    // TRIMMED_CURVE and anything else: the edge vertices already delimit the
    // part of the basis curve that is in use.
    if (const Part *trimmed = findPart(entity, "TRIMMED_CURVE"))
        return sampleCurve(refAt(trimmed->args, 1), start, end, forward);

    return {start, end};
}

std::vector<QVector3D> StepReader::sampleEdge(int reference) const
{
    const Entity *entity = at(reference);
    const Part *edge = findPart(entity, "EDGE_CURVE");
    if (!edge)
        return {};

    const QVector3D start = vertexPoint(refAt(edge->args, 1));
    const QVector3D end = vertexPoint(refAt(edge->args, 2));
    return sampleCurve(refAt(edge->args, 3), start, end, boolAt(edge->args, 4, true));
}

bool StepReader::sampleLoop(int reference, std::vector<QVector3D> &points) const
{
    const Entity *entity = at(reference);
    if (!entity)
        return false;

    if (const Part *loop = findPart(entity, "EDGE_LOOP")) {
        const double tolerance = 1e-9;
        for (int orientedReference : refsOf(arg(loop->args, 1))) {
            const Entity *oriented = at(orientedReference);
            const Part *orientedEdge = firstPart(oriented);
            if (!orientedEdge)
                continue;

            std::vector<QVector3D> segment = sampleEdge(refAt(orientedEdge->args, 3));
            if (segment.size() < 2)
                continue;
            if (!boolAt(orientedEdge->args, 4, true))
                std::reverse(segment.begin(), segment.end());

            for (const QVector3D &point : segment) {
                if (!points.empty() && (point - points.back()).lengthSquared() <= tolerance * tolerance)
                    continue;
                points.push_back(point);
            }
        }
        return points.size() >= 3;
    }

    if (const Part *polygon = findPart(entity, "POLY_LOOP")) {
        for (int pointReference : refsOf(arg(polygon->args, 1)))
            points.push_back(pointAt(pointReference));
        return points.size() >= 3;
    }

    return false;
}

double loopArea(const std::vector<QVector3D> &points)
{
    // Newell's method, valid for non-planar loops as well.
    QVector3D normal;
    for (size_t i = 0; i < points.size(); ++i) {
        const QVector3D &a = points[i];
        const QVector3D &b = points[(i + 1) % points.size()];
        normal += QVector3D((a.y() - b.y()) * (a.z() + b.z()),
                            (a.z() - b.z()) * (a.x() + b.x()),
                            (a.x() - b.x()) * (a.y() + b.y()));
    }
    return double(normal.length()) * 0.5;
}

QVector3D loopNormal(const std::vector<QVector3D> &points)
{
    QVector3D normal;
    for (size_t i = 0; i < points.size(); ++i) {
        const QVector3D &a = points[i];
        const QVector3D &b = points[(i + 1) % points.size()];
        normal += QVector3D((a.y() - b.y()) * (a.z() + b.z()),
                            (a.z() - b.z()) * (a.x() + b.x()),
                            (a.x() - b.x()) * (a.y() + b.y()));
    }
    return normal;
}

// ---------------------------------------------------------------------------
// Faces
// ---------------------------------------------------------------------------

void transformFace(FaceData &face, const QMatrix4x4 &matrix)
{
    Frame &frame = face.surface.frame;
    frame.origin = matrix.map(frame.origin);
    frame.x = matrix.mapVector(frame.x).normalized();
    frame.y = matrix.mapVector(frame.y).normalized();
    frame.z = matrix.mapVector(frame.z).normalized();

    for (std::vector<QVector3D> &loop : face.loops) {
        for (QVector3D &point : loop)
            point = matrix.map(point);
    }
}

bool StepReader::sampleBounds(const Value *bounds,
                              std::vector<std::vector<QVector3D>> &loops,
                              int &outerIndex) const
{
    for (int boundReference : refsOf(bounds)) {
        const Entity *entity = at(boundReference);
        const Part *outer = findPart(entity, "FACE_OUTER_BOUND");
        const Part *part = outer ? outer : findPart(entity, "FACE_BOUND");
        if (!part)
            continue;

        std::vector<QVector3D> points;
        if (!sampleLoop(refAt(part->args, 1), points))
            continue;
        if (outer)
            outerIndex = int(loops.size());
        loops.push_back(std::move(points));
    }
    return !loops.empty();
}

bool StepReader::buildFace(int reference, FaceData &data) const
{
    const Entity *entity = at(reference);
    const Part *face = findPart(entity, "ADVANCED_FACE");
    if (!face)
        face = findPart(entity, "FACE_SURFACE");
    if (!face)
        return false;

    data.surface = readSurface(refAt(face->args, 2));

    int outerIndex = -1;
    if (!sampleBounds(arg(face->args, 1), data.loops, outerIndex))
        return false;

    if (outerIndex < 0 || outerIndex >= int(data.loops.size())) {
        // Face bounds without an outer flag: the biggest loop is the outer one.
        outerIndex = 0;
        double largest = -1.0;
        for (size_t i = 0; i < data.loops.size(); ++i) {
            const double area = loopArea(data.loops[i]);
            if (area > largest) {
                largest = area;
                outerIndex = int(i);
            }
        }
    }
    if (outerIndex != 0)
        std::swap(data.loops[0], data.loops[size_t(outerIndex)]);

    if (data.surface.kind == Surface::Fallback) {
        // No analytic surface: fill the face with the plane spanned by its
        // outer loop.
        const std::vector<QVector3D> &loop = data.loops.front();
        QVector3D normal = loopNormal(loop);
        if (normal.lengthSquared() < 1e-20f)
            return false;
        normal.normalize();

        Frame frame;
        frame.origin = loop.front();
        frame.z = normal;
        QVector3D x = loop[1] - frame.origin;
        if (loop.size() > 2) {
            const QVector3D candidate = loop[loop.size() / 2] - frame.origin;
            if (QVector3D::crossProduct(x, candidate).lengthSquared() > 1e-20f)
                x = candidate;
        }
        x -= normal * QVector3D::dotProduct(x, normal);
        if (x.lengthSquared() < 1e-20f)
            return false;
        x.normalize();
        frame.x = x;
        frame.y = QVector3D::crossProduct(normal, x).normalized();
        data.surface.frame = frame;
    }

    return true;
}

void StepReader::shellFaces(int reference, std::vector<int> &faces) const
{
    const Entity *entity = at(reference);
    if (!entity)
        return;

    const Part *shell = findPart(entity, "CLOSED_SHELL");
    if (!shell)
        shell = findPart(entity, "OPEN_SHELL");
    if (!shell)
        return;

    for (int face : refsOf(arg(shell->args, 1)))
        faces.push_back(face);
}

void StepReader::representationItems(int reference,
                                     std::vector<int> &faces,
                                     std::vector<int> &mappedItems) const
{
    const Entity *entity = at(reference);
    const Part *part = firstPart(entity);
    if (!part)
        return;

    for (int item : refsOf(arg(part->args, 1))) {
        const Entity *itemEntity = at(item);
        if (!itemEntity)
            continue;

        if (findPart(itemEntity, "MAPPED_ITEM")) {
            mappedItems.push_back(item);
            continue;
        }

        if (const Part *solid = findPart(itemEntity, "MANIFOLD_SOLID_BREP")) {
            shellFaces(refAt(solid->args, 1), faces);
        } else if (const Part *faceted = findPart(itemEntity, "FACETED_BREP")) {
            shellFaces(refAt(faceted->args, 1), faces);
        } else if (const Part *withVoids = findPart(itemEntity, "BREP_WITH_VOIDS")) {
            shellFaces(refAt(withVoids->args, 1), faces);
            for (int inner : refsOf(arg(withVoids->args, 2)))
                shellFaces(inner, faces);
        } else if (const Part *surface = findPart(itemEntity, "SHELL_BASED_SURFACE_MODEL")) {
            for (int shell : refsOf(arg(surface->args, 1)))
                shellFaces(shell, faces);
        } else {
            // The item may be a shell itself.
            shellFaces(item, faces);
        }
    }
}

QMatrix4x4 StepReader::readTransform(int reference) const
{
    const Part *part = findPart(at(reference), "ITEM_DEFINED_TRANSFORMATION");
    if (!part)
        return QMatrix4x4();

    // Maps coordinates from the first placement's system into the second one.
    const Frame from = readFrame(refAt(part->args, 2));
    const Frame to = readFrame(refAt(part->args, 3));
    return frameMatrix(to) * frameMatrix(from).inverted();
}

void StepReader::collectFaces(std::vector<FaceData> &faces) const
{
    // STEP files describe assemblies as representations related to each other
    // by a placement. Walking that graph from the top lets every part appear
    // where the assembly puts it instead of at its local origin.
    static const char *const kRepresentationNames[] = {
        "ADVANCED_BREP_SHAPE_REPRESENTATION",
        "MANIFOLD_SURFACE_SHAPE_REPRESENTATION",
        "FACETED_BREP_SHAPE_REPRESENTATION",
        "GEOMETRICALLY_BOUNDED_SURFACE_SHAPE_REPRESENTATION",
        "GEOMETRICALLY_BOUNDED_WIREFRAME_SHAPE_REPRESENTATION",
        "SHAPE_REPRESENTATION",
    };

    struct ParentLink
    {
        int parent = 0;
        QMatrix4x4 transform;
    };

    QSet<int> representations;
    QHash<int, std::vector<int>> facesOfRepresentation;
    QHash<int, std::vector<int>> mappedItems;
    QHash<int, ParentLink> links;

    for (auto it = m_entities.cbegin(); it != m_entities.cend(); ++it) {
        const Entity &entity = it.value();
        const int id = it.key();

        for (const char *name : kRepresentationNames) {
            if (findPart(&entity, name)) {
                representations.insert(id);
                representationItems(id, facesOfRepresentation[id], mappedItems[id]);
                break;
            }
        }

        if (const Part *relationship = findPart(&entity, "REPRESENTATION_RELATIONSHIP")) {
            const int child = refAt(relationship->args, 2);
            const int parent = refAt(relationship->args, 3);
            if (child <= 0 || parent <= 0 || child == parent)
                continue;

            ParentLink link;
            link.parent = parent;
            if (const Part *withTransform = findPart(&entity, "REPRESENTATION_RELATIONSHIP_WITH_TRANSFORMATION"))
                link.transform = readTransform(refAt(withTransform->args, 0));
            links.insert(child, link);
        }
    }

    QSet<int> children;
    for (auto it = links.cbegin(); it != links.cend(); ++it)
        children.insert(it.key());

    std::vector<FaceInstance> instances;
    QSet<int> path;
    std::function<void(int, const QMatrix4x4 &, int)> visit =
        [&](int representation, const QMatrix4x4 &transform, int depth) {
            if (depth > 16 || path.contains(representation))
                return;
            path.insert(representation);

            const auto facesIt = facesOfRepresentation.constFind(representation);
            if (facesIt != facesOfRepresentation.constEnd()) {
                for (int face : facesIt.value())
                    instances.push_back({face, transform});
            }

            const auto mappedIt = mappedItems.constFind(representation);
            if (mappedIt != mappedItems.constEnd()) {
                for (int item : mappedIt.value()) {
                    const Part *mapped = findPart(at(item), "MAPPED_ITEM");
                    if (!mapped)
                        continue;
                    const Part *map = findPart(at(refAt(mapped->args, 1)), "REPRESENTATION_MAP");
                    if (!map)
                        continue;

                    const int origin = refAt(map->args, 0);
                    const int target = refAt(mapped->args, 2);
                    const int mappedRepresentation = refAt(map->args, 1);
                    QMatrix4x4 placement;
                    if (origin > 0 && target > 0) {
                        placement = frameMatrix(readFrame(target))
                            * frameMatrix(readFrame(origin)).inverted();
                    }
                    visit(mappedRepresentation, transform * placement, depth + 1);
                }
            }

            path.remove(representation);
        };

    for (int representation : representations) {
        if (!children.contains(representation))
            visit(representation, QMatrix4x4(), 0);
    }

    if (instances.empty()) {
        // No shape representation: fall back to every face in the file.
        for (auto it = m_entities.cbegin(); it != m_entities.cend(); ++it) {
            if (findPart(&it.value(), "ADVANCED_FACE") || findPart(&it.value(), "FACE_SURFACE"))
                instances.push_back({it.key(), QMatrix4x4()});
        }
    }

    for (const FaceInstance &instance : instances) {
        FaceData data;
        if (!buildFace(instance.face, data))
            continue;
        if (!instance.transform.isIdentity())
            transformFace(data, instance.transform);
        faces.push_back(std::move(data));
    }
}

/// Unwraps the periodic u parameter so that consecutive points never jump by
/// more than half a turn. This is what turns the two circles and the seam edge
/// of a cylindrical face into the rectangle they really are.
void unwrapPeriodic(std::vector<QPointF> &params, const std::vector<int> &ring)
{
    for (size_t i = 1; i < ring.size(); ++i) {
        QPointF &current = params[size_t(ring[i])];
        const double previous = params[size_t(ring[i - 1])].x();
        while (current.x() - previous > kPi)
            current.setX(current.x() - kTwoPi);
        while (current.x() - previous < -kPi)
            current.setX(current.x() + kTwoPi);
    }
}

void alignPeriodic(std::vector<QPointF> &params,
                   const std::vector<int> &outer,
                   const std::vector<int> &ring)
{
    if (ring.empty() || outer.empty())
        return;

    double outerMean = 0.0;
    double ringMean = 0.0;
    for (int index : outer)
        outerMean += params[size_t(index)].x();
    for (int index : ring)
        ringMean += params[size_t(index)].x();
    outerMean /= double(outer.size());
    ringMean /= double(ring.size());

    const double shift = kTwoPi * std::round((outerMean - ringMean) / kTwoPi);
    if (shift == 0.0)
        return;
    for (int index : ring)
        params[size_t(index)].setX(params[size_t(index)].x() + shift);
}

void StepReader::appendFace(StlMesh &mesh, const FaceData &face, double maxEdge) const
{
    std::vector<QPointF> params;
    std::vector<QVector3D> positions;
    std::vector<std::vector<int>> rings;

    for (const std::vector<QVector3D> &loop : face.loops) {
        if (loop.size() < 3)
            continue;

        std::vector<int> ring;
        ring.reserve(loop.size());
        for (const QVector3D &point : loop) {
            ring.push_back(int(positions.size()));
            positions.push_back(point);
            params.push_back(face.surface.toParam(point));
        }
        if (face.surface.periodic())
            unwrapPeriodic(params, ring);
        rings.push_back(std::move(ring));
    }

    if (rings.empty())
        return;

    if (face.surface.periodic()) {
        for (size_t r = 1; r < rings.size(); ++r)
            alignPeriodic(params, rings.front(), rings[r]);
    }

    std::vector<std::array<int, 3>> triangles;
    triangulateDomain(
        rings,
        params,
        [&face, &positions, &params](const QPointF &param) {
            const int index = int(positions.size());
            positions.push_back(face.surface.eval(param));
            params.push_back(param);
            return index;
        },
        triangles);
    if (triangles.empty())
        return;

    if (face.surface.curved() && mesh.triangleCount() < kTessellationBudget)
        refineCurvedSurface(face.surface, positions, params, triangles, maxEdge);

    for (const std::array<int, 3> &triangle : triangles) {
        const QVector3D &a = positions[size_t(triangle[0])];
        const QVector3D &b = positions[size_t(triangle[1])];
        const QVector3D &c = positions[size_t(triangle[2])];
        if (QVector3D::crossProduct(b - a, c - a).lengthSquared() <= 0.0f)
            continue;
        mesh.addTriangle(a, b, c);
    }
}

bool StepReader::appendMeshes(StlMesh &mesh) const
{
    std::vector<FaceData> faces;
    collectFaces(faces);
    if (faces.empty())
        return false;

    // A single size reference for the whole model keeps the tessellation of
    // every face consistent, whatever unit the file uses.
    QVector3D minimum(std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max());
    QVector3D maximum(-std::numeric_limits<float>::max(),
                      -std::numeric_limits<float>::max(),
                      -std::numeric_limits<float>::max());
    for (const FaceData &face : faces) {
        for (const std::vector<QVector3D> &loop : face.loops) {
            for (const QVector3D &point : loop) {
                minimum.setX(std::min(minimum.x(), point.x()));
                minimum.setY(std::min(minimum.y(), point.y()));
                minimum.setZ(std::min(minimum.z(), point.z()));
                maximum.setX(std::max(maximum.x(), point.x()));
                maximum.setY(std::max(maximum.y(), point.y()));
                maximum.setZ(std::max(maximum.z(), point.z()));
            }
        }
    }

    const QVector3D extent = maximum - minimum;
    const float largest = std::max({extent.x(), extent.y(), extent.z()});
    const double maxEdge = largest > 0.0f ? double(largest) / 32.0 : 1.0;

    for (const FaceData &face : faces)
        appendFace(mesh, face, maxEdge);

    mesh.simplify();
    return !mesh.isEmpty();
}
}

bool appendStepMesh(const QString &path, StlMesh &mesh)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    if (file.size() <= 0 || file.size() > kMaxFileBytes)
        return false;

    const QByteArray data = file.readAll();
    StepReader reader;
    if (!reader.load(data))
        return false;

    return reader.appendMeshes(mesh);
}
