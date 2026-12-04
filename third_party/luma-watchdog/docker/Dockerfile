# Build image for the Luma3DS watchdog patches. Used by third_party/luma-watchdog/build.sh.
#
# Same devkitARM base image as tools/port3ds/docker/Dockerfile (pinned by digest).
# Added: makerom (built from the pinned Project_CTR source like tools/port3ds/docker/Dockerfile, for the
# Luma sysmodule CXIs) and firmtool (the FIRM builder Luma3DS needs; pinned commit, SHA-256 checked) and its
# only dependency, pycryptodome (Debian package). Nothing is installed on the host.

ARG DEVKITARM_IMAGE=devkitpro/devkitarm@sha256:116afba8df8453961de2936ffab20dd441edf4d682856c1ec8b0e53d7ed0bbf5

# makerom is built from source: the release binaries need a newer glibc than this Debian bookworm image.
FROM ${DEVKITARM_IMAGE} AS makerom
ARG PROJECT_CTR_URL=https://github.com/3DSGuy/Project_CTR/archive/refs/tags/makerom-v0.19.0.tar.gz
ARG PROJECT_CTR_SHA256=446bd23919b7e9fa10540a784202d388a0b93ef4d7165f3990481edd2aa2f946
RUN set -eu; \
    mkdir -p /src /out; cd /src; \
    curl -fsSL -o pctr.tar.gz "$PROJECT_CTR_URL"; \
    echo "$PROJECT_CTR_SHA256  pctr.tar.gz" | sha256sum -c -; \
    tar xzf pctr.tar.gz --strip-components=1; \
    make -C makerom deps -j"$(nproc)"; make -C makerom -j"$(nproc)"; \
    cp makerom/bin/makerom /out/

FROM ${DEVKITARM_IMAGE}
COPY --from=makerom /out/makerom /usr/local/bin/makerom

ARG FIRMTOOL_COMMIT=fdc7085c2394d87ce5dbdfecdf51423e1e7b00a1
ARG FIRMTOOL_SHA256=f064b40cb61487a2939c1b71fd7cd68a72347191baf6880eda1a6dd35b47be0b

RUN set -eu; \
    apt-get update -qq; \
    DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends python3-pycryptodome; \
    rm -rf /var/lib/apt/lists/*; \
    # Debian ships the package as 'Cryptodome'; firmtool 1.4 imports 'Crypto' in its AES line
    ln -s /usr/lib/python3/dist-packages/Cryptodome /usr/local/lib/python3.11/dist-packages/Crypto; \
    mkdir -p /opt/firmtool-src; cd /opt/firmtool-src; \
    curl -fsSL -o firmtool.tar.gz "https://codeload.github.com/TuxSH/firmtool/tar.gz/${FIRMTOOL_COMMIT}"; \
    echo "${FIRMTOOL_SHA256}  firmtool.tar.gz" | sha256sum -c -; \
    tar xzf firmtool.tar.gz --strip-components=1; rm firmtool.tar.gz; \
    printf '#!/bin/sh\nPYTHONPATH=/opt/firmtool-src exec python3 -m firmtool "$@"\n' > /usr/local/bin/firmtool; \
    chmod 755 /usr/local/bin/firmtool; \
    firmtool -v
