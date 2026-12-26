#!/usr/bin/env bash
# Build the slim FFmpeg runtime bundled beside crossfade.exe on Windows.
#
# It keeps the codecs and containers the app actually uses (YouTube audio +
# AVC/VP9/AV1 video, local audio formats, remux downloads, MP3 export and
# auto-sync's f32le decode) and drops the encoders/codec libraries that made
# the stock MSYS2 ffmpeg DLL closure huge.  The shared libraries keep the same
# major sonames as MSYS2's FFmpeg 9.1 so the stock libmpv-2.dll keeps working.
#
# Usage: build-slim-ffmpeg.sh OUT_DIR [WORK_DIR]

set -euo pipefail

OUT_DIR="${1:-}"
WORK_DIR="${2:-build/ffmpeg-slim}"
if [ -z "$OUT_DIR" ]; then
    echo "usage: $0 OUT_DIR [WORK_DIR]" >&2
    exit 2
fi

FFMPEG_VERSION=9.1
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VERSION}.tar.xz"
FFMPEG_SHA256="1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433"

export PATH="/ucrt64/bin:/usr/bin:$PATH"
export PKG_CONFIG_PATH="/ucrt64/lib/pkgconfig:/ucrt64/share/pkgconfig"

mkdir -p "$WORK_DIR"
WORK_DIR="$(cd "$WORK_DIR" && pwd)"
mkdir -p "$OUT_DIR"
OUT_DIR="$(cd "$OUT_DIR" && pwd)"
TAR="$WORK_DIR/ffmpeg-${FFMPEG_VERSION}.tar.xz"
SRC="$WORK_DIR/ffmpeg-${FFMPEG_VERSION}"
BUILD="$WORK_DIR/build-shared"

if [ ! -f "$TAR" ]; then
    echo "[slim-ffmpeg] downloading FFmpeg ${FFMPEG_VERSION}"
    curl -L --fail --retry 3 -o "$TAR.part" "$FFMPEG_URL"
    mv "$TAR.part" "$TAR"
fi
echo "${FFMPEG_SHA256}  ${TAR}" | sha256sum -c -

if [ ! -d "$SRC" ]; then
    echo "[slim-ffmpeg] extracting"
    tar -xf "$TAR" -C "$WORK_DIR"
fi

mkdir -p "$BUILD"
cd "$BUILD"

echo "[slim-ffmpeg] configuring"
"$SRC/configure" \
    --prefix="$WORK_DIR/install" \
    --target-os=mingw32 \
    --arch=x86_64 \
    --cc=gcc --cxx=g++ \
    --pkg-config=pkg-config \
    --enable-shared --disable-static \
    --disable-debug --disable-doc --disable-stripping \
    --disable-autodetect \
    --disable-ffplay --disable-ffprobe \
    --disable-decoders --disable-encoders --disable-muxers --disable-demuxers \
    --disable-parsers --disable-bsfs --disable-protocols --disable-hwaccels \
    --disable-indevs --disable-outdevs \
    --enable-gpl --enable-version3 \
    --enable-zlib --enable-gnutls --enable-libcurl \
    --enable-libdav1d --enable-libvpx --enable-libopus --enable-libmp3lame --enable-libvorbis \
    --enable-d3d11va --enable-dxva2 \
    --enable-decoder=aac,aac_latm,alac,flac,mp3,mp3float,mp2,mp2float,opus,libopus,vorbis,libvorbis,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,pcm_f64le,pcm_u8,pcm_s16be,pcm_s24be,pcm_s32be,pcm_alaw,pcm_mulaw,mp3adu,mp3on4,h264,hevc,vp8,vp9,av1,libdav1d,libvpx_vp8,libvpx_vp9,mpeg4,mpeg2video,rawvideo,wrapped_avframe \
    --enable-encoder=libmp3lame,pcm_s16le,pcm_s24le,pcm_s32le,pcm_f32le,wrapped_avframe \
    --enable-demuxer=mov,matroska,ogg,mp3,flac,wav,aac,hls,dash,mpegts,concat,data \
    --enable-muxer=mp3,mp4,mov,ipod,matroska,webm,ogg,opus,oga,flac,wav,pcm_f32le,null,adts \
    --enable-parser=aac,flac,mpegaudio,opus,vorbis,h264,hevc,av1,vp8,vp9,mpeg4video,mpegvideo \
    --enable-bsf=aac_adtstoasc,h264_mp4toannexb,hevc_mp4toannexb,vp9_superframe,vp9_superframe_split,vp9_metadata,av1_frame_merge,av1_frame_split,av1_metadata,extract_extradata,null,remove_extradata,opus_metadata \
    --enable-protocol=file,pipe,http,https,tls,tcp,udp,rtp,crypto,data,concat,httpproxy \
    --enable-hwaccel=h264_d3d11va,h264_d3d11va2,h264_dxva2,hevc_d3d11va,hevc_d3d11va2,hevc_dxva2,vp9_d3d11va,vp9_dxva2,av1_d3d11va,av1_d3d11va2,av1_dxva2,mpeg2_d3d11va,mpeg2_dxva2
# Built-in filters stay enabled (no --disable-filters) so mpv's lavfi audio
# chain and video path have everything they may ask for; --disable-autodetect
# keeps external filter-only libraries out.

JOBS="${JOBS:-$(nproc)}"
echo "[slim-ffmpeg] building with -j${JOBS}"
make -j"$JOBS"

cp "$BUILD/ffmpeg.exe" "$OUT_DIR/"
for f in \
    libavcodec/avcodec-63.dll \
    libavdevice/avdevice-63.dll \
    libavfilter/avfilter-12.dll \
    libavformat/avformat-63.dll \
    libavutil/avutil-61.dll \
    libswresample/swresample-7.dll \
    libswscale/swscale-10.dll; do
    cp "$BUILD/$f" "$OUT_DIR/"
done

echo "[slim-ffmpeg] runtime staged in $OUT_DIR"
ls -lh "$OUT_DIR"/ffmpeg.exe "$OUT_DIR"/*.dll
