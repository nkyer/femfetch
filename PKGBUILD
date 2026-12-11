pkgname=femfetch
pkgver=1.0.0
pkgrel=1
pkgdesc='A blazing-fast system fetch for Linux written in C, configured with a single text file.'
arch=('x86_64' 'aarch64')
url='https://github.com/nkyer/femfetch'
license=('MIT')
depends=('glibc' 'hwdata')
makedepends=('gcc' 'make' 'stb')
source=("$pkgname-$pkgver.tar.gz::$url/archive/refs/tags/v$pkgver.tar.gz")
sha256sums=('SKIP')

build() {
  cd "$pkgname-$pkgver"
  make
}

package() {
  cd "$pkgname-$pkgver"
  make DESTDIR="$pkgdir" PREFIX=/usr install
}
