pkgname="cuppajoe"
pkgver="0.9.3"
pkgrel="3"
pkgdesc="A hot cuppa joe"
url=https://github.com/Miroaja/cuppa
arch=("x86_64" "arm")
depends=("ncurses" "openmp")
makedepends=("cmake")
license=("GPL-3.0-or-later")
source=("$pkgname::git+https://github.com/Miroaja/cuppa.git")
sha512sums=("SKIP")

build() {
  cd $pkgname
  cmake -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr
  cmake --build build
}

package() {
  cd $pkgname
  DESTDIR="$pkgdir" cmake --install build
}
