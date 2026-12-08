#!/bin/sh
# Cross-compile the RenkuMobileOS edition of rworldradio for arm64 in a
# container holding a Haiku arm64 build tree, producing
# dist/arm64/rworldradio. The playback engine and the station list code are
# the RenkuOS port's (../renkuos/src); only the interface lives here.
#
#   tools/cross-build.sh
#
#   ARM64_CONTAINER   default haiku-builder
#   ARM64_GENERATED   default /root/renku-arm64-work/generated.arm64
set -e

HERE="$(cd "$(dirname "$0")/.." && pwd)"
REPO="$(cd "$HERE/.." && pwd)"
OUT="$HERE/dist/arm64"
mkdir -p "$OUT"

# the interface, then the engine from renkuos/src. One line each: they are
# expanded inside the container's sh -c script.
UI="main RadioWindow RadioView KeyboardView"
ENGINE="RadioPlayer StationCache NetworkFetch DataSetRepository JsonValue M3u8Parser TsDemuxer HlsAdapterIO HttpAudioIO HttpClient Mp3StreamDecoder AacStreamDecoder StreamSniffer"
CXXFLAGS="-O2 -Wall -Wno-multichar -std=c++11 -D_GLIBCXX_USE_CXX11_ABI=1 -DHAIKU_HAS_OPENSSL -DHAIKU_BURL_HAS_BOOL_CTOR -DRWORLDRADIO_EMBEDDED_MP3"

CONTAINER="${ARM64_CONTAINER:-haiku-builder}"
GEN="${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}"
P="$GEN/objects/haiku/arm64/packaging/packages_build/minimum"
WORK="/tmp/rworldradio-mobile-$$"
( cd "$REPO" && COPYFILE_DISABLE=1 tar cf - renkuos/src renkumobileos/src ) \
	| docker exec -i "$CONTAINER" sh -c "
		set -e
		mkdir -p $WORK/sysroot/boot/system $WORK/lib && cd $WORK && tar xf -
		ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop $WORK/sysroot/boot/system/develop
		SYSLIBS=\$(ls -d $GEN/build_packages/gcc_syslibs-*-arm64/lib | head -1)
		ln -sfn \$SYSLIBS/libstdc++.so.6 $WORK/lib/libstdc++.so
		ln -sfn \$SYSLIBS/libgcc_s.so.1 $WORK/lib/libgcc_s.so
		SSL=\$(ls -d $GEN/build_packages/openssl3-*-arm64 | head -1)
		CXX=\"$GEN/cross-tools-arm64/bin/aarch64-unknown-haiku-g++ --sysroot=$WORK/sysroot\"
		D=$WORK/sysroot/boot/system/develop
		E=renkuos/src
		FDK=\$E/thirdparty/fdk-aac
		FDK_INC=
		for d in libAACdec libSBRdec libFDK libMpegTPDec libPCMutils libSYS libArithCoding libDRCdec libSACdec; do
			FDK_INC=\"\$FDK_INC -I\$FDK/\$d/include -I\$FDK/\$d/src\"
		done
		for f in \$FDK/*/src/*.cpp; do
			\$CXX -c \$f \$FDK_INC -O2 -w -std=c++11 -D_GLIBCXX_USE_CXX11_ABI=1 \
				-o fdk_\$(basename \$f .cpp).o >&2
		done
		INC=\"-Irenkumobileos/src -I\$E \$FDK_INC -I\$D/headers/private/netservices -I\$D/headers/private/media/experimental -I\$D/headers/private/shared -I\$SSL/develop/headers\"
		for s in $ENGINE; do
			\$CXX -c \$E/\$s.cpp $CXXFLAGS \$INC -o \$s.o >&2
		done
		for s in $UI; do
			\$CXX -c renkumobileos/src/\$s.cpp $CXXFLAGS \$INC -o ui_\$s.o >&2
		done
		\$CXX -o rworldradio *.o -Xlinker -soname=_APP_ \
			\$D/lib/libnetservices.a \$D/lib/libshared.a \
			-L$P/hpkg_-haiku.hpkg/contents/lib \
			-L$GEN/objects/haiku/arm64/release/kits/media \
			-L\$SSL/develop/lib -L$WORK/lib \
			-lbe -lnetwork -lbnetapi -lmedia -lssl -lcrypto >&2
		# signature, single launch, the icon
		RC=$GEN/objects/linux/arm64/release/tools/rc/rc
		XRES=$GEN/objects/linux/arm64/release/tools/xres
		export LD_LIBRARY_PATH=$GEN/objects/linux/lib
		\$RC -o app.rsrc renkumobileos/src/app.rdef >&2
		\$XRES -o rworldradio app.rsrc >&2
		tar cf - rworldradio
		rm -rf $WORK" \
	| tar xf - -C "$OUT"

file "$OUT/rworldradio"
