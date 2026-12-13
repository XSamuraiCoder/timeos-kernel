#!/bin/bash
# make tosh-VERSION.tpm: the tosh shell (/usr/bin/tosh) and the bash plugin (/usr/lib/tosh). Run build.sh first.
set -e
umask 022                       # tpm copies folder permissions onto the system: never group-writable
ver=1.5_2
src=$(cd "$(dirname "$0")" && pwd); work=$HOME/.cache/tosh-build; tree=$work/pkg-bash; pkg=$work/pkg
rm -rf "$tree" "$pkg"; mkdir -p "$tree"
tar -xzf "$work/bash-5.3.tar.gz" -C "$tree" --strip-components=1
cp "$src/tosh.def" "$tree/builtins/"
cd "$tree"
sed -i 's|\$(srcdir)/ulimit.def |$(srcdir)/tosh.def $(srcdir)/ulimit.def |; s/ ulimit\.o umask\.o / tosh.o ulimit.o umask.o /' builtins/Makefile.in
sed -i 's|^#define DEFAULT_BASHRC "~/.bashrc"|#define DEFAULT_BASHRC "~/.toshrc"\n#define SYS_BASHRC "/usr/lib/tosh/toshrc"|' config-top.h
sed -i '/^    maybe_save_shell_history ();$/{n;a\
\
  if (interactive_shell \&\& subshell_environment == 0)\
    {\
      extern int gfxreset_builtin (WORD_LIST *);\
      gfxreset_builtin ((WORD_LIST *) NULL);	/* tosh: give the console its font back */\
    }
}' shell.c
grep -q '/usr/lib/tosh/toshrc' config-top.h && grep -q gfxreset_builtin shell.c && grep -q 'tosh\.o' builtins/Makefile.in ||
  { echo "could not patch the bash source" >&2; exit 1; }
./configure -q --prefix=/usr --without-bash-malloc >configure.log 2>&1
make -j"$(nproc)" LOCAL_LIBS="-lpng -ljpeg -lm -lfreetype -lz" LOCAL_CFLAGS="-I/usr/include/freetype2" >make.log 2>&1 || { grep -iE 'error' make.log | head -30; exit 1; }
{ sed -n '/^#include <config.h>/,$p' "$src/tosh.def"; cat "$src/plugin.c"; } > tosh_plugin.c
gcc -shared -fPIC -O2 -w -DHAVE_CONFIG_H -DSHELL -I. -Iinclude -Ilib -Ibuiltins -o tosh.so tosh_plugin.c -I/usr/include/freetype2 -lpng -ljpeg -lfreetype -lz

install -Dm755 bash "$pkg/files/usr/bin/tosh"
install -Dm755 tosh.so "$pkg/files/usr/lib/tosh/tosh.so"
strip "$pkg/files/usr/bin/tosh" "$pkg/files/usr/lib/tosh/tosh.so"
install -m644 "$src/toshrc" "$src/tosh-plugin.bash" "$src/tpm.bash" "$src/tpm-hook.sh" "$pkg/files/usr/lib/tosh/"
install -Dm644 COPYING "$pkg/files/usr/share/licenses/tosh/COPYING"      # tosh is GNU bash, GPL 3
mkdir -p "$pkg/files/usr/share/tosh/source"                               # GPL: the changes travel with it
(cd "$src" && install -m644 README tosh.def plugin.c package.sh toshrc tosh-plugin.bash tpm.bash tpm-hook.sh "$pkg/files/usr/share/tosh/source/")
mkdir -p "$pkg/files/usr/share/tosh/fonts" "$pkg/files/usr/share/tosh/examples"
install -m644 "$src/examples/icons.tfont" "$pkg/files/usr/share/tosh/fonts/"
install -m644 "$src/material/MaterialIcons-Regular.ttf" "$pkg/files/usr/share/tosh/fonts/"
install -m644 "$src/material/LICENSE" "$pkg/files/usr/share/tosh/fonts/MaterialIcons-LICENSE"
install -m644 "$src"/examples/* "$src/DEVELOPING.md" "$pkg/files/usr/share/tosh/examples/"
mkdir -p "$pkg/scripts"
# tpm itself learns to use tosh on install; the trigger puts the line back if tpm is ever replaced
for s in post-install trigger; do echo 'sh /usr/lib/tosh/tpm-hook.sh' > "$pkg/scripts/$s"; done
cat > "$pkg/PKGINFO" <<INFO
name=tosh
version=$ver
desc="bash with drawn icons, pictures and charts, in terminals and on the text console; also a bash plugin; tpm uses it for progress bars"
depends="libpng libjpeg-turbo freetype zlib"
INFO
tar -C "$pkg" --owner=0 --group=0 --numeric-owner -czf "$src/tosh-$ver.tpm" PKGINFO files scripts
echo "built $src/tosh-$ver.tpm"

# keep tosh among timeOS's own packages, so a fresh repository build has it too
own=$HOME/Documents/Code/MyOS/linux-myos/packages/tosh
if [ -d "$(dirname "$own")" ]; then
  rm -rf "$own"; mkdir -p "$own"
  tar -xzf "$src/tosh-$ver.tpm" -C "$own"
  mv "$own/files" "$own/root"
  echo "copied into $own"
fi
