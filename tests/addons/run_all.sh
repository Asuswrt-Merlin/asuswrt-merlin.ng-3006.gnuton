#!/bin/sh
# Run all host-side Add-ons tests.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"

echo "== Python tests =="
python3 -m unittest discover -s tests/addons -v

echo "== Shell syntax =="
for f in \
	release/src/router/rom/apps_scripts/app_base_link.sh \
	release/src/router/rom/apps_scripts/app_init_run.sh \
	release/src/router/rom/apps_scripts/asusrouter
do
	[ -f "$f" ] && sh -n "$f"
done

if [ -f release/src/router/addon-manager/Makefile ]; then
	echo "== C host tests =="
	if command -v make >/dev/null 2>&1 && command -v cc >/dev/null 2>&1; then
		make -C release/src/router/addon-manager host-test
	else
		echo "SKIP: host compiler/make not installed; use the addons-test container"
	fi
fi

echo "== diff check =="
git diff --check
