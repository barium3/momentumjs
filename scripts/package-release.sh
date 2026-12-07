#!/bin/sh

set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname "$0")" && pwd)"
ROOT_DIR="$(CDPATH= cd -- "${SCRIPT_DIR}/.." && pwd)"
export ROOT_DIR
. "${SCRIPT_DIR}/lib/common.sh"

DIST_DIR="${MOMENTUM_DIST_DIR:-${ROOT_DIR}/dist}"
WINDOWS_ARTIFACT_DIR="${MOMENTUM_WINDOWS_ARTIFACT_DIR:-${ROOT_DIR}/dist/windows/Release}"

require_macos

ensure_dir "${DIST_DIR}"
DIST_DIR="$(CDPATH= cd -- "${DIST_DIR}" && pwd)"
ARCHIVE_PATH="${DIST_DIR}/momentumjs.zip"
# Publish only complete archives; an unsuccessful rebuild must not leave the
# previous version at the path used for GitHub uploads.
LOCK_FILE="${DIST_DIR}/.packaging.lock"
if ! shlock -p "$$" -f "${LOCK_FILE}"; then
  echo "Error: Another release is being packaged in ${DIST_DIR}" >&2
  exit 1
fi
WORK_DIR=""
trap 'if [ -n "${WORK_DIR}" ]; then rm -rf "${WORK_DIR}"; fi; rm -f "${LOCK_FILE}"' EXIT
trap 'exit 1' HUP INT TERM
WORK_DIR="$(mktemp -d "${DIST_DIR}/.packaging.XXXXXX")"
RELEASE_DIR="${WORK_DIR}/momentumjs"
if [ -f "${ARCHIVE_PATH}" ] || [ -d "${DIST_DIR}/momentumjs" ]; then
  previous="$(mktemp -d "${DIST_DIR}/previous-release.XXXXXX")"
  if [ -f "${ARCHIVE_PATH}" ]; then mv "${ARCHIVE_PATH}" "${previous}/"; fi
  if [ -d "${DIST_DIR}/momentumjs" ]; then mv "${DIST_DIR}/momentumjs" "${previous}/"; fi
  echo "Previous release saved in ${previous}" >&2
fi

PLUGIN_SOURCE_DIR="${MOMENTUM_PLUGIN_SOURCE:-${ROOT_DIR}/build-universal/Release/Momentum.plugin}"
EXTENSION_SOURCE_DIR="$(resolve_extension_source || true)"

if [ ! -f "${PLUGIN_SOURCE_DIR}/Contents/MacOS/Momentum" ]; then
  echo "Error: Could not find a prebuilt Momentum.plugin bundle."
  echo "Build the macOS Universal Release or set MOMENTUM_PLUGIN_SOURCE to the bundle."
  exit 1
fi

if [ -z "${EXTENSION_SOURCE_DIR}" ]; then
  echo "Error: Could not find a Momentum CEP extension payload."
  exit 1
fi

if [ ! -s "${WINDOWS_ARTIFACT_DIR}/Momentum.aex" ]; then
  echo "Error: Could not find the Windows release artifact." >&2
  echo "Expected: ${WINDOWS_ARTIFACT_DIR}/Momentum.aex" >&2
  exit 1
fi

ANALYSIS_HELPER="$(dirname "${PLUGIN_SOURCE_DIR}")/MomentumAnalysis"
if [ ! -x "${ANALYSIS_HELPER}" ]; then
  echo "Error: Missing macOS analysis helper: ${ANALYSIS_HELPER}" >&2
  exit 1
fi
if [ ! -s "${WINDOWS_ARTIFACT_DIR}/MomentumAnalysis.exe" ]; then
  echo "Error: Missing Windows analysis helper: ${WINDOWS_ARTIFACT_DIR}/MomentumAnalysis.exe" >&2
  exit 1
fi

if [ ! -s "${WINDOWS_ARTIFACT_DIR}/BUILD-INFO.txt" ]; then
  echo "Error: Missing Windows release metadata. Run package-windows-artifact.ps1." >&2
  exit 1
fi
copy_release_extension_tree "${EXTENSION_SOURCE_DIR}" "${RELEASE_DIR}/extension"
ensure_dir "${RELEASE_DIR}/native/macos/Momentum.plugin"
ensure_dir "${RELEASE_DIR}/native/windows"
rsync -a "${PLUGIN_SOURCE_DIR}/" "${RELEASE_DIR}/native/macos/Momentum.plugin/"
cp "${WINDOWS_ARTIFACT_DIR}/Momentum.aex" "${RELEASE_DIR}/native/windows/Momentum.aex"
cp -p "${ANALYSIS_HELPER}" "${RELEASE_DIR}/native/macos/MomentumAnalysis"
cp "${WINDOWS_ARTIFACT_DIR}/MomentumAnalysis.exe" "${RELEASE_DIR}/native/windows/MomentumAnalysis.exe"
for runtime_dll in "${WINDOWS_ARTIFACT_DIR}"/*.dll; do
  if [ -f "${runtime_dll}" ]; then
    cp "${runtime_dll}" "${RELEASE_DIR}/native/windows/"
  fi
done
cp "${WINDOWS_ARTIFACT_DIR}/BUILD-INFO.txt" "${RELEASE_DIR}/native/windows/BUILD-INFO.txt"

build_info="${RELEASE_DIR}/native/windows/BUILD-INFO.txt"
bundle_version="$(xmllint --xpath 'string(/ExtensionManifest/@ExtensionBundleVersion)' "${RELEASE_DIR}/extension/CSXS/manifest.xml")"
if [ -z "${bundle_version}" ]; then
  echo "Error: Missing CEP release version." >&2
  exit 1
fi
tr -d '\r' < "${build_info}" > "${WORK_DIR}/windows-build-info"
check_windows_metadata() {
  if ! grep -Fqx -- "$1" "${WORK_DIR}/windows-build-info"; then
    echo "Error: Windows staging metadata does not match: $1" >&2
    exit 1
  fi
}
check_windows_metadata "Configuration: Release"
check_windows_metadata "Bundle version: ${bundle_version}"
for name in Momentum.aex MomentumAnalysis.exe; do
  checksum="$(shasum -a 256 < "${RELEASE_DIR}/native/windows/${name}")"
  check_windows_metadata "${name} SHA-256: ${checksum%% *}"
done

for binary in "${RELEASE_DIR}/native/macos/Momentum.plugin/Contents/MacOS/Momentum" "${RELEASE_DIR}/native/macos/MomentumAnalysis"; do
  if ! lipo "${binary}" -verify_arch x86_64 arm64; then
    echo "Error: Expected a Universal macOS release binary: ${binary}" >&2
    exit 1
  fi
done

copy_release_docs "${RELEASE_DIR}"
copy_release_support_scripts "${RELEASE_DIR}"
create_zip_archive "${RELEASE_DIR}" "${WORK_DIR}/momentumjs.zip"
mv "${RELEASE_DIR}" "${DIST_DIR}/momentumjs"
mv "${WORK_DIR}/momentumjs.zip" "${ARCHIVE_PATH}"

echo "Release directory created at: ${DIST_DIR}/momentumjs"
echo "Cross-platform unsigned manual-install archive created at: ${ARCHIVE_PATH}"
