# <img src="icon.png" width="32" height="32" alt=""> R World Radio for RenkuOS (HaikuOS)

English · [한국어](README.ko.md)

![R World Radio on RenkuOS](screenshot.png)

Native internet radio player for RenkuOS (HaikuOS), on x86_gcc2, x86_64 and
arm64.

## Installing with pkgman

Add the repository once, then install:

```sh
pkgman add-repo https://pkgman.rainygirl.com/$(getarch -p)
pkgman install rworldradio
```

On a 32-bit x86_gcc2 image the app is built against the x86 secondary
toolchain, so the package is named `rworldradio_x86`:

```sh
pkgman install rworldradio_x86
```

It appears in Deskbar's **Applications** menu as **RWorldRadio**.

If `pkgman add-repo` fails with `Operation not supported`, the network kit of
that image has no TLS; use `http://` instead of `https://`.

## Building from source

On Haiku, with the SDK that any standard install ships under
`/boot/system/develop/`:

```sh
make                 # -> objects.<arch>-<compiler>-release/rworldradio
./install.sh         # builds, then links it into Deskbar's Applications menu
```

`install.sh` links the station list from `../shared/data`, so keep this checkout
where it is. The first install may need a reboot before the menu entry shows up.

The arm64 native build has no makefile-engine; use `./build-arm64.sh` there.

### Cross-building the pkgman packages

The arm64, x86_64 and x86_gcc2 packages are built on a workstation with Docker,
in containers that hold a RenkuOS build tree (gcc 13; see the top of each script
for the containers and paths it expects):

```sh
tools/cross-build.sh arm64     # -> dist/arm64/rworldradio, resources attached
tools/cross-build.sh x86_64    # -> dist/x86_64/rworldradio
tools/make-hpkg.sh arm64       # -> dist/rworldradio-<version>-arm64.hpkg
tools/make-hpkg.sh x86_64      # -> dist/rworldradio-<version>-x86_64.hpkg
tools/cross-build.sh x86       # -> dist/x86/rworldradio (x86_gcc2 hybrid)
tools/make-hpkg.sh x86         # -> dist/rworldradio_x86-<version>-x86_gcc2.hpkg
```

The version comes from `packaging/VERSION` (or a second argument), the package
description from `packaging/PackageInfo.in`; keep `app_version` in
`src/app.rdef` in step. The station list is taken from `../shared/data`.
`cross-build.sh` refuses a program with its own copy of the C++ unwinder (a
cross gcc whose libgcc was not fixed: C++ exceptions would never be caught), and
pins the build date to the last commit, so a clean checkout builds the same
bytes again.

## Keeping the station list current

```sh
python3 ../shared/tools/update_stations_db.py
```

Run this on a machine with internet access; the app itself never does it.

## License

MIT - see [LICENSE](LICENSE). The arm64 build includes minimp3 and FDK-AAC; see
[THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).

## AI disclosure

Claude was used in the development of this program.
