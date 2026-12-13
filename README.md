# STL, STEP and OBJ thumbnails for KDE

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

A KIO thumbnail plugin for KDE Frameworks 6 that gives STL, STEP and OBJ 3D
models real preview icons in Dolphin, Plasma file dialogs and any other KDE
application that uses KIO previews.

![Preview icons for six STL models, with their file names](docs/dolphin-preview.png)

## Install

On Arch and Artix, install the prebuilt package from the
[latest release](https://github.com/kimodelle/stl-thumbnailer/releases/latest) —
nothing is compiled:

```sh
sudo pacman -U stl-thumbnailer-1.1.1-1-x86_64.pkg.tar.zst
```

Or build the package yourself from the `PKGBUILD`:

```sh
git clone https://github.com/kimodelle/stl-thumbnailer
cd stl-thumbnailer
makepkg -si
```

Upgrading from 1.1.0? KIO keeps serving the previews it cached with the old
renderer, so clear them once after installing:

```sh
rm -rf ~/.cache/thumbnails/*
```

Other distributions build the plugin with CMake, see
[Build and install](#build-and-install). Afterwards
[enable previews](#enable-previews) in Dolphin and restart it.

## Features

- Binary **and** ASCII STL
- **STEP** (ISO 10303-21) parts and assemblies, including planar, cylindrical,
  conical, spherical and toroidal faces
- **OBJ** (Wavefront): positions and faces, with quads and larger polygons
  fanned into triangles, and texture and normal indices ignored
- Shaded three-quarter view on a transparent background, so previews fit light
  and dark themes
- Automatic simplification of dense meshes: a 500,000-triangle, 25 MB model
  previews in about half a second
- Pure Qt rendering — no OpenGL, and no CAD toolkit: STEP is read by the small
  B-rep tessellator in `src/stepmesh.cpp`, so OpenCASCADE/OCCT is not needed
- Works for any KIO client, not just Dolphin

## Requirements

KDE Frameworks 6 / Plasma 6, Qt 6, CMake, extra-cmake-modules and a C++17
compiler. The bundled Makefile can also build without CMake. STEP support adds
no packages beyond those.

| Distribution | Packages |
| --- | --- |
| Arch | `sudo pacman -S --needed base-devel cmake extra-cmake-modules qt6-base kio` |
| Debian / Ubuntu | `sudo apt install build-essential cmake extra-cmake-modules qt6-base-dev libkf6kio-dev` |
| Fedora | `sudo dnf install gcc-c++ cmake extra-cmake-modules qt6-qtbase-devel kf6-kio-devel` |

Tested with Plasma 6.8, Dolphin 26.08, Qt 6.12 and KIO 6.32 on Arch Linux.
Plasma 5 / KF5 is not supported.

## Build and install

The standard KDE build uses CMake and extra-cmake-modules:

```sh
cmake -B build
cmake --build build
sudo cmake --install build
```

This installs `stlthumbnail.so` into
`<prefix>/lib/qt6/plugins/kf6/thumbcreator/`. Use `DESTDIR` for packaging:

```sh
DESTDIR=/tmp/pkg cmake --install build
```

### Building without CMake

On a machine without CMake, the bundled Makefile builds the same plugin with
`moc`, `pkg-config` and the KIO headers. It always selects the Qt 6 `moc` via
`qmake6`, so a Qt 5 `moc` earlier in `PATH` does not break the build:

```sh
make
sudo make install
```

`make install` uses the Qt 6 plugin directory reported by `qmake6`; override
it with `PLUGIN_DIR=...` and `DESTDIR=...`. `sudo make uninstall` and
`make clean` work as expected.

## Enable previews

1. Open Dolphin and go to **Configure Dolphin → Interface → Previews**
   (older versions: **General → Previews**).
2. Check **STL, STEP and OBJ 3D Models** and make sure the maximum file size is
   large enough for your models.
3. Press <kbd>F5</kbd> to refresh the view.

Thumbnails are cached in `~/.cache/thumbnails`. KIO does not invalidate them
when the plugin is updated, so after upgrading clear that directory and press
<kbd>F5</kbd>.

## How it works

KIO discovers thumbnail plugins in `<qt plugin dir>/kf6/thumbcreator` and picks
one by MIME type. `src/stlthumbnail.json` registers the plugin for `model/stl`,
the common alternative STL MIME types, `model/step` and `model/obj`.

- `src/stlmesh.cpp` reads binary and ASCII STL. Binary files whose declared
  triangle count does not match the file size are rejected rather than parsed
  as garbage. Meshes above 80,000 triangles are simplified by merging vertices
  on a spatial grid, which keeps the surface closed instead of leaving holes.
- `src/objmesh.cpp` reads OBJ. Positions come from `v` lines and faces from
  `f` lines; the position index of each corner is resolved, texture and normal
  indices are dropped, negative (relative) indices are counted back from the
  vertices read so far, and a face with more than three corners is fanned into
  triangles. Material, group, smoothing and free-form lines are skipped. OBJ
  has no field for the up axis: a model that stands along Y, as game engines,
  Blender and other DCC tools write it, is turned to the renderer's Z-up, while
  a model that already stands along Z is left alone. The decision comes from
  where the model touches the zero plane, then from an up-axis note or an
  exporter name in the header comments, and otherwise from which axis's bottom
  covers the model's footprint — the last step also catches a model that sits
  centred, away from the origin, with no header. A near tie stays Z-up, and so
  does a headerless model whose bottoms are both narrow ends, such as a prop on
  a thin support: its shape reads the same as a part that lies along Z. Add an
  up-axis comment to such a file if it needs turning.
- `src/stepmesh.cpp` reads STEP. A STEP solid is a set of faces on analytic
  surfaces, so the reader parses the entity table, samples each face's boundary
  curves (lines, conics, rational and non-rational B-splines), maps the loops
  into the parameter space of the surface — unwrapping the periodic parameters
  of cylinders, cones, spheres and tori — and triangulates that domain in
  vertical slabs, which handles holes of any shape. Assembly placements
  (`REPRESENTATION_RELATIONSHIP` and `MAPPED_ITEM`) are applied, so multi-part
  files preview as one assembled model. Faces on surface types the reader does
  not model are filled with the polygon spanned by their boundary.
- `src/stlrenderer.cpp` centers and normalizes the model, rotates it into a
  three-quarter view with model Z as up, and draws the triangles with flat
  shading. Depth is resolved per pixel by a z-buffer, so the triangles need no
  draw order and a farther face can never paint over a nearer one; faces are
  not back-face culled, and the buffer hides the back sides of closed models
  instead. Thumbnails up to 512 px are rendered at twice the size and scaled
  down for smooth edges.
- `src/stlthumbnail.cpp` is the `KIO::ThumbnailCreator` entry point and picks
  the reader from the MIME type and file suffix.

## Troubleshooting

**The preview option is missing.** Check that the plugin is installed and
readable:

```sh
ls -l "$(qmake6 -query QT_INSTALL_PLUGINS)/kf6/thumbcreator/stlthumbnail.so"
```

Restart Dolphin after installing — a running instance does not pick up newly
enabled preview plugins. If you built into a custom prefix, that plugin
directory must be in `QT_PLUGIN_PATH` when Dolphin starts.

**No icon for a specific file.** The file may not be detected as `model/stl`,
`model/step` or `model/obj` (check with `xdg-mime query filetype model.stl`), it
may exceed the preview size limit in Dolphin's settings, or it may be a cached
"no preview" result from before the plugin was installed. Clearing
`~/.cache/thumbnails` and pressing <kbd>F5</kbd> usually fixes the latter.

**A STEP preview is empty or looks wrong.** The reader covers the geometry that
STEP part and assembly exports normally contain. Very large assemblies take a
moment (about a second for a 15 MB file), and parts made only of B-spline
surface patches are shown by their outlines rather than their exact surface.

## Development

- `CMakeLists.txt` is the standard KDE/ECM build (`kcoreaddons_add_plugin`, install namespace `kf6/thumbcreator`); the `Makefile` is a CMake-free fallback.
- `src/stepmesh.cpp` holds the whole STEP reader and tessellator; it has no dependency beyond Qt Core and Gui.
- `Messages.sh` extracts translatable strings for KDE's translation scripts. The plugin name and description in `src/stlthumbnail.json` are not gettext strings: `KPluginMetaData` reads locale-suffixed keys such as `"Name[de]"`, which KDE's localization tooling generates.
- All files carry SPDX headers, `LICENSES/MIT.txt` and `REUSE.toml` make the project REUSE 3.3 compliant, and `.github/workflows/reuse.yml` runs `reuse lint` in CI.

## License

MIT — see [LICENSE](LICENSE).
