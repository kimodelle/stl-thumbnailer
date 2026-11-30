<!-- SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors -->
<!-- SPDX-License-Identifier: MIT -->

# Changelog

All notable changes to this project are documented in this file. The format
follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the
project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.1.0] - 2026-11-27

First public release.

### Added

- Thumbnails for binary and ASCII STL, registered for `model/stl` and the common
  alternative STL MIME types.
- Thumbnails for STEP (ISO 10303-21) parts and assemblies, registered for
  `model/step`: the reader parses the entity table, samples boundary curves
  (lines, conics, rational and non-rational B-splines), maps the loops into the
  parameter space of planar, cylindrical, conical, spherical and toroidal faces
  and triangulates them in vertical slabs, so holes of any shape are handled.
  Assembly placements (`REPRESENTATION_RELATIONSHIP`, `MAPPED_ITEM`) are applied.
- Shaded three-quarter view on a transparent background, so previews work on
  light and dark themes.
- Automatic simplification of dense meshes (models above 80,000 triangles are
  merged on a spatial grid, which keeps the surface closed).
- `PKGBUILD` for building an Arch package.

### Changed

- `ThumbnailerVersion` is 2, so KIO discards previews cached by earlier builds
  instead of showing stale results.
