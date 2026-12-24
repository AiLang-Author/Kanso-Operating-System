#!/bin/sh
# Build a marker shared object and a PIE, then run the seal test and the
# preload test. The binaries already carry the test prefix.
set -eu

SEAL=${1:?seal test}
PRE=${2:?preload test}
SO=${3:?test preload}

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

cat > "$TMP/marker.c" << 'EOF'
int kanso_fence_marker(void) { return 7; }
EOF
cat > "$TMP/pie.c" << 'EOF'
int main(void) { return 0; }
EOF

cat > "$TMP/real.c" << 'EOF'
#define _GNU_SOURCE
#include <fcntl.h>
static int g_skip;
static int g_broker = -2;
__attribute__((visibility("default"))) void
kanso_test_skip(int skip) { g_skip = skip; }
__attribute__((visibility("default"))) int
kanso_test_broker(void) { return g_broker; }
__attribute__((visibility("default"))) void
_ZN7mozilla21SetMediaPluginSandboxEPKc(const char* path)
{
	if (g_skip) {
		g_broker = -3;
		return;
	}
	g_broker = open(path, O_CLOEXEC);
}
EOF
cat > "$TMP/caller.c" << 'EOF'
extern void _ZN7mozilla21SetMediaPluginSandboxEPKc(const char* path);
__attribute__((visibility("default"))) void
kanso_call_setmedia(const char* path)
{
	_ZN7mozilla21SetMediaPluginSandboxEPKc(path);
}
EOF

gcc -shared -fPIC -o "$TMP/marker.so" "$TMP/marker.c"
gcc -pie -fPIE -o "$TMP/pie" "$TMP/pie.c"
gcc -shared -fPIC -o "$TMP/real.so" "$TMP/real.c"
gcc -shared -fPIC -o "$TMP/caller.so" "$TMP/caller.c"

"$SEAL" "$TMP/marker.so" "$TMP/pie"
# Fence first: this is the parent process, where jaild's LD_PRELOAD is
# the only one and SetMediaPluginSandbox resolves to the fence.
LD_PRELOAD="$SO" "$PRE" "$TMP/marker.so" "$TMP/real.so" "$TMP/caller.so"
# Sandbox library first: Firefox prepends libmozsandbox.so for the GMP
# child. SetMediaPluginSandbox is then the real one. open still has to
# hand over the memfd.
LD_PRELOAD="$TMP/real.so:$SO" "$PRE" "$TMP/marker.so" "$TMP/real.so" "$TMP/caller.so"
