# podman build -t steamgrator-switch .
FROM docker.io/devkitpro/devkita64:20260219
RUN dkp-pacman -Sy --noconfirm devkitA64
RUN apt-get update && apt-get install -y --no-install-recommends curl ca-certificates cmake git ninja-build \
      g++-mingw-w64-x86-64 && rm -rf /var/lib/apt/lists/*
COPY tools/install-ounce.sh /tmp/install.sh
RUN sh /tmp/install.sh && rm /tmp/install.sh
