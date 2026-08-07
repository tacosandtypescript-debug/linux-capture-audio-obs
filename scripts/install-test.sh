#!/usr/bin/env bash
#
# install-test.sh — compile linux-capture-audio-obs and install it into the
# user OBS plugins directory (handles the snap variant), so it can be
# tested without root privileges.
#
# Usage:
#   ./scripts/install-test.sh            # configure + build + install
#   ./scripts/install-test.sh --clean    # wipe the build dir first
#
# After installing, restart OBS Studio and add the source
# "App Audio Capture (PipeWire)".
#
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail

# ---------------------------------------------------------------- helpers
info()  { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
ok()    { printf '\033[1;32m  ✓\033[0m %s\n' "$*"; }
warn()  { printf '\033[1;33m  !\033[0m %s\n' "$*"; }
die()   { printf '\033[1;31merror:\033[0m %s\n' "$*" >&2; exit 1; }

# ---------------------------------------------------------------- project
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
PLUGIN_NAME="linux-capture-audio-obs"
cd "${PROJECT_DIR}"

# ---------------------------------------------------------------- args
CLEAN=0
for arg in "$@"; do
	case "$arg" in
	--clean) CLEAN=1 ;;
	-h | --help)
		sed -n '2,12p' "$0"
		exit 0
		;;
	*)
		die "unknown argument: $arg (use --clean or --help)"
		;;
	esac
done

# ---------------------------------------------------------------- checks
command -v cmake >/dev/null 2>&1 || die "cmake not found. Install it: sudo apt install cmake build-essential"
command -v gcc >/dev/null 2>&1 || die "gcc not found. Install it: sudo apt install build-essential"
command -v pkg-config >/dev/null 2>&1 || die "pkg-config not found. Install it: sudo apt install pkg-config"

GENERATOR=()
if command -v ninja >/dev/null 2>&1; then
	GENERATOR=(-G Ninja)
	info "using Ninja generator"
else
	warn "ninja not found; falling back to Unix Makefiles (install ninja-build for faster builds)"
fi

# ---------------------------------------------------------------- build
if [ "$CLEAN" -eq 1 ]; then
	info "removing build directory"
	rm -rf build
fi

# Detect the OBS install BEFORE configuring, so the build links against the
# matching libobs (flatpak OBS ships its own headers + libobs.so.30; linking
# against the distro libobs.so.0 would fail to dlopen inside the sandbox).
OBS_PLUGIN_DIR=""
FLATPAK_PREFIX=""
# Detect flatpak OBS: the config dir appears only after the app has been
# run once, so also check the install itself via `flatpak info`.
if [ -d "${HOME}/.var/app/com.obsproject.Studio/config/obs-studio" ] ||
	(command -v flatpak >/dev/null 2>&1 && flatpak info com.obsproject.Studio >/dev/null 2>&1); then
	OBS_PLUGIN_DIR="${HOME}/.var/app/com.obsproject.Studio/config/obs-studio/plugins"
	info "detected flatpak OBS install"
	# Flatpak OBS ships its own SDK (headers + libobs.so.30) inside the
	# deploy dir. Find it: it lives several levels deep under
	# /var/lib/flatpak/app/com.obsproject.Studio/x86_64/stable/<commit>/.
	# Only search dirs that exist (find returns non-zero for missing ones,
	# which would trip `set -o pipefail`), and tolerate find errors on
	# unreadable subtrees.
	FLATPAK_DEPLOY=""
	for fp_dir in /var/lib/flatpak "${HOME}/.local/share/flatpak"; do
		[ -d "${fp_dir}" ] || continue
		FLATPAK_DEPLOY=$(find "${fp_dir}" \
			-path '*com.obsproject.Studio*/files/lib/cmake/libobs' \
			-type d 2>/dev/null | head -n 1 || true)
		[ -n "${FLATPAK_DEPLOY}" ] && break
	done
	if [ -n "${FLATPAK_DEPLOY}" ]; then
		# files/lib/cmake/libobs -> files (3 levels up)
		FLATPAK_PREFIX="$(dirname "$(dirname "$(dirname "${FLATPAK_DEPLOY}")")")"
		info "using flatpak OBS SDK at ${FLATPAK_PREFIX}"
	else
		warn "flatpak OBS found but no bundled SDK headers; the .so may fail to load inside the sandbox"
	fi
fi

info "configuring CMake"
CMAKE_ARGS=(-DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_SKIP_RPATH=ON)
if [ -n "${FLATPAK_PREFIX}" ]; then
	CMAKE_ARGS+=(-DCMAKE_PREFIX_PATH="${FLATPAK_PREFIX}")
fi
cmake -B build "${GENERATOR[@]}" "${CMAKE_ARGS[@]}"

info "building"
cmake --build build

SO_FILE="${PROJECT_DIR}/build/${PLUGIN_NAME}.so"
[ -f "${SO_FILE}" ] || die "expected build artifact not found: ${SO_FILE}"
ok "built ${SO_FILE}"

# ---------------------------------------------------------------- install
# Resolve the OBS user plugins dir (flatpak / snap variants vs. regular
# install). The flatpak detection above already set OBS_PLUGIN_DIR if
# needed; only fill it in when not detected yet.
if [ -z "${OBS_PLUGIN_DIR}" ]; then
	if [ -d "${HOME}/snap/obs-studio/current/.config/obs-studio" ]; then
		OBS_PLUGIN_DIR="${HOME}/snap/obs-studio/current/.config/obs-studio/plugins"
		info "detected snap OBS install"
	elif [ -n "${XDG_CONFIG_HOME:-}" ] && [ -d "${XDG_CONFIG_HOME}/obs-studio" ]; then
		OBS_PLUGIN_DIR="${XDG_CONFIG_HOME}/obs-studio/plugins"
	elif [ -d "${HOME}/.config/obs-studio" ]; then
		OBS_PLUGIN_DIR="${HOME}/.config/obs-studio/plugins"
	else
		OBS_PLUGIN_DIR="${HOME}/.config/obs-studio/plugins"
		warn "no existing OBS config found; installing to ${OBS_PLUGIN_DIR} anyway"
	fi
fi

DEST="${OBS_PLUGIN_DIR}/${PLUGIN_NAME}"
mkdir -p "${DEST}/bin/64bit" "${DEST}/data"

install -m 0644 "${SO_FILE}" "${DEST}/bin/64bit/${PLUGIN_NAME}.so"
rm -rf "${DEST}/data/locale"
cp -r data/locale "${DEST}/data/"
ok "installed plugin to ${DEST}"

# ---------------------------------------------------------------- summary
cat <<EOF

\033[1mPlugin installed.\033[0m

1. Close OBS Studio completely (if running) and start it again.
2. Sources -> + -> "App Audio Capture (PipeWire)".
3. Play something (Firefox, VLC, ...), then pick the app in Properties.

Quick checks if something fails:
  wpctl status            # is PipeWire + WirePlumber active?
  pw-cli ls Node          # look for the node "OBS: <source name>"
  pw-cli ls Link          # links between the app and the capture sink
  pw-top                  # live activity

OBS log: ~/.config/obs-studio/obs-studio.txt  (search for [linux-capture-audio-obs])

System-wide install (optional):  sudo cmake --install build
Uninstall from user dir:         rm -rf "${DEST}"
EOF
