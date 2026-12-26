## Haiku Generic Build Makefile ##
NAME = rworldradio
TYPE = APP
APP_MIME_SIG = application/x-vnd.RWorldRadio-Radio

SRCS = \
	src/main.cpp \
	src/App.cpp \
	src/MainWindow.cpp \
	src/Favorites.cpp \
	src/LevelMeterView.cpp \
	src/RadioPlayer.cpp \
	src/StationCache.cpp \
	src/NetworkFetch.cpp \
	src/DataSetRepository.cpp \
	src/JsonValue.cpp \
	src/M3u8Parser.cpp \
	src/TsDemuxer.cpp \
	src/HlsAdapterIO.cpp \
	src/HttpAudioIO.cpp \
	src/HttpClient.cpp

# app_signature, app_name_catalog_entry (mimeset turns it into the SYS:NAME
# attribute, which is the name Deskbar's Applications menu sorts and shows -
# "R WorldRadio") and the app icon - see src/app.rdef.
RDEFS = src/app.rdef
RSRCS =

# network: low-level socket API (BNetworkInterface etc, os/net headers) -
#          NOT where BUrlRequest/BHttpRequest live, kept in case anything
#          else needs it.
# libnetservices.a: BUrlRequest/BHttpRequest/BUrlProtocolRoster/... - the
#          classic Url Kit implementation, a static archive, not part of
#          any shared lib (matches how HaikuDepot links against it). Only
#          NetworkFetch/RadioPlayer use this now (resolving a TuneIn
#          station's Tune.ashx link at play time) - StationCache reads the
#          bundled data/ dataset and touches the network for nothing.
# media:   BMediaFile / BMediaTrack / BSoundPlayer (Media Kit)
# be:      BApplication / BWindow / interface kit, and app_info/be_app for
#          StationCache to locate the data/ directory next to the binary
# tracker: BEntry / BPath support used by StationCache
# stdc++/supc++: makefile-engine does NOT link these automatically for
# TYPE=APP (see its STDCPPLIBS comment) - without them, anything needing an
# out-of-line libstdc++ symbol (e.g. vector reallocation, __throw_length_error)
# fails at link time even though most std::string/vector usage is inlined.
#
# The legacy x86 secondary architecture ("gcc2", BeOS-ABI-compatible,
# objects.x86-cc2-release) needs a completely different C++ runtime setup
# than the primary x86_64/gcc13 build:
# - plain "-lstdc++" resolves to /boot/system/lib/x86/libstdc++.so, which is
#   the MODERN gcc13 x86 build's libstdc++ (wrong ABI for gcc2 objects) - the
#   gcc2-ABI one is the ".r4"-suffixed file that sits directly in the normal
#   lib dirs (Haiku's convention for this specific legacy secondary arch),
#   found by searching: find /boot/system -iname "libstdc++*".
# - "-lsupc++" doesn't exist at all for gcc2: GCC 2.95 predates the
#   libstdc++/libsupc++ split (that happened around GCC 3.x), so linking it
#   would itself fail with "cannot find -lsupc++".
#
# Built with "setarch x86" on an x86_gcc2 hybrid, the compiler is the modern
# one, and the x86 secondary architecture's libraries and headers sit in an
# x86/ subfolder of each directory: ARCH_SUBDIR is "/x86" there and empty
# everywhere else (x86_gcc2's own lib/x86_gcc2 does not exist).
ARCH_SUBDIR := $(if $(wildcard /boot/system/develop/lib/$(shell getarch 2>/dev/null)),/$(shell getarch),)
GCC_VERSION := $(shell g++ -dumpversion)
ifeq ($(filter 2.%,$(GCC_VERSION)),)
LIBS = be tracker network bnetapi media stdc++ supc++ $(OPENSSL_LIBS) \
	/boot/system/develop/lib$(ARCH_SUBDIR)/libnetservices.a \
	/boot/system/develop/lib$(ARCH_SUBDIR)/libshared.a
# The hybrid's secondary build reads the same system headers as its gcc2 one.
ifneq ($(ARCH_SUBDIR),)
HAIKU_BURL_CTOR_DEFINE = HAIKU_BURL_HAS_BOOL_CTOR
endif
else
LIBS = be tracker network bnetapi media $(OPENSSL_LIBS) \
	/boot/system/develop/lib/libstdc++.r4.so \
	/boot/system/develop/lib/libnetservices.a \
	/boot/system/develop/lib/libshared.a
# This SDK's Url.h declares BOTH BUrl(const char*) and BUrl(const char*,
# bool = true), making a single-argument BUrl(str) call ambiguous - the
# primary x86_64/gcc13 SDK's Url.h only has the single-argument form, where
# passing a second bool argument is instead a hard error (no such
# overload). RadioPlayer.cpp/NetworkFetch.cpp use this define to pick
# whichever call this SDK actually supports.
HAIKU_BURL_CTOR_DEFINE = HAIKU_BURL_HAS_BOOL_CTOR
endif

# HttpAudioIO needs to talk TLS directly (see its header comment for why -
# short version: this Haiku build's own Network Kit can't do https at all).
# The arm64 bootstrap SDK has neither the openssl devel package nor the
# openssl runtime package at all yet (confirmed: libssl.so isn't even in
# that image), so detect both rather than assuming either is there -
# headers alone would build fine and then fail to *load* for want of
# libssl.so.3 at runtime. HttpAudioIO.cpp falls back to its (non-working,
# but always buildable) BUrlRequest path without both.
ifneq ($(and $(wildcard /boot/system/develop/headers$(ARCH_SUBDIR)/openssl/ssl.h),$(wildcard /boot/system/lib$(ARCH_SUBDIR)/libssl.so*)),)
OPENSSL_DEFINE = HAIKU_HAS_OPENSSL
OPENSSL_LIBS = ssl crypto
endif

LIBPATHS =
# BUrlRequest/BHttpRequest/BUrlProtocolListener live under the private
# "netservices" (classic, listener-callback based) headers on this Haiku
# version, not under os/net - that folder only has the low-level socket API.
# netservices2 is a newer, differently-shaped API and is NOT what this code
# uses.
# private/media/experimental has BAdapterIO/BMediaIO (HlsAdapterIO's base -
# same experimental Media Kit class Haiku's own http_streamer add-on uses).
# private/shared has RWLocker.h, which AdapterIO.h itself includes.
SYSTEM_INCLUDE_PATHS = /boot/system/develop/headers/private/netservices \
	/boot/system/develop/headers/private/media/experimental \
	/boot/system/develop/headers/private/shared
LOCAL_INCLUDE_PATHS =
OPTIMIZE := FULL
LOCALES =
DEFINES = $(HAIKU_BURL_CTOR_DEFINE) $(OPENSSL_DEFINE)
WARNINGS = ALL
SYMBOLS =
DEBUGGER =
# Force the modern (post-C++11, non-COW) libstdc++ std::string ABI: some
# vector<pair<string,...>> reallocation paths were otherwise emitting old
# std::string::_Rep-based helper calls that this Haiku gcc13 toolchain's
# libstdc++ doesn't provide, causing "undefined reference" at link time.
COMPILER_FLAGS = -std=c++11 -D_GLIBCXX_USE_CXX11_ABI=1
LINKER_FLAGS =
APP_VERSION =
DRIVER_PATH =

## Include the Makefile-Engine that ships with the Haiku SDK.
include /boot/system/develop/etc/makefile-engine
