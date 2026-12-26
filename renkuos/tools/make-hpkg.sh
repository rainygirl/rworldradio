#!/bin/sh
# Makes the pkgman package from dist/<arch>/rworldradio (tools/cross-build.sh,
# resources attached), the station list in ../shared/data, and the READMEs,
# LICENSE and THIRD-PARTY-NOTICES.md of this checkout:
#
#   tools/make-hpkg.sh arm64|x86_64|x86 [version]
#
# The version defaults to packaging/VERSION. Writes
# dist/rworldradio-<version>-<arch>.hpkg (for x86, the x86_gcc2 hybrid's
# secondary architecture: dist/rworldradio_x86-<version>-x86_gcc2.hpkg,
# requiring the _x86 libraries) with the Linux build of RenkuOS's
# `package` tool in a container. The package holds
#
#   apps/R WorldRadio/R WorldRadio                 the program
#   apps/R WorldRadio/data/                        countries.json, countries/
#   data/deskbar/menu/Applications/R WorldRadio    -> the program
#   documentation/packages/rworldradio/            README*.md, LICENSE, notices
#
# and file attributes on the program only: its resources as attributes and
# BEOS:TYPE, what mimeset gives it on RenkuOS. Without BEOS:TYPE, Tracker
# and Deskbar show the generic program icon although the icon is among the
# resources, and pkgman installs the program read-only, so nothing can add
# them later.
#
#   COMPRESSION    package heap compression, default zlib (as the published
#                  packages; zstd heaps once had trouble on the arm64 kernel)
#   CONTAINER      default haiku-builder
#   GENERATED      default /root/renku-arm64-work/generated.arm64
#   PACKAGE_TOOL   default: that build tree's
set -e

ARCH="$1"
HERE="$(cd "$(dirname "$0")/.." && pwd)"
VERSION="${2:-$(cat "$HERE/packaging/VERSION")}"
CONTAINER="${CONTAINER:-haiku-builder}"
GENERATED="${GENERATED:-/root/renku-arm64-work/generated.arm64}"
PACKAGE_TOOL="${PACKAGE_TOOL:-$GENERATED/objects/linux/arm64/release/tools/package/package}"
COMPRESSION="${COMPRESSION:-zlib}"
NAME=rworldradio
DATA="$HERE/../shared/data"

case "$ARCH" in
	arm64|x86_64) PKGARCH=$ARCH ;;
	x86) PKGARCH=x86_gcc2; NAME=rworldradio_x86 ;;
	*) echo "usage: $0 arm64|x86_64|x86 [version]" >&2; exit 1 ;;
esac
case "$VERSION" in
	*-*) ;;
	*) echo "$0: the version needs a revision, as in 1.0.1-1" >&2; exit 1 ;;
esac

BIN="$HERE/dist/$ARCH/rworldradio"
[ -f "$BIN" ] || { echo "$0: no $BIN -- run tools/cross-build.sh $ARCH first" >&2; exit 1; }
grep -q 'application/x-vnd.RWorldRadio-Radio' "$BIN" \
	|| { echo "$0: $BIN has no resources -- build it with tools/cross-build.sh" >&2; exit 1; }
[ -f "$DATA/countries.json" ] && [ -d "$DATA/countries" ] \
	|| { echo "$0: no station list in $DATA" >&2; exit 1; }

# The program's own version (app_version in src/app.rdef) should be the
# package's.
RDEF_VERSION=$(awk '
	/^resource app_version/ { on = 1 }
	on && /major/ { gsub(/[^0-9]/, ""); ma = $0 }
	on && /middle/ { gsub(/[^0-9]/, ""); mi = $0 }
	on && /minor/ { gsub(/[^0-9]/, ""); mn = $0; print ma "." mi "." mn; exit }
' "$HERE/src/app.rdef")
[ "$RDEF_VERSION" = "${VERSION%-*}" ] \
	|| echo "$0: warning: src/app.rdef says $RDEF_VERSION, the package ${VERSION%-*}" >&2

FILE="$NAME-$VERSION-$PKGARCH.hpkg"
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/rworldradio-hpkg.XXXXXX")"
REMOTE="/tmp/rworldradio-hpkg.$$"
trap 'rm -rf "$STAGE"; docker exec "$CONTAINER" rm -rf "$REMOTE" 2> /dev/null' EXIT

# The name Tracker and Deskbar show. Up to 1.0.2 it was RWorldRadio; the
# signature, the package name and the settings and data directories
# (~/config/settings/RWorldRadio, non-packaged/data/RWorldRadio) keep that.
APP="R WorldRadio"
D="$STAGE/root"
mkdir -p "$D/apps/$APP" "$D/data/deskbar/menu/Applications" \
	"$D/documentation/packages/$NAME"
cp "$BIN" "$D/apps/$APP/$APP"
( cd "$DATA" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - countries.json countries ) \
	| ( mkdir -p "$D/apps/$APP/data" && cd "$D/apps/$APP/data" && tar xf - )
ln -s "../../../../apps/$APP/$APP" "$D/data/deskbar/menu/Applications/$APP"
cp "$HERE"/README*.md "$HERE/LICENSE" "$HERE/THIRD-PARTY-NOTICES.md" \
	"$D/documentation/packages/$NAME/"
find "$D" -type d -exec chmod 755 {} +
find "$D" -type f -exec chmod 644 {} +
chmod 755 "$D/apps/$APP/$APP"

# For x86 the package is the secondary architecture's: named rworldradio_x86,
# providing rworldradio too, and needing the _x86 system and OpenSSL.
awk -v version="$VERSION" -v provides="${VERSION%-*}" -v arch="$PKGARCH" \
	-v secondary="$([ "$ARCH" = x86 ] && echo x86)" '{
		gsub(/@VERSION@/, version); gsub(/@PROVIDES_VERSION@/, provides)
		gsub(/@ARCH@/, arch)
		if (secondary != "") {
			if ($1 == "name") $0 = "name\t\trworldradio_x86"
			if ($1 == "provides") {
				print; print "\trworldradio_x86 = " provides; next
			}
			if ($1 == "requires") requires = 1
			else if (requires && $1 == "}") {
				requires = 0; print
				print "replaces {"; print "\trworldradio"; print "}"; next
			} else if (requires) $0 = $0 "_x86"
		}
		print
	}' "$HERE/packaging/PackageInfo.in" > "$D/.PackageInfo"

docker exec "$CONTAINER" mkdir -p "$REMOTE/root"
COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$D" . \
	| docker exec -i "$CONTAINER" tar xf - --no-same-owner -C "$REMOTE/root"
# The Linux build of `package` reads file attributes from the build tree's
# attribute emulation, $GENERATED/attributes/<inode>/, which keeps the
# attributes of deleted files: a new file that gets such an inode would carry
# a stranger's BEOS:TYPE into the package. So the tool runs with a private
# copy of its libraries whose emulation uses an empty directory of this run:
# only the attributes given here go into the package, and the shared
# database is neither read nor changed. The path in the library is replaced by one of the same
# length.
docker exec -i "$CONTAINER" sh -s "$(dirname "$PACKAGE_TOOL")/../../../../lib" "$REMOTE" <<'EOS'
set -e
mkdir -p "$2/lib" && cp "$1"/*.so "$2/lib/"
old=$(grep -ao '/[[:alnum:]/._-]*/attributes' "$2/lib/libroot_build.so" | head -1)
new="$2/a"; while [ ${#new} -lt ${#old} ]; do new="${new}a"; done
[ -n "$old" ] && [ ${#new} -eq ${#old} ] || { echo "cannot redirect $old" >&2; exit 1; }
OLD=$old NEW=$new perl -0777 -pi -e 's/\Q$ENV{OLD}\E\0/$ENV{NEW}\0/' "$2/lib/libroot_build.so"
grep -q "$new" "$2/lib/libroot_build.so" && mkdir "$new"
EOS
docker exec "$CONTAINER" sh -c "
	set -e
	export LD_LIBRARY_PATH='$REMOTE/lib'
	T=\$(dirname '$PACKAGE_TOOL')/..
	cd '$REMOTE/root'
	\$T/resattr/resattr -O -o 'apps/$APP/$APP' 'apps/$APP/$APP'
	\$T/settype -t application/x-vnd.Be-elfexecutable 'apps/$APP/$APP'
	'$PACKAGE_TOOL' create -q -z $COMPRESSION '../$FILE'
	others=\$('$PACKAGE_TOOL' list -a '../$FILE' | grep -B1 '^ *<' | grep -v '^ *<' | grep -v '^--' | grep -v '^ *$APP  *[0-9]' || true)
	if [ -n \"\$others\" ]; then
		echo 'files other than the program have attributes:' >&2
		echo \"\$others\" >&2; exit 1
	fi
	'$PACKAGE_TOOL' list -a '../$FILE' | grep -q 'BEOS:TYPE' \
		|| { echo 'the program has no BEOS:TYPE' >&2; exit 1; }"
docker cp "$CONTAINER:$REMOTE/$FILE" "$HERE/dist/$FILE"
echo "$HERE/dist/$FILE"
