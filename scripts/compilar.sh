#!/bin/bash
# Compila el firmware con la imagen oficial de Espressif (en el CT 100).
# No toca el robot. El resultado queda en firmware/build/.
set -euo pipefail
cd "$(dirname "$0")/../firmware"
docker run --rm -v "$PWD":/project -w /project espressif/idf:v6.1 bash -c '
  git config --global --add safe.directory "*"
  python3 fetch_repos.py
  idf.py build
'
ls -l build/*.bin
sha256sum build/stack-chan.bin
