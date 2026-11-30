/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#pragma once

#include <QString>

class StlMesh;

/**
 * Triangulates the B-rep geometry of a STEP file (ISO 10303-21) into \p mesh.
 *
 * STEP stores analytic surfaces and the curves bounding them, not triangles.
 * The reader samples the boundary curves of every face, triangulates the face
 * in its surface parameter space and evaluates curved surfaces on the result,
 * so cylinders, cones, spheres and tori come out as shaded surfaces.
 *
 * Returns false if the file holds no usable geometry.
 */
bool appendStepMesh(const QString &path, StlMesh &mesh);
