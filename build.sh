#!/bin/bash
# build.sh ds|n64 NAME prof|off [extra flags]: one core for the Xbox One S with mingw. Output out/NAME.dll (stripped) and out/NAME.debug.dll
set -eu; H=$PWD; K=$1; N=$2; S=$3; EXTRA=${4:-}; mkdir -p out; CC=x86_64-w64-mingw32-gcc-posix; CXX=x86_64-w64-mingw32-g++-posix
$CC -O2 -c $([ $S = prof ] && echo sampler.c || echo sampler-off.c) -o sampler-$N.o
if [ $K = ds ]; then
  [ -d ds ] || { git clone -q https://github.com/libretro/desmume2015.git ds; git -C ds checkout -q 422b688; git -C ds apply $H/patches/ds.patch; }
  cd ds/desmume; OPT="-O3 -g1 -march=x86-64-v2 -mtune=btver2 $EXTRA"; make -f Makefile.libretro clean >/dev/null 2>&1 || true
  CFLAGS="$OPT" CXXFLAGS="$OPT" LDFLAGS="-static-libgcc -static-libstdc++ $H/sampler-$N.o -Wl,-Bstatic -lwinpthread -Wl,-Bdynamic $EXTRA" make -f Makefile.libretro -j$(nproc) platform=win CC=$CC CXX=$CXX DESMUME_JIT=1 > $H/out/$N.log 2>&1 || { grep -E "error|Error|undefined" $H/out/$N.log | head -20; exit 1; }
  D=desmume2015_libretro.dll
else
  [ -d n64 ] || { git clone -q https://github.com/libretro/mupen64plus-libretro-nx.git n64; git -C n64 checkout -q 8623e49; git -C n64 apply $H/patches/n64.patch; }
  mkdir -p angle/include; cp -r /usr/include/EGL /usr/include/GLES2 /usr/include/GLES3 /usr/include/KHR angle/include/
  cd n64; OPT="-O3 -g1 -march=x86-64-v2 -mtune=btver2 -fno-omit-frame-pointer $EXTRA"; make clean >/dev/null 2>&1 || true
  make -j$(nproc) MSYSTEM=MINGW64 platform=win CC="$CC -I$H/angle/include $OPT" CXX="$CXX -I$H/angle/include $OPT" AR=x86_64-w64-mingw32-ar GLES3=1 FORCE_GLES3=1 HAVE_PARALLEL_RDP=0 HAVE_PARALLEL_RSP=0 HAVE_THR_AL=0 \
    GL_LIB="-L$H/angle/lib -lGLESv2 $H/sampler-$N.o" EGL_LIB="-L$H/angle/lib -lEGL" > $H/out/$N.log 2>&1 || { grep -E "error|Error|undefined" $H/out/$N.log | head -20; exit 1; }
  D=mupen64plus_next_libretro.dll
fi
cp $D $H/out/$N.debug.dll; x86_64-w64-mingw32-strip -o $H/out/$N.dll $D; ls -la $H/out; x86_64-w64-mingw32-objdump -p $D | sed -n "s/.*DLL Name: //p" | sort -u | tr "\n" " "
