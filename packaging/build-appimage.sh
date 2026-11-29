#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
tool="${APPIMAGETOOL:-appimagetool}"
version="$(node -p "require('$root/ui/package.json').version")"
stage="$(mktemp -d)"
trap 'rm -rf "$stage"' EXIT
"$root/build.sh" --test
app="$stage/DeltaORL.AppDir"
mkdir -p "$app/usr/bin/resources/app" "$app/usr/bin/resources/engine" "$app/usr/bin/resources/mql5" "$root/release"
cp -a "$root/ui/node_modules/electron/dist/." "$app/usr/bin/"
cp -a "$root/ui/electron" "$root/ui/dist" "$app/usr/bin/resources/app/"
cp "$root/ui/package.json" "$app/usr/bin/resources/app/package.json"
install -m 755 "$root/build/delta_engine" "$app/usr/bin/resources/engine/delta_engine"
cp "$root/mql5/DeltaBridge.mq5" "$root/mql5/DeltaBridgeCore.mqh" "$app/usr/bin/resources/mql5/"
# Include compiled bridge only if it was compiled after its sources.
if [[ "$root/mql5/DeltaBridge.ex5" -nt "$root/mql5/DeltaBridge.mq5" && "$root/mql5/DeltaBridge.ex5" -nt "$root/mql5/DeltaBridgeCore.mqh" ]]; then cp -p "$root/mql5/DeltaBridge.ex5" "$app/usr/bin/resources/mql5/"; else echo 'Compiled DeltaBridge.ex5 is stale; source is bundled for compilation in MetaEditor.' >&2; fi
cp "$root/packaging/deltaorl.desktop" "$app/"
cp "$root/packaging/deltaorl.png" "$app/"
ln -s deltaorl.png "$app/.DirIcon"
cat > "$app/AppRun" <<'RUN'
#!/usr/bin/env bash
set -euo pipefail
here="$(dirname "$(readlink -f "$0")")"
unset ELECTRON_RUN_AS_NODE
export DELTAORL_PACKAGED=1
exec "$here/usr/bin/electron" --ozone-platform-hint=auto "$@"
RUN
chmod +x "$app/AppRun"
runtime_args=()
if [[ -n "${APPIMAGE_RUNTIME:-}" ]]; then runtime_args+=(--runtime-file "$APPIMAGE_RUNTIME"); fi
ARCH=x86_64 "$tool" "${runtime_args[@]}" "$app" "$root/release/DeltaORL-${version}-x86_64.AppImage"
