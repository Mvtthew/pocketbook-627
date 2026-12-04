#!/usr/bin/env bash
# Build pbmonitor.
#   ./build.sh device   ARM build in Docker -> dist/pbmonitor.app
#   ./build.sh spike    ARM build in Docker -> dist/pbspike.app
#   ./build.sh host     native build + ctest (needs cmake + libcurl on the host)
#   ./build.sh clean    remove build dirs and dist/
# Env:
#   PB_SDK      SDK branch/platform, default 6.5/SDK-B288 (e.g. 5.19/SDK-A13)
#   PB_SDK_REF  SDK commit to check out (default: pinned commit of branch 6.5)
set -euo pipefail
cd "$(dirname "$0")"

PB_SDK="${PB_SDK:-6.5/SDK-B288}"
# git ls-remote https://github.com/pocketbook/SDK_6.3.0 refs/heads/6.5
PB_SDK_REF="${PB_SDK_REF:-dd8de463733a2bc0d53d1214b64734586fac427e}"
SDK_BRANCH="${PB_SDK%%/*}"
SDK_PLATFORM="${PB_SDK#*/}"
IMAGE="pbmonitor-sdk:${SDK_BRANCH}-${SDK_PLATFORM}"
# one build dir per SDK, so the CMake cache never keeps another toolchain
BUILD_DIR="build-arm-${SDK_BRANCH}-${SDK_PLATFORM}"

die() { echo "build.sh: $*" >&2; exit 1; }

ensure_image() {
  command -v docker >/dev/null || die "docker is not installed"
  docker info >/dev/null 2>&1 || die "docker daemon is not running"
  if ! docker image inspect "$IMAGE" >/dev/null 2>&1; then
    echo ">> building $IMAGE (SDK $PB_SDK @ $PB_SDK_REF, large download)"
    docker build --platform linux/amd64 \
      --build-arg SDK_BRANCH="$SDK_BRANCH" \
      --build-arg SDK_PLATFORM="$SDK_PLATFORM" \
      --build-arg PB_SDK_REF="$PB_SDK_REF" \
      -t "$IMAGE" .
  fi
}

# $1 = cmake target, also the file name in dist/
build_arm() {
  local target="$1"
  ensure_image
  docker run --rm --platform linux/amd64 \
    --user "$(id -u):$(id -g)" \
    -v "$PWD":/project -w /project "$IMAGE" \
    sh -c "cmake -DCMAKE_TOOLCHAIN_FILE=\$PB_TOOLCHAIN -DCMAKE_BUILD_TYPE=Release \
             -S . -B $BUILD_DIR \
           && cmake --build $BUILD_DIR --target $target -- -j\$(nproc)"
  mkdir -p dist
  cp "$BUILD_DIR/$target" "dist/$target"
  echo ">> dist/$target"
  docker run --rm --platform linux/amd64 -v "$PWD":/project -w /project "$IMAGE" \
    sh -c "file dist/$target; readelf -d dist/$target | grep NEEDED"
}

case "${1:-device}" in
  device) build_arm pbmonitor.app ;;
  spike)  build_arm pbspike.app ;;
  host)
    command -v cmake >/dev/null || die "cmake not found (macOS: brew install cmake)"
    cmake -DPBM_HOST=ON -S . -B build-host
    cmake --build build-host -j
    (cd build-host && ctest --output-on-failure --no-tests=ignore)
    ;;
  clean)  rm -rf build-arm build-arm-* build-host dist ;;
  *) die "usage: $0 [device|host|spike|clean]" ;;
esac
