/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#pragma once

#include <QString>

class StlMesh;

/**
 * Reads the triangle and polygon faces of a Wavefront OBJ file into \p mesh.
 *
 * OBJ stores positions in `v` lines and faces as vertex indices in `f` lines.
 * Faces with three or more corners are supported, texture and normal indices
 * are ignored, and negative (relative) indices are resolved. Material, group,
 * smoothing and free-form lines are skipped.
 *
 * OBJ has no field for the up axis. A model that stands along Y, as game
 * engines, Blender and other DCC tools write it, is turned to the Z-up that the
 * renderer draws, with its front towards the camera. A model that already
 * stands along Z, as CAD tools write it, stays as it is.
 *
 * Returns false if the file holds no usable geometry.
 */
bool appendObjMesh(const QString &path, StlMesh &mesh);
