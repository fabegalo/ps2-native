#!/usr/bin/env bash
# Intel Homebrew builds the full encoder stack from source. PS2Recomp's MPEG.cpp
# needs the MPEG video parser and decoder, plus the SDK's five shared libraries.
set -euo pipefail
version=9.1
sha256=1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433
prefix="${RUNNER_TEMP:?}/ps2n-ffmpeg"
cd "$RUNNER_TEMP"
archive="ffmpeg-$version.tar.xz"
curl -fsSL --retry 3 "https://ffmpeg.org/releases/$archive" -o "$archive"
echo "$sha256  $archive" | shasum -a 256 -c -
tar -xf "$archive"
cd "ffmpeg-$version"
./configure --prefix="$prefix" --enable-shared --disable-static \
    --disable-doc --disable-programs --disable-autodetect --disable-network \
    --disable-avdevice --disable-avfilter --disable-everything \
    --enable-decoder=mpeg1video,mpeg2video --enable-parser=mpegvideo
make -j3 install
export PKG_CONFIG_PATH="$prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
pkg-config --modversion libavcodec libavformat libavutil libswscale libswresample

# Test the installed libraries, including parser registration, before the C++ build.
cc -x c - -o check-mpeg $(pkg-config --cflags --libs libavcodec) <<'EOF'
#include <libavcodec/avcodec.h>
int main(void) {
    AVCodecParserContext *parser = av_parser_init(AV_CODEC_ID_MPEG2VIDEO);
    if (!parser) return 1;
    av_parser_close(parser);
    return avcodec_find_decoder(AV_CODEC_ID_MPEG2VIDEO) ? 0 : 1;
}
EOF
./check-mpeg
echo "PKG_CONFIG_PATH=$PKG_CONFIG_PATH" >> "${GITHUB_ENV:?}"
