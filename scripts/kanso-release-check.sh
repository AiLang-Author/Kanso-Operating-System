#!/bin/sh
# Refuse a Kanso image that is not safe to publish.
# usage: kanso-release-check.sh IMAGE
#        kanso-release-check.sh --self-test
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
PY=/usr/bin/python3
[ -x "$PY" ] || PY=python3
exec "$PY" "$ROOT/kanso-release-check.py" "$@"
