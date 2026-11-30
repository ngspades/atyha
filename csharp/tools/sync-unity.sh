#!/bin/sh
# Copies the core sources (Atyha/) into the Unity package's Runtime/Core and
# writes a .meta file for every file and folder of the package that lacks one
# (a package installed by git URL is immutable: Unity ignores assets without
# .meta files there). GUIDs are derived from the path, so they are stable.
# Run it after changing anything under Atyha/.
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
pkg="$here/unity/com.ngspades.atyha"
rm -rf "$pkg/Runtime/Core"
mkdir -p "$pkg/Runtime/Core"
(cd "$here/Atyha" && find . -name '*.cs' -not -path './obj/*' -not -path './bin/*' | while read -r f; do
  mkdir -p "$pkg/Runtime/Core/$(dirname "$f")"
  cp "$f" "$pkg/Runtime/Core/$f"
done)

guid() { printf '%s' "com.ngspades.atyha/$1" | md5 -q 2>/dev/null || printf '%s' "com.ngspades.atyha/$1" | md5sum | cut -c1-32; }

cd "$pkg"
find . -mindepth 1 -not -name '*.meta' -not -path './Samples~*' | sed 's|^\./||' | while read -r p; do
  meta="$p.meta"
  [ -f "$meta" ] && continue
  g=$(guid "$p")
  if [ -d "$p" ]; then
    printf 'fileFormatVersion: 2\nguid: %s\nfolderAsset: yes\nDefaultImporter:\n  externalObjects: {}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n' "$g" > "$meta"
    continue
  fi
  case "$p" in
    *.cs) printf 'fileFormatVersion: 2\nguid: %s\nMonoImporter:\n  externalObjects: {}\n  serializedVersion: 2\n  defaultReferences: []\n  executionOrder: 0\n  icon: {instanceID: 0}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n' "$g" > "$meta" ;;
    *.asmdef) printf 'fileFormatVersion: 2\nguid: %s\nAssemblyDefinitionImporter:\n  externalObjects: {}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n' "$g" > "$meta" ;;
    *.jslib) printf 'fileFormatVersion: 2\nguid: %s\nPluginImporter:\n  externalObjects: {}\n  serializedVersion: 2\n  iconMap: {}\n  executionOrder: {}\n  defineConstraints: []\n  isPreloaded: 0\n  isOverridable: 0\n  isExplicitlyReferenced: 0\n  validateReferences: 1\n  platformData:\n  - first:\n      Any: \n    second:\n      enabled: 0\n      settings: {}\n  - first:\n      Editor: Editor\n    second:\n      enabled: 0\n      settings:\n        DefaultValueInitialized: true\n  - first:\n      WebGL: WebGL\n    second:\n      enabled: 1\n      settings: {}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n' "$g" > "$meta" ;;
    package.json) printf 'fileFormatVersion: 2\nguid: %s\nPackageManifestImporter:\n  externalObjects: {}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n' "$g" > "$meta" ;;
    *) printf 'fileFormatVersion: 2\nguid: %s\nTextScriptImporter:\n  externalObjects: {}\n  userData: \n  assetBundleName: \n  assetBundleVariant: \n' "$g" > "$meta" ;;
  esac
done
# drop .meta files whose asset is gone
find . -name '*.meta' -not -path './Samples~*' | while read -r m; do [ -e "${m%.meta}" ] || rm "$m"; done
echo "synced $(find Runtime/Core -name '*.cs' | wc -l | tr -d ' ') core files into $pkg/Runtime/Core"
