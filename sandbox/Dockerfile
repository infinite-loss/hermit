# hermit sandbox image: the environment model-run commands execute in.
# Build with `hermit sandbox build` (or `docker build -t hermit-sandbox:latest - < sandbox/Dockerfile`).
#
# C++ libraries are installed with vcpkg in classic mode. CMake projects find them with
#   cmake -DCMAKE_TOOLCHAIN_FILE=$CMAKE_TOOLCHAIN_FILE ...   (the variable is set below)
# Python packages live in a venv that is first on PATH.
FROM debian:trixie

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential gcc g++ make cmake ninja-build pkg-config git curl ca-certificates \
      zip unzip tar perl autoconf automake libtool linux-libc-dev \
      valgrind gdb python3 python3-venv python3-dev procps less file \
    && rm -rf /var/lib/apt/lists/*

# C++ dependencies via vcpkg (classic mode, x64-linux triplet).
ENV VCPKG_ROOT=/opt/vcpkg \
    VCPKG_DISABLE_METRICS=1
RUN git clone --depth 1 https://github.com/microsoft/vcpkg.git "$VCPKG_ROOT" \
    && "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics \
    && "$VCPKG_ROOT/vcpkg" install \
         eigen3 spdlog cxxopts libuv curl openssl cpp-httplib yaml-cpp nlohmann-json \
    && rm -rf "$VCPKG_ROOT/buildtrees" "$VCPKG_ROOT/downloads" "$VCPKG_ROOT/packages" /root/.cache/vcpkg \
    && chmod -R a+rX "$VCPKG_ROOT"
ENV CMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
    PATH=/opt/vcpkg:$PATH

# Python dependencies in a system-wide venv.
RUN python3 -m venv /opt/venv \
    && /opt/venv/bin/pip install --no-cache-dir numpy scipy pillow \
    && chmod -R a+rX /opt/venv
ENV PATH=/opt/venv/bin:$PATH \
    VIRTUAL_ENV=/opt/venv

# hermit runs the container as your uid, which has no passwd entry here:
# give it a writable home.
RUN mkdir -p /home/sandbox && chmod 1777 /home/sandbox
ENV HOME=/home/sandbox

LABEL org.hermit.sandbox="1"
CMD ["sleep", "infinity"]
