# SPDX-FileCopyrightText: 2026 The stl-thumbnailer authors
# SPDX-License-Identifier: MIT
# Maintainer: kimodelle <277880656+kimodelle@users.noreply.github.com>

pkgname=stl-thumbnailer
pkgver=1.2.1
pkgrel=1
pkgdesc='KIO thumbnailer that renders STL, STEP and OBJ 3D models as preview icons'
arch=('x86_64')
url='https://github.com/kimodelle/stl-thumbnailer'
license=('MIT')
depends=('qt6-base' 'kio')
makedepends=('gcc' 'make' 'pkgconf' 'git')
source=("git+$url.git#tag=v$pkgver")
sha256sums=('SKIP')

build() {
  cd "$pkgname"
  # The bundled Makefile builds the same plugin as the CMake/ECM build without
  # requiring extra-cmake-modules on the build host.
  make
}

package() {
  cd "$pkgname"
  make DESTDIR="$pkgdir" install
  install -Dm644 LICENSE "$pkgdir/usr/share/licenses/$pkgname/LICENSE"
}
