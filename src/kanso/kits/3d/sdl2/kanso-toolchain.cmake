set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR x86_64)

set(KANSO_TOOL "$ENV{HOME}/kanso-br/host/bin")
set(KANSO_SYSROOT "$ENV{HOME}/kanso-br/host/x86_64-buildroot-linux-gnu/sysroot")
set(KANSO_FLAT "$ENV{HOME}/kanso-wt/main/src/kanso/libs/include/flat")
set(KANSO_INCLUDE "$ENV{HOME}/kanso-wt/main/src/kanso/libs/include")

set(CMAKE_C_COMPILER "${KANSO_TOOL}/x86_64-buildroot-linux-gnu-gcc")
set(CMAKE_CXX_COMPILER "${KANSO_TOOL}/x86_64-buildroot-linux-gnu-g++")
set(CMAKE_AR "${KANSO_TOOL}/x86_64-buildroot-linux-gnu-ar")
set(CMAKE_RANLIB "${KANSO_TOOL}/x86_64-buildroot-linux-gnu-ranlib")
set(CMAKE_STRIP "${KANSO_TOOL}/x86_64-buildroot-linux-gnu-strip")

set(CMAKE_SYSROOT "${KANSO_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH "${KANSO_SYSROOT}")

set(CMAKE_C_FLAGS_INIT "-I${KANSO_FLAT} -I${KANSO_INCLUDE}")
set(CMAKE_CXX_FLAGS_INIT "-I${KANSO_FLAT} -I${KANSO_INCLUDE} -std=c++17")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-Wl,--allow-shlib-undefined")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-Wl,--allow-shlib-undefined")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)

set(PKG_CONFIG_EXECUTABLE "$ENV{HOME}/kanso-br/host/bin/pkg-config")
