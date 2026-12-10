# ARMv7 cross toolchain for the RC400L (mdm9607, Cortex-A7, kernel 3.18, glibc).
#
# Why a container and not a host toolchain: macOS has no supported
# arm-linux-gnueabihf g++, and the one that ships with DagShell under gcc_mac/ is
# missing lib/gcc/<triple>/<ver>/include, so it cannot compile either C or C++
# (stddef.h not found). Debian's cross g++ is complete, reproducible and links
# against a sysroot old enough for this device; -static removes glibc skew
# entirely, which is what makes one binary run on every RC400L image.
#
#   docker build -t orbic-eyespy-cross tools/arm-cross
#   make arm          # uses it
FROM debian:bookworm-slim

RUN apt-get update \
 && apt-get install -y --no-install-recommends g++-arm-linux-gnueabihf \
      file ca-certificates \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src

# Sanity: a toolchain that cannot link a static binary is not a toolchain.
RUN printf '#include <cstdio>\nint main(){std::puts("ok");}\n' > /tmp/t.cpp \
 && arm-linux-gnueabihf-g++ -std=c++17 -Os -static -o /tmp/t /tmp/t.cpp \
 && file /tmp/t | grep -q 'ELF 32-bit' \
 && rm -f /tmp/t /tmp/t.cpp
