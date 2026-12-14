#!/bin/sh
# Builds the small static FFmpeg of the add-on. Run by build.ps1.
# $1: FFmpeg source, $2: build folder, $3: install folder
set -e
# No AC-4 parser: it needs sync words, which some tuners leave out. The decoder takes both kinds.
SRC=$(cygpath -u "$1"); BUILD=$(cygpath -u "$2"); DEST=$(cygpath -u "$3")
mkdir -p "$BUILD/tmp"; cd "$BUILD"
export TMP="$BUILD/tmp" TEMP="$BUILD/tmp" TMPDIR="$BUILD/tmp"
"$SRC/configure" --toolchain=msvc --target-os=win64 --arch=x86_64 --disable-x86asm \
  --disable-everything --disable-doc --disable-programs --disable-autodetect --disable-network \
  --disable-avdevice --disable-avfilter --disable-swscale --enable-static --disable-shared \
  --extra-cflags=-MD --enable-demuxer=mpegts --enable-decoder=ac4,hevc,h264,mpeg2video \
  --enable-parser=hevc,h264,mpegvideo,ac3,aac,aac_latm,mpegaudio --enable-bsf=extract_extradata \
  --prefix="$DEST" > configure.log 2>&1 || { tail -15 configure.log; exit 1; }
make -j"$(nproc)" > make.log 2>&1 || { grep -E "error|\*\*\*" make.log | head; exit 1; }
make install > install.log 2>&1
