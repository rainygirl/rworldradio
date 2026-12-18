# <img src="icon.png" width="32" height="32" alt=""> R World Radio for RenkuOS (HaikuOS)

[English](README.md) · 한국어

![RenkuOS에서 실행한 R World Radio](screenshot.png)

RenkuOS (HaikuOS) 네이티브 인터넷 라디오 플레이어입니다. x86_gcc2, x86_64,
arm64를 지원합니다.

## pkgman으로 설치

저장소를 한 번 추가한 뒤 설치합니다.

```sh
pkgman add-repo https://pkgman.rainygirl.com/$(getarch -p)
pkgman install rworldradio
```

32비트 x86_gcc2 이미지에서는 앱이 x86 보조 툴체인으로 빌드되므로 패키지 이름이
`rworldradio_x86`입니다.

```sh
pkgman install rworldradio_x86
```

Deskbar의 **Applications** 메뉴에 **RWorldRadio**로 나타납니다.

`pkgman add-repo`가 `Operation not supported`로 실패하면 그 이미지의 네트워크
킷에 TLS가 없는 것입니다. `https://` 대신 `http://`를 쓰세요.

## 소스에서 빌드

Haiku에서, 표준 설치에 `/boot/system/develop/` 아래로 들어 있는 SDK로:

```sh
make                 # -> objects.<arch>-<compiler>-release/rworldradio
./install.sh         # 빌드 후 Deskbar의 Applications 메뉴에 연결
```

`install.sh`는 방송국 목록을 `../shared/data`에서 링크하므로 이 체크아웃을
그 자리에 두세요. 처음 설치할 때는 메뉴 항목이 보이기 전에 재부팅이 필요할 수
있습니다.

arm64 네이티브 빌드에는 makefile-engine이 없으므로 `./build-arm64.sh`를 씁니다.

### pkgman 패키지 크로스 빌드

arm64, x86_64, x86_gcc2 패키지는 Docker가 있는 작업용 컴퓨터에서, RenkuOS 빌드 트리(gcc
13)가 들어 있는 컨테이너로 빌드합니다. 필요한 컨테이너와 경로는 각 스크립트
맨 위에 적혀 있습니다.

```sh
tools/cross-build.sh arm64     # -> dist/arm64/rworldradio (리소스 포함)
tools/cross-build.sh x86_64    # -> dist/x86_64/rworldradio
tools/make-hpkg.sh arm64       # -> dist/rworldradio-<version>-arm64.hpkg
tools/make-hpkg.sh x86_64      # -> dist/rworldradio-<version>-x86_64.hpkg
tools/cross-build.sh x86       # -> dist/x86/rworldradio (x86_gcc2 하이브리드)
tools/make-hpkg.sh x86         # -> dist/rworldradio_x86-<version>-x86_gcc2.hpkg
```

버전은 `packaging/VERSION`(또는 두 번째 인자)에서, 패키지 설명은
`packaging/PackageInfo.in`에서 가져옵니다. `src/app.rdef`의 `app_version`도 같이
맞춰 주세요. 방송국 목록은 `../shared/data`에서 가져옵니다. `cross-build.sh`는
C++ 언와인더를 자체적으로 품은 프로그램(libgcc가 고쳐지지 않은 크로스 gcc로
빌드한 것으로, C++ 예외가 잡히지 않습니다)을 거부하고, 빌드 날짜를 마지막
커밋 시각으로 고정하므로 깨끗한 체크아웃에서 다시 빌드하면 같은 바이트가
나옵니다.

## 방송국 목록 최신 상태로 유지하기

```sh
python3 ../shared/tools/update_stations_db.py
```

인터넷이 되는 머신에서 실행하세요. 앱 자체는 이 작업을 하지 않습니다.

## 라이선스

MIT. [LICENSE](LICENSE)를 참고하세요. arm64 빌드에는 minimp3와 FDK-AAC가 들어
있습니다. [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)를 참고하세요.

## AI 사용 고지

이 프로그램 개발에는 Claude가 활용되었습니다.
