#!/usr/bin/env bash

#/**
# * Copyright 2026 RDK Management
# *
# * Licensed under the Apache License, Version 2.0 (the "License");
# * you may not use this file except in compliance with the License.
# * You may obtain a copy of the License at
# *
# * http://www.apache.org/licenses/LICENSE-2.0
# *
# * Unless required by applicable law or agreed to in writing, software
# * distributed under the License is distributed on an "AS IS" BASIS,
# * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# * See the License for the specific language governing permissions and
# * limitations under the License.
# *
# * SPDX-License-Identifier: Apache-2.0
# */
#
# Build the conformance binary (VARIANT=CPP → GoogleTest).
#
# Framework deps (ut-core, ut-raft, the Rialto API reference, ...) are INSTALLED
# at fixed versions by install.sh into the gitignored framework/ area, never
# committed. This script ensures they are installed, then delegates to ut-core's
# Makefile. By default it does NOT build Rialto — the suite links an installed
# libRialtoClient, resolved on the build host/target (correct for real targets).
#
# To run on a Linux host with no hardware Rialto, build the software stack first
# with ./build-rialto.sh; the Makefile then auto-discovers it. See build-rialto.sh.
#
# Building and testing are separate (issue #104): this script builds and packages,
# ./test.sh runs. A successful build leaves the deployable tarball in build/dist,
# which is exactly what test.sh ships to the target — nothing in the test path
# ever compiles.
#
# Usage:
#   ./build.sh                 # linux target, VARIANT=CPP, then package
#   ./build.sh --no-package    # compile only, skip the tarball
#   ./build.sh TARGET=arm      # arm cross-compile (toolchain sourced from env)
#   ./build.sh clean | cleanall

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
UT_CORE_DIR="${ROOT_DIR}/framework/ut-core"

# Ensure the framework is installed at its pinned versions (idempotent).
if [ ! -f "${UT_CORE_DIR}/Makefile" ]; then
    echo "[build.sh] framework not installed yet — running install.sh"
    "${ROOT_DIR}/install.sh"
fi

# Pass-through make args (e.g. TARGET=arm) and clean verbs. --no-package is ours.
PACKAGE=1
MAKE_ARGS=()
for arg in "$@"; do
    case "${arg}" in
        --no-package) PACKAGE=0 ;;
        *)            MAKE_ARGS+=("${arg}") ;;
    esac
done

# ut-core 5.1.0 never writes .d dependency files, so make cannot see that an
# object depends on a header: change a header and only the .cpp files that
# changed are rebuilt, linked against objects compiled for the old layout (#132).
# Fingerprint every header the suite compiles against, plus the pins, and drop
# this target's objects when the fingerprint moves.
TARGET_NAME="linux"
for arg in ${MAKE_ARGS[@]+"${MAKE_ARGS[@]}"}; do
    case "${arg}" in TARGET=*) TARGET_NAME="${arg#TARGET=}" ;; esac
done
OBJ_DIR="${ROOT_DIR}/build/${TARGET_NAME}/obj"
STAMP="${ROOT_DIR}/build/${TARGET_NAME}/.header-fingerprint"
case " ${MAKE_ARGS[*]-} " in
    *" clean "*|*" cleanall "*) ;;
    *)
        fingerprint="$(cd "${ROOT_DIR}" && {
            find include src framework/.native-install/include \
                 -type f \( -name '*.h' -o -name '*.hpp' \) 2>/dev/null | LC_ALL=C sort | xargs -r sha256sum
            sha256sum framework.lock
        } | sha256sum | cut -d' ' -f1)"
        if [ -d "${OBJ_DIR}" ] && [ "$(cat "${STAMP}" 2>/dev/null)" != "${fingerprint}" ]; then
            echo "[build.sh] headers or pins changed since the last build — rebuilding every object"
            rm -rf "${OBJ_DIR}"
        fi
        ;;
esac

echo "[build.sh] building (VARIANT=CPP) ${MAKE_ARGS[*]-}"
# Safe expansion: pass MAKE_ARGS only when non-empty (an empty "${a[@]:-}" expands
# to a single empty argument, which make rejects as an invalid file name).
make -C "${ROOT_DIR}" VARIANT=CPP ${MAKE_ARGS[@]+"${MAKE_ARGS[@]}"}

case " ${MAKE_ARGS[*]-} " in
    *" clean "*|*" cleanall "*) ;;
    *) mkdir -p "$(dirname "${STAMP}")" && printf '%s\n' "${fingerprint}" > "${STAMP}" ;;
esac

echo "[build.sh] done -> ${ROOT_DIR}/build/bin/rialto_conformance"

# Package unless told not to, and never for a clean verb — test.sh consumes this.
case " ${MAKE_ARGS[*]-} " in
    *" clean "*|*" cleanall "*) PACKAGE=0 ;;
esac
if [ "${PACKAGE}" -eq 1 ]; then
    echo "[build.sh] packaging"
    ARTIFACT="$("${ROOT_DIR}/packaging/package.sh")"
    echo "[build.sh] package -> ${ARTIFACT}"
fi
