<!-- SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors -->
<!-- SPDX-License-Identifier: MIT -->

# Changelog

All notable changes to this project are documented in this file. The format
follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the
project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.2.1] - 2026-12-13

### Fixed

- OBJ previews of a Y-up model that sits centred, away from the zero plane, and
  has no header, now stand upright. The reader takes the axis from where the
  model rests on the zero plane when that is clear, then from the header when
  the file names one, and otherwise from the axis whose bottom covers more of
  the model's footprint. Two nearly equal base scores decide nothing, so a near
  tie stays Z-up. A headerless model whose bottoms are both narrow ends, as when
  a prop stands on a thin support, also keeps Z-up: its shape reads the same as
  a part that lies along Z, and turning those parts on a guess would break CAD
  previews.

## [1.2.0] - 2026-12-09

### Added

- Thumbnails for Wavefront OBJ models, registered for `model/obj` and
  `application/x-tgif`: positions come from `v` lines and faces from `f` lines,
  faces with more than three corners are fanned into triangles, negative
  (relative) indices are resolved, and texture and normal indices are ignored.
  A file whose MIME type is wrong or unknown is still read as OBJ when its name
  ends in `.obj`.
- OBJ previews stand upright. OBJ has no field for the up axis, so the reader
  turns a model that stands along Y — Blender's default export, and what game
  engines and other DCC tools write — into the renderer's Z-up space, with the
  front of the model towards the camera. A model that already stands along Z,
  as CAD tools write it, keeps its coordinates. The up axis is taken from where
  the model touches the zero plane, then from which axis's bottom covers the
  model's footprint, then from an up-axis note or an exporter name in the file
  header.

### Changed

- The plugin is now called "STL, STEP and OBJ 3D Models", so the preview
  checkbox in Dolphin and the file-type list name OBJ as well.

## [1.1.1] - 2026-12-01

### Fixed

- Previews no longer show wrong-shade facet patches on flat walls, streaks
  where two surfaces meet, or rounded-off corners. The renderer now resolves
  depth per pixel, so the nearest surface wins everywhere, instead of sorting
  whole triangles by centroid depth and letting a farther one paint over a
  nearer one. Dropping that sort also makes dense models render faster.

### Changed

- `ThumbnailerVersion` in the plugin metadata is now 3. KIO 6 does not read
  that field, so on its own it does not invalidate anything.

### Notes

- KIO keys its preview cache on the file, not on the thumbnailer version, so
  previews rendered by 1.1.0 keep being shown after upgrading, artefacts and
  all, until the cache is cleared or the entries are evicted. Clear it once
  after upgrading:

  ```sh
  rm -rf ~/.cache/thumbnails/*
  ```

  Dolphin regenerates whatever it needs the next time it shows a folder.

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

- `ThumbnailerVersion` in the plugin metadata is 2. KIO 6 does not read that
  field, so on its own it does not invalidate anything; being the first release,
  no cached previews predated it in any case.
