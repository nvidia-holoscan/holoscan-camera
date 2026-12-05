# syntax=docker/dockerfile:1

# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Development container for Holoscan Camera.
#
# Extends the Holoscan SDK image with the build tools needed to configure,
# compile, and test the module from a live source mount. No source is copied
# into the image; the project tree is bind-mounted by the holoscan-cli at
# /workspace/holoscan_camera when the container is launched.
#
# Build & run via the holoscan-cli wrapper (recommended):
#   ./holoscan_camera run-container
#
# Manual build (without the CLI):
#   docker build --build-arg BASE_IMAGE=nvcr.io/nvidia/clara-holoscan/holoscan:v5.0.0-cuda13 \
#       -t holoscan-holoscan-camera .

ARG BASE_IMAGE
FROM ${BASE_IMAGE}

ARG DEBIAN_FRONTEND=noninteractive

# Module-specific build dependencies. Installed before the L4T and wrapper
# layers so BSP version or wrapper changes do not invalidate this layer.
RUN apt-get update \
    && apt-get install --no-install-recommends -y \
        cmake \
        curl \
        libegl-dev \
        libgles2 \
        libgtest-dev \
        clang-format \
        ninja-build \
        xvfb \
        ccache \
    && rm -rf /var/lib/apt/lists/*

# JetPack / L4T version that the SIPL and Argus development files are sourced from.
# R39 builds use the qualified JetPack 7.2.1 baseline. R38 V4L2 builds skip
# these downloads and use host-supplied headers for experimental SIPL builds.
ARG L4T_VERSION=39.2.1
ENV L4T_MAJ_VER="${L4T_VERSION%%.*}"
ENV L4T_MIN_PATCH_VER="${L4T_VERSION#*.}"
# L4T minor version only (e.g. "2.0" → "2") — used for L4T APT repo label.
ENV L4T_MIN_VER="${L4T_MIN_PATCH_VER%%.*}"

# The CLI forwards the host BSP version; reject unqualified R39+ inputs before
# downloading backend dependencies.
RUN if [ "${L4T_MAJ_VER}" -ge 39 ] && [ "${L4T_VERSION}" != 39.2.1 ]; then \
        echo "Only L4T 39.2.1 is supported for R39+ camera build dependencies; got ${L4T_VERSION}." >&2; \
        exit 1; \
    fi

# Install the CLI from the shared requirements file. Updating the pin or
# wrapper invalidates this layer without copying the rest of the source tree.
COPY --chmod=755 holoscan_camera /tmp/scripts/
COPY requirements-cli.txt /tmp/scripts/
# CI can select its PyPI proxy; external builds default to public PyPI.
ARG HOLOSCAN_CAMERA_PYPI_INDEX_URL=https://pypi.org/simple/
RUN PIP_INDEX_URL="${HOLOSCAN_CAMERA_PYPI_INDEX_URL}" \
    PIP_DEFAULT_TIMEOUT=60 PIP_RETRIES=10 /tmp/scripts/holoscan_camera env-info

# Python builds and tests in this container (`--language python`) need nanobind and the
# Python test tools, which the SDK development image does not provide.
COPY python/requirements-test.txt /tmp/scripts/
RUN PIP_INDEX_URL="${HOLOSCAN_CAMERA_PYPI_INDEX_URL}" PIP_BREAK_SYSTEM_PACKAGES=1 \
    PIP_DEFAULT_TIMEOUT=60 PIP_RETRIES=10 \
    python3 -m pip install --no-cache-dir -r /tmp/scripts/requirements-test.txt

# Argus capture is qualified for Jetson Orin on R39, not IGX Thor on R38.
# V4L2 builds on R38 must not depend on Argus development packages.
COPY tools/install_argus_build_deps.sh /tmp/scripts/
RUN if [ "${L4T_MAJ_VER}" -lt 39 ]; then \
        echo "Skipping Argus build dependencies for L4T ${L4T_VERSION}: V4L2 remains available."; \
    else \
        bash /tmp/scripts/install_argus_build_deps.sh "${L4T_VERSION}"; \
    fi

# SIPL API headers (JetPack R${L4T_VERSION}).
# R39 headers are downloaded from developer.nvidia.com and checked against the
# SHA-256 pinned below. On IGX R38.5, a matching SIPL
# source tree must instead be supplied from the host at run time.
# R38.5 SIPL source builds are experimental and not supported in this release.
# SIPL runtime libraries come from the host BSP, not this image.
RUN set -eu; \
    if [ "${L4T_MAJ_VER}" -lt 39 ]; then \
        echo "Skipping SIPL API download for L4T ${L4T_VERSION}: supply matching R38 source for SIPL builds."; \
        exit 0; \
    fi; \
    download_dir=$(mktemp -d); \
    trap 'rm -rf "${download_dir}"' EXIT; \
    archive="${download_dir}/sipl.tbz2"; \
    curl -fsSL --retry 3 \
        https://developer.nvidia.com/downloads/embedded/L4T/r39_Release_v2.1/release/Jetson_SIPL_API_R39.2.1_aarch64.tbz2 \
        -o "${archive}"; \
    echo "c08ea0e4e63e8b50220bafcf723d9702f5a15dc9e93dc0bd44485df6c0d7c3ce  ${archive}" \
        | sha256sum -c; \
    tar -xjf "${archive}" -C "${download_dir}" \
        usr/src/jetson_sipl_api usr/share/doc/jetson_sipl_api; \
    mkdir -p /usr/src /usr/share/doc; \
    cp -a "${download_dir}/usr/src/jetson_sipl_api" /usr/src/; \
    cp -a "${download_dir}/usr/share/doc/jetson_sipl_api" /usr/share/doc/; \
    if [ -f /usr/src/jetson_sipl_api/sipl/CMakeLists.txt ]; then \
           cd /usr/src/jetson_sipl_api/sipl \
           && mkdir build && cd build \
           && cmake .. \
           && make -j"$(nproc)" \
           && make install \
           || echo "SIPL API cmake build skipped (BSP libs not present at build time)"; \
       fi; \
    echo "SIPL API headers installed to /usr/src/jetson_sipl_api"
