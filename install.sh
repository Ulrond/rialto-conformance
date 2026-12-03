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
# Install the framework testing suite at fixed versions (§4).
#
# Clones every dependency in framework.lock into the gitignored framework/ area
# at its exact pinned ref — only if not already present (the ut-raft clone_repo
# idiom). These deps are INSTALLED, never committed. ut-core's own build.sh then
# pulls ut-control + GoogleTest at its pinned versions during the build.
#
#   ut-core           — the test runner (VARIANT=CPP / GoogleTest)
#   python_raft + ut-raft — host-side orchestration (deploy/run/adjudicate)
#   rialto + rialto-gstreamer — the API reference the cases are written against
#                       (public client headers + the rialtomse*sink surface).
#                       The suite does NOT build Rialto; these are the reference
#                       for compiling/checking against the public API. The
#                       runtime lib (libRialtoClient) comes from the installed
#                       Rialto on the build host/target via pkg-config.
#
# Run:  ./install.sh        (then ./build.sh to build)

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FRAMEWORK_DIR="${ROOT_DIR}/framework"
LOCK_FILE="${ROOT_DIR}/framework.lock"

mkdir -p "${FRAMEWORK_DIR}"

# Clone a repo at a fixed ref, only if the target path is absent.
clone_repo()
{
    local name="$1" repo_url="$2" ref="$3"
    local path="${FRAMEWORK_DIR}/${name}"

    if [ -d "${path}/.git" ]; then
        echo "[install.sh] ${name}: present, checking out pinned ${ref}"
        # Honour a change of repo_url in the lock (e.g. a temporary fork pin):
        # re-point origin at the locked URL and fetch it, so a pinned commit that
        # lives only in that remote (not the one the clone was first made from)
        # resolves. Without this an existing clone fetches the stale origin and a
        # fork-only SHA fails with "reference is not a tree".
        git -C "${path}" remote set-url origin "${repo_url}"
        git -C "${path}" fetch --quiet --tags origin || true
        # build-rialto.sh overwrites the in-tree OCDM stub with the selected
        # backend (backends/opencdm/<name>/open_cdm.cpp), so a clone that has been
        # built carries a modification git refuses to check out over. It is
        # generated, never authored here — restore it, exactly as build-rialto.sh
        # does before it re-applies the backend. Without this a pin bump aborts
        # with "local changes would be overwritten by checkout".
        git -C "${path}" checkout --quiet -- stubs/opencdm/open_cdm.cpp 2>/dev/null || true
        git -C "${path}" checkout --quiet "${ref}"
        return
    fi

    echo "[install.sh] cloning ${name} @ ${ref}"
    git clone --quiet "${repo_url}" "${path}"
    git -C "${path}" checkout --quiet "${ref}"
}

echo "[install.sh] installing framework deps from framework.lock (fixed versions, never committed)"
while read -r name repo_url ref _role; do
    case "${name}" in
        ''|\#*) continue ;;  # skip blanks + comments
    esac
    clone_repo "${name}" "${repo_url}" "${ref}"
done < "${LOCK_FILE}"

# Install the python_raft / ut-raft host requirements into an ISOLATED venv, so
# host setup never touches (or conflicts with) the system Python environment.
# The venv lives at python_venv/ (gitignored). If venv is unavailable we fall
# back to `pip install --user` with a warning rather than polluting site-packages.
VENV_DIR="${ROOT_DIR}/python_venv"
REQS=("${FRAMEWORK_DIR}/python_raft/requirements.txt" "${FRAMEWORK_DIR}/ut-raft/requirements.txt")

install_reqs()
{
    local pip_cmd=("$@")
    for req in "${REQS[@]}"; do
        if [ -f "${req}" ]; then
            echo "[install.sh] ${pip_cmd[0]##*/} install -r ${req#${ROOT_DIR}/}"
            "${pip_cmd[@]}" install -q -r "${req}" || echo "[install.sh] WARN: install failed for ${req}"
        fi
    done
}

# The venv belongs to the HOST, which is where raft runs. A container build
# (sc-build.sh, sc-run.sh) mounts the same tree, so a venv made in there has its
# interpreter link pointing at the container's python, and the host sees none of
# its packages (#128). Skip it inside a container, and recreate a host venv made
# for a different python.
# python_raft pins (pillow 10.2.0, PyYAML 6.0.1) have no builds past python
# 3.12, so pick the newest supported interpreter on PATH; RAFT_PYTHON overrides.
RAFT_PY="${RAFT_PYTHON:-}"
if [ -z "${RAFT_PY}" ]; then
    for cand in python3.12 python3.11 python3.10 python3; do
        if command -v "${cand}" >/dev/null 2>&1; then RAFT_PY="${cand}"; break; fi
    done
fi
# Resolve symlinks: a venv made through a link (uv's ~/.local/bin/python3.x)
# cannot find the interpreter's standard library.
RAFT_PY="$(readlink -f "$(command -v "${RAFT_PY}")")"
host_py="$("${RAFT_PY}" -c 'import sys; print("%d.%d" % sys.version_info[:2])' 2>/dev/null || true)"
venv_py="$(sed -n 's/^version[_a-z]* *= *\([0-9]*\.[0-9]*\).*/\1/p' "${VENV_DIR}/pyvenv.cfg" 2>/dev/null | head -1 || true)"
if [ -f /.dockerenv ]; then
    echo "[install.sh] in a container — leaving the host venv (python_venv/) alone"
elif "${RAFT_PY}" -m venv --help >/dev/null 2>&1; then
    if [ -x "${VENV_DIR}/bin/python" ] && [ -n "${venv_py}" ] && [ "${venv_py}" != "${host_py}" ]; then
        echo "[install.sh] python_venv/ was made for python ${venv_py}, ${RAFT_PY} is ${host_py} — recreating"
        rm -rf "${VENV_DIR}"
    fi
    if [ ! -x "${VENV_DIR}/bin/python" ]; then
        echo "[install.sh] creating host venv -> python_venv/ with ${RAFT_PY} (isolated raft deps)"
        "${RAFT_PY}" -m venv "${VENV_DIR}"
    fi
    "${VENV_DIR}/bin/python" -m pip install -q --upgrade pip >/dev/null 2>&1 || true
    install_reqs "${VENV_DIR}/bin/python" -m pip
    echo "[install.sh] raft host deps installed in python_venv/ — run the raft suite with:"
    echo "[install.sh]   python_venv/bin/python raft/suites/test_rialto_conformance.py ..."
elif command -v pip3 >/dev/null 2>&1; then
    echo "[install.sh] WARN: python venv unavailable; installing raft deps with 'pip3 --user'"
    install_reqs pip3 --user
else
    echo "[install.sh] WARN: no venv and no pip3 — skipping raft host deps (install python3-venv)"
fi

echo "[install.sh] framework installed under framework/ (gitignored). Next: ./build.sh"
