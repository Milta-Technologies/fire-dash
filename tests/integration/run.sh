#!/usr/bin/env bash
# Runs fdash against real systemd in throwaway containers. Needs Docker; does not touch the host's services.
# Usage: [SCENARIOS="memory tui"] run.sh [base image...]
set -uo pipefail
cd "$(dirname "$0")/../.." || exit 1
[ $# -gt 0 ] || set -- debian:12 ubuntu:24.04

run_one() {
    local base="$1" out="$2" id image failed=0
    image="fdash-integration:${base//[:\/]/-}"
    docker build -q --build-arg "BASE=${base}" -t "${image}" tests/integration >/dev/null || return 1
    id="$(docker run -d --privileged --cgroupns=private --tmpfs /run --tmpfs /tmp "${image}")" || return 1
    for _ in $(seq 40); do
        docker exec "${id}" systemctl is-system-running 2>/dev/null | grep -qE 'running|degraded' && break
        sleep 0.5
    done
    docker cp -q . "${id}:/opt/fdash"
    docker exec "${id}" bash -c 'cd /opt/fdash && make clean >/dev/null && make -j4 2>&1 | grep -E "error|implicit|Build complete" && make install >/dev/null' || failed=1

    local names name pids=()
    names="$(docker exec -e SCENARIOS="${SCENARIOS:-}" "${id}" bash /opt/fdash/tests/integration/scenarios.sh --list)"
    for name in ${names}; do
        docker exec "${id}" bash /opt/fdash/tests/integration/scenarios.sh "${name}" >"${out}/${name}" 2>&1 &
        pids+=($!)
    done
    local i=0
    for name in ${names}; do
        # A check that fails inside a pipeline cannot end the scenario, but always prints FAILED
        if wait "${pids[$i]}" && ! grep -q '^FAILED:' "${out}/${name}"; then
            echo "PASS ${name}"
        else
            failed=1
            echo "FAIL ${name}"
            sed 's/^/    /' "${out}/${name}"
        fi
        i=$((i + 1))
    done
    docker rm -f "${id}" >/dev/null
    return "${failed}"
}

status=0
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp}"' EXIT
pids=()
for base in "$@"; do
    dir="${tmp}/${base//[:\/]/-}"
    mkdir -p "${dir}/out"
    run_one "${base}" "${dir}/out" >"${dir}/log" 2>&1 &
    pids+=($!)
done
i=0
for base in "$@"; do
    wait "${pids[$i]}" || status=1
    echo "=== ${base}"
    cat "${tmp}/${base//[:\/]/-}/log"
    i=$((i + 1))
done
exit "${status}"
