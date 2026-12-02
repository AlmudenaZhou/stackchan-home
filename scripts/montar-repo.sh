#!/bin/bash
# Se ejecuta UNA vez en el CT 100 para crear el repositorio local:
#   1) firmware oficial de M5Stack tal cual (commit fijo)
#   2) los cambios de stackchan-home encima (firmware-home.patch)
# Uso: bash montar-repo.sh <carpeta-con-la-entrega> <carpeta-destino>
set -euo pipefail
ENTREGA=$(realpath "$1")
DEST=$2
UPSTREAM=https://github.com/m5stack/StackChan.git
COMMIT=28b9f0c8bd6acd81cb3c70f1a93c3e373b39d400

[ -e "$DEST" ] && { echo "Ya existe $DEST: no toco nada."; exit 1; }

TMP=$(mktemp -d)
git clone -q "$UPSTREAM" "$TMP/upstream"
git -C "$TMP/upstream" checkout -q "$COMMIT"

mkdir -p "$DEST"
cd "$DEST"
git init -q -b main
git config user.name  "stackchan-home (CT 100)"
git config user.email "stackchan-home@localhost"

cp -r "$TMP/upstream/firmware" firmware
cp "$TMP/upstream/firmware/LICENSE" LICENSE-M5Stack
cp "$ENTREGA/.gitignore" .
git add -A
git commit -qm "Firmware oficial m5stack/StackChan @ ${COMMIT:0:7} (sin cambios)"

git apply --directory=firmware "$ENTREGA/firmware-home.patch"
git add -A
git commit -qm "stackchan-home: avisos de ejercicio y resumen del día

- main/custom/: tarea que descarga avisos.json y resumen.json del servidor de casa
- toque corto en la cabeza = resumen del día
- menú «stackchan-home» en menuconfig para apagarlo todo
- versión 1.6.2-home: sin actualización automática desde M5Stack"

cp -r "$ENTREGA/servidor" "$ENTREGA/ejemplos" "$ENTREGA/scripts" "$ENTREGA/README.md" .
git add -A
git commit -qm "Servidor (nginx), ejemplos de JSON y scripts"

rm -rf "$TMP"
git log --oneline
