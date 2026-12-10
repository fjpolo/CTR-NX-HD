#!/bin/bash
# CTR-NX: configura y compila el NRO dentro de bt4-nx-build:r1 (devkitA64, libnx, deko3d, uam).
#   docker run --rm --name ctr-nx -v G:/Port-CTR-NX/work:/work bt4-nx-build:r1 bash /work/nx-build.sh
# Variables: JOBS (8), BUILD (/work/build-nx), RECONFIGURE=1 fuerza cmake, CMAKE_EXTRA (opciones -D extra).
# Resultado: /work/build-nx/ctr-nx.nro y ctr-nx.sym
set -eo pipefail
export DEVKITPRO=/opt/devkitpro
B=${BUILD:-/work/build-nx}
if [ ! -f "$B/build.ninja" ] || [ -n "$RECONFIGURE" ]; then
  cmake -S /work/ctr-native/platform/switch -B "$B" -G Ninja -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/Switch.cmake \
    -DCMAKE_BUILD_TYPE=Release $CMAKE_EXTRA
fi
cmake --build "$B" -j "${JOBS:-8}" -- ${NINJA_ARGS}
ls -la "$B"/ctr-nx.nro "$B"/ctr-nx.sym 2>/dev/null || true
