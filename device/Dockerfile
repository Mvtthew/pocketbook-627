# PocketBook SDK build image for pbmonitor.
# The SDK toolchain is x86_64-only, so this image is always linux/amd64
# (runs under emulation on Apple Silicon). The SDK clang needs libtinfo.so.5.
FROM --platform=linux/amd64 debian:bookworm-slim

ARG SDK_BRANCH=6.5
ARG SDK_PLATFORM=SDK-B288
# Commit of branch 6.5 in https://github.com/pocketbook/SDK_6.3.0 (pins the SDK
# to the 6.5 firmware line). build.sh passes the same default.
ARG PB_SDK_REF=dd8de463733a2bc0d53d1214b64734586fac427e
ARG PB_SDK_REPO=https://github.com/pocketbook/SDK_6.3.0

RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      git ca-certificates cmake make file binutils \
      libtinfo5 \
 && rm -rf /var/lib/apt/lists/*

# The toolchain hard-codes /tmp/sdk-<branch>/<platform>/, so clone exactly there.
# Shallow fetch of the pinned commit only (the full history is very large).
# GitHub sometimes answers anonymous fetches with 401, hence the retries.
RUN mkdir -p /tmp/sdk-${SDK_BRANCH} \
 && cd /tmp/sdk-${SDK_BRANCH} \
 && git init -q \
 && git remote add origin ${PB_SDK_REPO} \
 && for i in 1 2 3 4 5; do \
      GIT_TERMINAL_PROMPT=0 git fetch -q --depth 1 origin ${PB_SDK_REF} && break; \
      echo "git fetch failed (try $i), retrying"; sleep $((i * 10)); \
    done \
 && git checkout -q FETCH_HEAD \
 && rm -rf .git \
 && test -f ${SDK_PLATFORM}/share/cmake/arm_conf.cmake

# If the toolchain file points somewhere else, let the SDK rewrite its paths.
RUN cd /tmp/sdk-${SDK_BRANCH}/${SDK_PLATFORM} \
 && if ! grep -q "/tmp/sdk-${SDK_BRANCH}/${SDK_PLATFORM}" share/cmake/arm_conf.cmake; then \
        echo "arm_conf.cmake has foreign paths, running update_path.sh"; \
        ./bin/update_path.sh; \
    fi \
 && chmod -R a+rX /tmp/sdk-${SDK_BRANCH}

ENV PB_SDK_ROOT=/tmp/sdk-${SDK_BRANCH}/${SDK_PLATFORM}
ENV PB_TOOLCHAIN=/tmp/sdk-${SDK_BRANCH}/${SDK_PLATFORM}/share/cmake/arm_conf.cmake

WORKDIR /project
