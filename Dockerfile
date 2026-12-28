# Build environment for Book Bridge 3DS: devkitARM + 3DS portlibs + makerom + bannertool.
FROM devkitpro/devkitarm

# 3DS libraries the app links against, plus tex3ds (mkbcfnt builds the heading font)
RUN dkp-pacman -Syu --noconfirm && \
    dkp-pacman -S --noconfirm 3ds-dev 3ds-curl 3ds-mbedtls 3ds-zlib tex3ds

# Host compiler for `make -C tests test`, plus tools to build makerom/bannertool
RUN apt-get update && \
    apt-get install -y --no-install-recommends build-essential cmake git ca-certificates zlib1g-dev && \
    rm -rf /var/lib/apt/lists/*

# makerom (CIA packaging); sed works around github.com/3DSGuy/Project_CTR/pull/173 (minor version dropped)
RUN git clone --depth 1 https://github.com/3DSGuy/Project_CTR.git /tmp/ctr && \
    cd /tmp/ctr/makerom && \
    sed -i -E 's/\bVER_(MAJOR|MINOR|PATCH)\b/APP_VER_\1/' src/version.h && \
    sed -i 's/ VER_MAJOR, VER_MINOR, VER_PATCH/ APP_VER_MAJOR, APP_VER_MINOR, APP_VER_PATCH/' src/user_settings.c && \
    (make deps || true) && make -j"$(nproc)" && \
    cp bin/makerom /usr/local/bin/ && rm -rf /tmp/ctr

# bannertool (CIA banner)
RUN git clone --depth 1 --recursive https://github.com/carstene1ns/3ds-bannertool.git /tmp/bt && \
    cd /tmp/bt && cmake -B build . && cmake --build build -j"$(nproc)" && \
    cp build/bannertool /usr/local/bin/ && rm -rf /tmp/bt

# The project is NOT copied into the image: mount it at /src (see docker-compose.yml), so edits on
# the host are seen by the build and the outputs (.3dsx/.cia) land back in your folder.
VOLUME /src
WORKDIR /src
