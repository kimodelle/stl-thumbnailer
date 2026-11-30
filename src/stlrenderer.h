/*
    SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors

    SPDX-License-Identifier: MIT
*/

#pragma once

#include <QImage>
#include <QSize>

class StlMesh;

/**
 * Renders an isometric, shaded preview of \p mesh into an image of \p size.
 *
 * The model is normalized, centered and scaled to fill the frame, so models in
 * millimetres or metres produce the same thumbnail. The background stays
 * transparent, which lets Dolphin blend the preview into any view theme.
 *
 * Returns a null image if nothing could be rendered.
 */
QImage renderStlThumbnail(const StlMesh &mesh, const QSize &size);
