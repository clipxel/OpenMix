#!/bin/sh
# Builds the FFmpeg libraries OpenMix uses to read every audio and video format: decoders, demuxers,
# the resampler and the image scaler only (no encoders, no network, no programs), shared, under the
# LGPL (never --enable-gpl).
#
#   scripts/build-ffmpeg.sh <ffmpeg source folder> <install prefix> [extra configure options…]
#
# The same options on macOS, Windows (MSYS2 / MinGW) and Linux, so every system reads the same formats.
set -eu
SRC=$1; PREFIX=$2; shift 2

# Audio decoders (lossy, lossless, DSD, broadcast, legacy, speech and every PCM / ADPCM variant).
DECODERS="aac,aac_fixed,aac_latm,ac3,ac3_fixed,eac3,alac,als,ape,atrac1,atrac3,atrac3al,atrac3p,atrac3pal,atrac9,\
cook,dca,dolby_e,dsd_lsbf,dsd_lsbf_planar,dsd_msbf,dsd_msbf_planar,dst,flac,g723_1,g729,gsm,gsm_ms,\
ilbc,imc,mace3,mace6,metasound,mlp,truehd,mp1,mp1float,mp2,mp2float,mp3,mp3float,mp3adu,mp3adufloat,mp3on4,mp3on4float,\
mpc7,mpc8,nellymoser,on2avc,opus,qcelp,qdm2,qdmc,ra_144,ra_288,ralf,sbc,shorten,sipr,speex,tak,truespeech,tta,\
twinvq,vorbis,wavpack,wmalossless,wmapro,wmav1,wmav2,wmavoice,xma1,xma2,amrnb,amrwb,binkaudio_dct,binkaudio_rdft,\
comfortnoise,dfpwm,dss_sp,evrc,fastaudio,ftr,hca,iac,interplay_dpcm,osq,rka,smackaud,wavarc,apac,pcm*,adpcm*,dpcm*,\
derf_dpcm,sol_dpcm,roq_dpcm,xan_dpcm,sdx2_dpcm,gremlin_dpcm,cbd2_dpcm,wady_dpcm"
# Video decoders, for the video mixer: what music videos, DVD rips, phones, cameras and old clips use.
VIDEO="h264,hevc,mpeg1video,mpeg2video,mpeg4,msmpeg4v1,msmpeg4v2,msmpeg4v3,wmv1,wmv2,wmv3,wmv3image,vc1,vc1image,\
vp3,vp5,vp6,vp6a,vp6f,vp8,vp9,theora,flv,h261,h263,h263i,h263p,mjpeg,mjpegb,prores,dnxhd,dvvideo,huffyuv,ffvhuff,ffv1,\
utvideo,rawvideo,cinepak,svq1,svq3,rv10,rv20,rv30,rv40,indeo2,indeo3,indeo4,indeo5,qtrle,gif,bmp,webp,tiff,hap,cfhd,magicyuv"
DECODERS="$DECODERS,$VIDEO"
PARSERS="aac,aac_latm,ac3,adx,amr,cook,dca,dolby_e,flac,gsm,mlp,mpegaudio,opus,sipr,tak,vorbis,xma,ftr,dvaudio,\
h261,h263,h264,hevc,mpeg4video,mpegvideo,vc1,vp3,vp8,vp9,mjpeg,gif,bmp,webp,cavsvideo,dnxhd,dvd_nav,rv34"

cd "$SRC"
./configure \
    --prefix="$PREFIX" \
    --enable-shared --disable-static \
    --disable-programs --disable-doc --disable-network \
    --disable-avdevice --disable-avfilter \
    --disable-autodetect --disable-everything \
    --enable-protocol=file \
    --enable-demuxers \
    --enable-decoder="$DECODERS" \
    --enable-parser="$PARSERS" \
    --enable-bsf=aac_adtstoasc,mp3_header_decompress,h264_mp4toannexb,hevc_mp4toannexb,vp9_superframe_split,mpeg4_unpack_bframes \
    --enable-swresample --enable-swscale \
    --disable-debug \
    "$@"
make -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
make install
