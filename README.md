# stackchan-home

Firmware del Stack-chan oficial de M5Stack (K151, CoreS3) con dos añadidos
para casa, sin quitar nada de lo que trae de fábrica:

- **Avisos de ejercicio** (estirar, levantarse, cinta) a la hora que diga `avisos.json`.
- **Resumen del día**: dejar la mano quieta en la cabeza 1-4 segundos muestra el texto de `resumen.json`.

Los dos ficheros, y la hora (`/hora`), los sirve un nginx en el servidor de casa
(`http://192.168.1.47:8090`), solo en la red local.

## Estructura

| Carpeta | Qué hay |
|---|---|
| `firmware/` | Firmware oficial (`m5stack/StackChan`, commit `28b9f0c`) + cambios. Lo nuevo está en `firmware/main/custom/`. |
| `servidor/nginx/` | `compose.yaml` y configuración del nginx que sirve los JSON. |
| `ejemplos/` | Formato de `avisos.json` y `resumen.json`. |
| `scripts/` | Montar el repositorio, compilar y flashear desde el CT 100. |

El historial separa el firmware oficial (primer commit) de los cambios
(segundo), así que `git diff HEAD~2 HEAD~1` enseña exactamente lo añadido.

## Formato de los ficheros

`avisos.json`:

```json
{ "fecha": "2026-12-03",
  "avisos": [ { "hora": "10:55", "tipo": "estirar", "texto": "Estira el cuello y los hombros." } ] }
```

`resumen.json`:

```json
{ "fecha": "2026-12-03", "texto": "Buenos días. Hoy tienes tres reuniones..." }
```

- Solo se usan si `fecha` es la de hoy.
- Un aviso se dice si su hora ha pasado hace menos de 10 minutos (al encender
  a media mañana no suelta los atrasados).
- Sin `avisos.json` de hoy, de lunes a viernes avisa de levantarse a las :55 de
  cada hora entre las 9 y las 18.

## Opciones (`idf.py menuconfig` → «stackchan-home»)

- Activar o apagar todo (apagado = firmware de fábrica).
- URL del servidor, cada cuántos minutos descargar, zona horaria, horario de
  los avisos por defecto.
- Voz del asistente para avisos (sí) y para el resumen (no). Esa voz pasa por
  la nube del asistente de fábrica: el resumen queda solo en pantalla hasta
  tener voz local (Piper).

## Compilar y flashear (en el CT 100)

```bash
bash scripts/compilar.sh
bash scripts/flashear.sh            # prueba en seco: enseña qué se escribe
bash scripts/flashear.sh --aplicar  # escribe y comprueba
```

`flashear.sh` no toca la NVS: se conservan la calibración de los servos, la
WiFi y la vinculación con la app. La copia completa de fábrica está en
`/mnt/datos/stackchan-fw/backup/`.

## Actualizaciones de M5Stack

La versión es `1.6.2-home`. El firmware no sabe comparar ese sufijo, así que no
se actualiza solo y no pierde los cambios (salvo una actualización «forzada»
desde el servidor de M5Stack). Para traer mejoras oficiales: actualizar
`firmware/` al commit nuevo y volver a aplicar el segundo commit.
