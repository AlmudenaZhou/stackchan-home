#!/bin/bash
# Escribe en el Stack-chan el firmware compilado.
#   bash flashear.sh            -> solo enseña el plan (qué se escribe y dónde)
#   bash flashear.sh --aplicar  -> lo escribe y luego lo comprueba con verify_flash
# No toca la NVS (calibración de servos, WiFi y vinculación con la app).
# Para volver al de fábrica: ver «Para restaurar» en homelab-estado.md.
set -euo pipefail
cd "$(dirname "$0")/../firmware/build"
PUERTO=/dev/ttyACM0

echo "Plan: se escribirá en $PUERTO lo siguiente (dirección y fichero):"
cat flash_args
echo

if [ "${1:-}" != "--aplicar" ]; then
  echo "Prueba en seco: no se ha escrito nada. Repite con --aplicar."
  exit 0
fi

docker run --rm --device "$PUERTO" -v "$PWD":/build -w /build espressif/idf:v6.1 bash -c "
  esptool.py --chip esp32s3 --port $PUERTO --after no_reset write_flash @flash_args &&
  esptool.py --chip esp32s3 --port $PUERTO verify_flash @flash_args
"
