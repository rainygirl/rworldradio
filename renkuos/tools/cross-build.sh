#!/bin/sh
# Cross-compile rworldradio for x86_64, arm64 or the x86_gcc2 hybrid's x86
# secondary architecture on a workstation with Docker, producing
# dist/<arch>/rworldradio with its resources (src/app.rdef) attached - the
# program tools/make-hpkg.sh packages as "apps/R WorldRadio/R WorldRadio".
# Nothing has to run on Haiku itself (x86_gcc2 can also still be built
# natively with `setarch x86 make`). All builds use a RenkuOS build tree
# inside a local Docker container, gcc 13:
#
#   tools/cross-build.sh arm64     the arm64 tree (haiku-builder)
#   tools/cross-build.sh x86_64    an x86_64 sysroot (haiku-chromium)
#   tools/cross-build.sh x86       the x86_gcc2h tree (vaio-p-builder), the
#                                  secondary x86 compiler; dist/x86/
#
#   ARM64_CONTAINER   default haiku-builder
#   ARM64_GENERATED   default /root/renku-arm64-work/generated.arm64
#   X64_CONTAINER     default haiku-chromium
#   X64_SYSROOT       default /root/sysroot-x64
#   X64_CXX           default /root/gen-x64/cross-tools-x86_64/bin/x86_64-unknown-haiku-g++
#   X86_CONTAINER     default vaio-p-builder
#   X86_GENERATED     default /vaio-p/work/generated.x86_gcc2h
#
# The cross gcc must link C++ programs against libgcc_s's unwinder, as
# RenkuOS's own gcc does: a toolchain whose libgcc.a still carries the
# unwinder (Haiku's stock cross-tools, e.g. the haiku/cross-compiler images)
# gives the program a private copy of it, and then no C++ exception thrown
# inside libstdc++ is ever caught. The arm64 tree and the x86_64 one have
# that fixed (renkuos-notes tools/fix-cross-libgcc.sh); the build checks the
# result: the program must need libgcc_s.so.1 and must not define
# _Unwind_RaiseException.
#
# Both builds talk TLS directly (HAIKU_HAS_OPENSSL), so the package must
# require lib:libssl and lib:libcrypto. RenkuOS's Url.h declares both
# BUrl(const char*) and BUrl(const char*, bool), hence HAIKU_BURL_HAS_BOOL_CTOR.
#
# FDK-AAC puts __DATE__ and __TIME__ into the arm64 program. They come from
# SOURCE_DATE_EPOCH, by default the time of the last commit of this directory,
# so a clean checkout builds the same bytes again; SOURCE_DATE_EPOCH= (empty)
# uses the time of the build.
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$HERE/dist/$ARCH"

ARM64_CONTAINER="${ARM64_CONTAINER:-haiku-builder}"
ARM64_GENERATED="${ARM64_GENERATED:-/root/renku-arm64-work/generated.arm64}"
X64_CONTAINER="${X64_CONTAINER:-haiku-chromium}"
X64_SYSROOT="${X64_SYSROOT:-/root/sysroot-x64}"
X64_CXX="${X64_CXX:-/root/gen-x64/cross-tools-x86_64/bin/x86_64-unknown-haiku-g++}"
X86_CONTAINER="${X86_CONTAINER:-vaio-p-builder}"
X86_GENERATED="${X86_GENERATED:-/vaio-p/work/generated.x86_gcc2h}"
if [ -z "${SOURCE_DATE_EPOCH+set}" ]; then
	SOURCE_DATE_EPOCH=$(git -C "$HERE" log -1 --format=%ct -- . 2>/dev/null || true)
fi

case "$ARCH" in
	arm64|x86_64|x86) ;;
	*) echo "usage: $0 x86_64|arm64|x86" >&2; exit 1 ;;
esac

require_container() {
	docker exec "$1" true 2>/dev/null \
		|| { echo "cross-build: container '$1' is not running" >&2; exit 1; }
}

sources() {
	( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - src )
}

# Same list as the makefile's SRCS. One line: it is expanded inside the
# container's sh -c script, where a newline would split the for loop.
SRCS="main App MainWindow Favorites LevelMeterView RadioPlayer StationCache NetworkFetch DataSetRepository JsonValue M3u8Parser TsDemuxer HlsAdapterIO HttpAudioIO HttpClient"
CXXFLAGS="-O2 -Wall -Wno-multichar -std=c++11 -D_GLIBCXX_USE_CXX11_ABI=1 -DHAIKU_HAS_OPENSSL"

mkdir -p "$OUT"
rm -f "$OUT/rworldradio"
case "$ARCH" in
x86_64)
	# The sysroot has RenkuOS's private headers, static kits and OpenSSL 3.
	require_container "$X64_CONTAINER"
	sources | docker exec -i -e SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" "$X64_CONTAINER" sh -c "
			set -e
			[ -n \"\$SOURCE_DATE_EPOCH\" ] || unset SOURCE_DATE_EPOCH
			W=/tmp/rworldradio-cross-\$\$
			mkdir -p \$W && cd \$W && tar xf -
			CXX=\"$X64_CXX --sysroot=$X64_SYSROOT\"
			D=$X64_SYSROOT/boot/system/develop
			for s in $SRCS; do
				\$CXX -c src/\$s.cpp $CXXFLAGS -DHAIKU_BURL_HAS_BOOL_CTOR -Isrc \
					-I\$D/headers/private/netservices \
					-I\$D/headers/private/media/experimental \
					-I\$D/headers/private/shared -o \$s.o >&2
			done
			\$CXX -o rworldradio *.o -Xlinker -soname=_APP_ \
				\$D/lib/libnetservices.a \$D/lib/libshared.a \
				-L\$D/lib -L$X64_SYSROOT/boot/system/lib \
				-lbe -ltracker -lnetwork -lbnetapi -lmedia -lssl -lcrypto >&2
			tar cf - rworldradio
			cd /; rm -rf \$W" \
		| tar xf - -C "$OUT"
	;;
x86)
	# The secondary x86 compiler of an x86_gcc2 hybrid tree, against the
	# haiku_x86 libraries (lib/x86), the shared headers and OpenSSL 3's x86
	# packages; the gcc 13 runtime comes from the tree's gcc_x86_syslibs.
	# develop/lib/x86 holds relative links into lib/x86 of another package,
	# so the sysroot is real directories with both in their usual places.
	require_container "$X86_CONTAINER"
	GEN="$X86_GENERATED"
	P="$GEN/objects/haiku/x86_gcc2/packaging/packages_build/regular"
	WORK="/tmp/rworldradio-cross-x86-$$"
	sources | docker exec -i -e SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" "$X86_CONTAINER" sh -c "
			set -e
			[ -n \"\$SOURCE_DATE_EPOCH\" ] || unset SOURCE_DATE_EPOCH
			mkdir -p $WORK && cd $WORK && tar xf -
			TOOLS=\$(ls -d $GEN/objects/linux/*/release/tools | head -1)
			PKG=\$TOOLS/package/package; [ -x \$PKG ] || PKG=\$TOOLS/package
			export LD_LIBRARY_PATH=$GEN/objects/linux/lib
			mkdir -p $WORK/ext
			for p in gcc_x86_syslibs_devel gcc_x86_syslibs openssl3_x86_devel openssl3_x86; do
				\$PKG extract -C $WORK/ext \$(ls $GEN/download/\$p-*.hpkg | head -1) >&2
			done
			unset LD_LIBRARY_PATH
			S=$WORK/sysroot/boot/system
			mkdir -p \$S/develop/lib
			ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop/headers \$S/develop/headers
			cp -a $P/hpkg_-haiku_x86_devel.hpkg/contents/develop/lib/x86 \$S/develop/lib/
			ln -sfn $P/hpkg_-haiku_x86.hpkg/contents/lib \$S/lib
			X86DEV=$P/hpkg_-haiku_x86_devel.hpkg/contents/develop
			H=\$S/develop/headers
			CXX=\"$GEN/cross-tools-x86/bin/i586-pc-haiku-g++ --sysroot=$WORK/sysroot\"
			for s in $SRCS; do
				\$CXX -c src/\$s.cpp $CXXFLAGS -DHAIKU_BURL_HAS_BOOL_CTOR -Isrc \
					-I\$X86DEV/headers -I$WORK/ext/develop/headers/x86 \
					-I\$H/private/netservices \
					-I\$H/private/media/experimental \
					-I\$H/private/shared -o \$s.o >&2
			done
			\$CXX -o rworldradio *.o -Xlinker -soname=_APP_ \
				\$S/develop/lib/x86/libnetservices.a \$S/develop/lib/x86/libshared.a \
				-B\$S/develop/lib/x86/ -L\$S/develop/lib/x86 \
				-L$WORK/ext/develop/lib/x86 -L$WORK/ext/lib/x86 \
				-lbe -ltracker -lnetwork -lbnetapi -lmedia -lssl -lcrypto \
				-lstdc++ -lgcc_s >&2
			tar cf - rworldradio
			cd /; rm -rf $WORK" \
		| tar xf - -C "$OUT"
	;;
arm64)
	# arm64 images have no media decoder add-ons, so MP3 (minimp3) and AAC
	# (FDK-AAC) are decoded in-process - see RWORLDRADIO_EMBEDDED_MP3.
	require_container "$ARM64_CONTAINER"
	GEN="$ARM64_GENERATED"
	P="$GEN/objects/haiku/arm64/packaging/packages_build/minimum"
	WORK="/tmp/rworldradio-cross-$$"
	sources | docker exec -i -e SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" "$ARM64_CONTAINER" sh -c "
			set -e
			[ -n \"\$SOURCE_DATE_EPOCH\" ] || unset SOURCE_DATE_EPOCH
			mkdir -p $WORK/sysroot/boot/system $WORK/lib && cd $WORK && tar xf -
			ln -sfn $P/hpkg_-haiku_devel.hpkg/contents/develop $WORK/sysroot/boot/system/develop
			SYSLIBS=\$(ls -d $GEN/build_packages/gcc_syslibs-*-arm64/lib | head -1)
			ln -sfn \$SYSLIBS/libstdc++.so.6 $WORK/lib/libstdc++.so
			ln -sfn \$SYSLIBS/libgcc_s.so.1 $WORK/lib/libgcc_s.so
			SSL=\$(ls -d $GEN/build_packages/openssl3-*-arm64 | head -1)
			CXX=\"$GEN/cross-tools-arm64/bin/aarch64-unknown-haiku-g++ --sysroot=$WORK/sysroot\"
			D=$WORK/sysroot/boot/system/develop
			FDK=src/thirdparty/fdk-aac
			FDK_INC=
			for d in libAACdec libSBRdec libFDK libMpegTPDec libPCMutils libSYS libArithCoding libDRCdec libSACdec; do
				FDK_INC=\"\$FDK_INC -I\$FDK/\$d/include -I\$FDK/\$d/src\"
			done
			for f in \$FDK/*/src/*.cpp; do
				\$CXX -c \$f \$FDK_INC -O2 -w -std=c++11 -D_GLIBCXX_USE_CXX11_ABI=1 \
					-o fdk_\$(basename \$f .cpp).o >&2
			done
			for s in $SRCS Mp3StreamDecoder AacStreamDecoder StreamSniffer; do
				\$CXX -c src/\$s.cpp $CXXFLAGS -DHAIKU_BURL_HAS_BOOL_CTOR -DRWORLDRADIO_EMBEDDED_MP3 \
					-Isrc \$FDK_INC \
					-I\$D/headers/private/netservices \
					-I\$D/headers/private/media/experimental \
					-I\$D/headers/private/shared \
					-I\$SSL/develop/headers -o \$s.o >&2
			done
			\$CXX -o rworldradio *.o -Xlinker -soname=_APP_ \
				\$D/lib/libnetservices.a \$D/lib/libshared.a \
				-L$P/hpkg_-haiku.hpkg/contents/lib \
				-L$GEN/objects/haiku/arm64/release/kits/media \
				-L\$SSL/develop/lib -L$WORK/lib \
				-lbe -ltracker -lnetwork -lbnetapi -lmedia -lssl -lcrypto >&2
			tar cf - rworldradio
			rm -rf $WORK" \
		| tar xf - -C "$OUT"
	;;
esac
[ -s "$OUT/rworldradio" ] || { echo "cross-build: no $OUT/rworldradio" >&2; exit 1; }

# The unwinder check (see the top), with the arm64 tree's container's
# readelf, which reads either architecture.
require_container "$ARM64_CONTAINER"
docker exec -i "$ARM64_CONTAINER" sh -c '
	f=$(mktemp); cat > "$f"; bad=0
	readelf -dW "$f" | grep -q "(NEEDED).*\[libgcc_s\.so\.1\]" \
		|| { echo "cross-build: rworldradio does not need libgcc_s.so.1" >&2; bad=1; }
	if readelf -sW "$f" | awk "\$7 != \"UND\" && \$8 ~ /^_Unwind_RaiseException(@|\$)/ { found = 1 } END { exit !found }"; then
		echo "cross-build: rworldradio defines _Unwind_RaiseException: a private unwinder, C++ exceptions will not be caught (fix the cross gcc with fix-cross-libgcc.sh)" >&2
		bad=1
	fi
	rm -f "$f"; exit $bad' < "$OUT/rworldradio" \
	|| { mv "$OUT/rworldradio" "$OUT/rworldradio.rejected"; exit 1; }
echo "cross-build: needs libgcc_s.so.1, no private unwinder"

# Signature, name, version and icon (src/app.rdef), attached with the arm64
# tree's host rc/xres, which handle any Haiku ELF.
( cd "$HERE" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - src/app.rdef -C "$OUT" rworldradio ) \
	| docker exec -i "$ARM64_CONTAINER" sh -c "
		set -e
		W=/tmp/rworldradio-res-\$\$; mkdir -p \$W && cd \$W && tar xf -
		T=$ARM64_GENERATED/objects/linux/arm64/release/tools
		RC=\$T/rc/rc; [ -x \$RC ] || RC=\$T/rc
		export LD_LIBRARY_PATH=$ARM64_GENERATED/objects/linux/lib
		\$RC -o app.rsrc src/app.rdef >&2
		\$T/xres -o rworldradio app.rsrc >&2
		tar cf - rworldradio; cd /; rm -rf \$W" \
	| tar xf - -C "$OUT"
chmod 755 "$OUT/rworldradio"
file "$OUT/rworldradio"
