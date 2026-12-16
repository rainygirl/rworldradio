#!/bin/sh
# Makes the pkgman package from dist/<arch>/rworldradio (tools/cross-build.sh,
# resources attached), the station list in ../shared/data, and the READMEs,
# LICENSE and THIRD-PARTY-NOTICES.md of this checkout:
#
#   tools/make-hpkg.sh arm64|x86_64 [version]
#
# The version defaults to packaging/VERSION. Writes
# dist/rworldradio-<version>-<arch>.hpkg with the Linux build of RenkuOS's
# `package` tool in a container. The package holds
#
#   apps/RWorldRadio/RWorldRadio                   the program
#   apps/RWorldRadio/data/                         countries.json, countries/
#   data/deskbar/menu/Applications/RWorldRadio     -> the program
#   documentation/packages/rworldradio/            README*.md, LICENSE, notices
#
# and no file attributes: the program's signature, name and icon are its
# resources, and pkgman installs it read-only, so mimeset is not needed.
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
	arm64|x86_64) ;;
	*) echo "usage: $0 arm64|x86_64 [version]" >&2; exit 1 ;;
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

FILE="$NAME-$VERSION-$ARCH.hpkg"
STAGE="$(mktemp -d "${TMPDIR:-/tmp}/rworldradio-hpkg.XXXXXX")"
REMOTE="/tmp/rworldradio-hpkg.$$"
trap 'rm -rf "$STAGE"; docker exec "$CONTAINER" rm -rf "$REMOTE" 2> /dev/null' EXIT

D="$STAGE/root"
mkdir -p "$D/apps/RWorldRadio" "$D/data/deskbar/menu/Applications" \
	"$D/documentation/packages/$NAME"
cp "$BIN" "$D/apps/RWorldRadio/RWorldRadio"
( cd "$DATA" && COPYFILE_DISABLE=1 tar --no-xattrs -cf - countries.json countries ) \
	| ( mkdir -p "$D/apps/RWorldRadio/data" && cd "$D/apps/RWorldRadio/data" && tar xf - )
ln -s ../../../../apps/RWorldRadio/RWorldRadio "$D/data/deskbar/menu/Applications/RWorldRadio"
cp "$HERE"/README*.md "$HERE/LICENSE" "$HERE/THIRD-PARTY-NOTICES.md" \
	"$D/documentation/packages/$NAME/"
find "$D" -type d -exec chmod 755 {} +
find "$D" -type f -exec chmod 644 {} +
chmod 755 "$D/apps/RWorldRadio/RWorldRadio"

awk -v version="$VERSION" -v provides="${VERSION%-*}" -v arch="$ARCH" '{
		gsub(/@VERSION@/, version); gsub(/@PROVIDES_VERSION@/, provides)
		gsub(/@ARCH@/, arch); print
	}' "$HERE/packaging/PackageInfo.in" > "$D/.PackageInfo"

docker exec "$CONTAINER" mkdir -p "$REMOTE/root"
COPYFILE_DISABLE=1 tar --no-xattrs --no-mac-metadata -cf - -C "$D" . \
	| docker exec -i "$CONTAINER" tar xf - --no-same-owner -C "$REMOTE/root"
# The Linux build of `package` reads file attributes from the build tree's
# attribute emulation, $GENERATED/attributes/<inode>/, which keeps the
# attributes of files deleted without rm_attrs: a new file that gets such an
# inode would carry a stranger's BEOS:TYPE into the package. The staged files
# have none of their own, so whatever is kept under their inodes is cleared
# before and after.
docker exec "$CONTAINER" sh -c "
	set -e
	clear_attrs() { find '$REMOTE/root' -exec stat -c %i {} + | while read i; do case \$i in *[!0-9]*|'') ;; *) rm -rf '$GENERATED/attributes/'\$i ;; esac; done; }
	clear_attrs
	export LD_LIBRARY_PATH=$GENERATED/objects/linux/lib
	cd '$REMOTE/root' && '$PACKAGE_TOOL' create -q -z $COMPRESSION '../$FILE'
	clear_attrs"
docker cp "$CONTAINER:$REMOTE/$FILE" "$HERE/dist/$FILE"
echo "$HERE/dist/$FILE"
