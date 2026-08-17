#!/usr/bin/env bash
set -euo pipefail

required_commands=(awk cc c++ cmake git make pkg-config sha256sum)
ubuntu_packages=(
  build-essential
  cmake
  git
  pkg-config
  libaio-dev
  libbz2-dev
  liblz4-dev
  librocksdb-dev
  libsnappy-dev
  liburing-dev
  liburcu-dev
  libxxhash-dev
  libzstd-dev
  zlib1g-dev
)

missing_commands=()
for command_name in "${required_commands[@]}"; do
  command -v "${command_name}" >/dev/null 2>&1 ||
    missing_commands+=("${command_name}")
done

missing_packages=()
if command -v dpkg-query >/dev/null 2>&1; then
  for package_name in "${ubuntu_packages[@]}"; do
    package_status=$(dpkg-query -W -f='${db:Status-Abbrev}' \
      "${package_name}" 2>/dev/null || true)
    [[ ${package_status} == ii* ]] || missing_packages+=("${package_name}")
  done
fi

if ((${#missing_commands[@]} > 0 || ${#missing_packages[@]} > 0)); then
  if ((${#missing_commands[@]} > 0)); then
    printf 'missing required commands:' >&2
    printf ' %s' "${missing_commands[@]}" >&2
    printf '\n' >&2
  fi
  if ((${#missing_packages[@]} > 0)); then
    printf 'missing Ubuntu packages:' >&2
    printf ' %s' "${missing_packages[@]}" >&2
    printf '\ninstall all benchmark dependencies with:\n' >&2
    printf '  sudo apt-get update\n  sudo apt-get install -y' >&2
    printf ' %s' "${ubuntu_packages[@]}" >&2
    printf '\n' >&2
  fi
  exit 2
fi

printf 'benchmark dependency preflight: PASS\n'
