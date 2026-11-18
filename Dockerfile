# Build environment for Book Bridge 3DS: devkitARM + 3DS portlibs + makerom + bannertool.
# UNTESTED: written without being able to run Docker. If a step fails, the error will say which.
FROM devkitpro/devkitarm

# 3DS libraries the app links against (libctru, citro2d, libcurl, mbedtls, zlib)
RUN dkp-pacman -Syu --noconfirm && \
    dkp-pacman -S --noconfirm 3ds-dev 3ds-curl 3ds-mbedtls 3ds-zlib

# Host compiler for `make -C tests test`, plus tools to build makerom/bannertool
RUN apt-get update && \
    apt-get install -y --no-install-recommends build-essential cmake git ca-certificates && \
    rm -rf /var/lib/apt/lists/*

# makerom (CIA packaging)
RUN git clone --depth 1 https://github.com/3DSGuy/Project_CTR.git /tmp/ctr && \
    cd /tmp/ctr/makerom && (make deps || true) && make -j"$(nproc)" && \
    cp bin/makerom /usr/local/bin/ && rm -rf /tmp/ctr

# bannertool (CIA banner)
RUN git clone --depth 1 --recursive https://github.com/carstene1ns/3ds-bannertool.git /tmp/bt && \
    cd /tmp/bt && cmake -B build . && cmake --build build -j"$(nproc)" && \
    cp build/bannertool /usr/local/bin/ && rm -rf /tmp/bt

# The project is NOT copied into the image: mount it at /src (see docker-compose.yml), so edits on
# the host are seen by the build and the outputs (.3dsx/.cia) land back in your folder.
VOLUME /src
WORKDIR /src
