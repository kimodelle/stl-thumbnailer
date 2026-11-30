/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#pragma once

#include <QString>
#include <QVector>
#include <QVector3D>

/**
 * Triangle soup loaded from an STL file.
 *
 * Both binary and ASCII STL are supported. Very dense models are decimated
 * while loading so that a thumbnail never has to draw millions of triangles.
 */
class StlMesh
{
public:
    /// Three consecutive entries form one triangle.
    QVector<QVector3D> triangles;

    bool isEmpty() const
    {
        return triangles.size() < 3;
    }

    int triangleCount() const
    {
        return triangles.size() / 3;
    }

    /// Reads \p path, returning an empty mesh if the file is not usable STL.
    static StlMesh fromFile(const QString &path);

    /// Appends one triangle. Dense meshes are simplified while loading.
    void addTriangle(const QVector3D &a, const QVector3D &b, const QVector3D &c);

    /// Reduces the mesh to the triangle budget of a thumbnail, if necessary.
    void simplify();

private:
    void appendTriangle(const QVector3D &a, const QVector3D &b, const QVector3D &c);
    void decimate();
};
