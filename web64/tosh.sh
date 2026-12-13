#!/bin/sh
# Builds tosh (GNU bash 5.3 with its graphics builtins, GPL-3.0-or-later) from the sources in web64/tosh,
# the way its package.sh does, and packs it as /usr/... for the image.
#   sh web64/tosh.sh OUT.tar.gz      needs libncurses-dev libpng-dev libjpeg-dev libfreetype-dev zlib1g-dev bison
set -e
SRC=$(cd "$(dirname "$0")/tosh" && pwd); OUT=$(realpath -m "$1"); W=$(mktemp -d); cd "$W"
curl -fsSL -o bash.tar.gz https://ftp.gnu.org/gnu/bash/bash-5.3.tar.gz
echo "0d5cd86965f869a26cf64f4b71be7b96f90a3ba8b3d74e27e8e9d9d5550f31ba  bash.tar.gz" | sha256sum -c -
mkdir tree pkg; tar xzf bash.tar.gz -C tree --strip-components=1; cp "$SRC/tosh.def" tree/builtins/; cd tree
sed -i 's|\$(srcdir)/ulimit.def |$(srcdir)/tosh.def $(srcdir)/ulimit.def |; s/ ulimit\.o umask\.o / tosh.o ulimit.o umask.o /' builtins/Makefile.in
sed -i 's|^#define DEFAULT_BASHRC "~/.bashrc"|#define DEFAULT_BASHRC "~/.toshrc"\n#define SYS_BASHRC "/usr/lib/tosh/toshrc"|' config-top.h
sed -i '/^    maybe_save_shell_history ();$/{n;a\
\
  if (interactive_shell \&\& subshell_environment == 0)\
    {\
      extern int gfxreset_builtin (WORD_LIST *);\
      gfxreset_builtin ((WORD_LIST *) NULL);\
    }
}' shell.c
grep -q '/usr/lib/tosh/toshrc' config-top.h && grep -q gfxreset_builtin shell.c && grep -q 'tosh\.o' builtins/Makefile.in
./configure -q --prefix=/usr --without-bash-malloc >configure.log
make -j"$(nproc)" LOCAL_LIBS="-lpng -ljpeg -lm -lfreetype -lz" LOCAL_CFLAGS="-I/usr/include/freetype2" >make.log 2>&1 || { grep -i error make.log | head -30; exit 1; }
P="$W/pkg/usr"
install -Dm755 bash "$P/bin/tosh"; strip "$P/bin/tosh"
install -Dm644 "$SRC/toshrc" "$P/lib/tosh/toshrc"
install -Dm644 COPYING "$P/share/licenses/tosh/COPYING"
# GPL: the changes travel with it.
mkdir -p "$P/share/tosh/source" "$P/share/tosh/fonts"
cp "$SRC"/README "$SRC"/tosh.def "$SRC"/plugin.c "$SRC"/package.sh "$P/share/tosh/source/"
cp "$SRC"/fonts/* "$P/share/tosh/fonts/"
tar -C "$W/pkg" --owner=0 --group=0 -czf "$OUT" usr
rm -rf "${W:?}"; ls -l "$OUT"
