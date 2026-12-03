# stackchan-home

Firmware del Stack-chan oficial de M5Stack (K151, CoreS3) con dos añadidos
para casa, sin quitar nada de lo que trae de fábrica:

- **Avisos de ejercicio** (estirar, levantarse, cinta) a la hora que diga `avisos.json`.
- **Resumen del día, a petición**: le pides al asistente «dime mi resumen» y el robot muestra y lee `resumen.json`. Va por una herramienta MCP (`self.robot.resumen_del_dia`) que se ejecuta en el robot: a la nube del asistente solo llega la petición, nunca el texto del resumen.
- **Voz local con Piper** (`servidor/piper`): convierte en audio cada frase en la torre; el robot la descarga y la reproduce sin pasar por ninguna nube.

Los dos ficheros, y la hora (`/hora`), los sirve un nginx en el servidor de casa
(`http://192.168.1.47:8090`), solo en la red local.

## Estructura

| Carpeta | Qué hay |
|---|---|
| `firmware/` | Firmware oficial (`m5stack/StackChan`, commit `28b9f0c`) + cambios. Lo nuevo está en `firmware/main/custom/`. |
| `servidor/nginx/` | `compose.yaml` y configuración del nginx que sirve los JSON, la hora y los audios. |
| `servidor/piper/` | Contenedor de Piper que genera `audio/<id>.ogg` para cada texto (sin red). |
| `servidor/xiaozhi/` | Copia sin claves del servidor de voz de la VM 102: configuración en español e inglés, plantillas, parches, generador del inglés y compose. Ver su `LEEME.md`. |
| `servidor/mqtt-gateway/` | Configuración de las dos pasarelas MQTT + UDP (español 1883/8884, inglés 1884/8885). |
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
- Pedir también el resumen apoyando la mano en la cabeza (apagado: el sensor da falsos toques).
- URL del servidor, cada cuántos minutos descargar, zona horaria, horario de
  los avisos por defecto.
- Voz local con Piper (sí). Si el audio aún no existe, voz del asistente para
  los avisos (sí) y para el resumen (no): esa voz pasa por la nube del
  asistente de fábrica.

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

## Servidor de la IA: casa o nube (desde 1.7-home)

El asistente puede hablar con dos servidores:

- **Nube de xiaozhi** (la de serie): `https://api.tenclass.net/xiaozhi/ota/` (`CONFIG_OTA_URL`). La voz sale de casa.
- **Servidor de casa** (VM 102 del homelab): `http://192.168.1.12:8003/xiaozhi/ota/` (`CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL`). La voz no sale de casa: xiaozhi-server + Whisper + Ollama + Piper.

### Cambiarlo en el robot

**Ajustes → AI.Agent → Servidor**, interruptor «Usar el servidor de casa», **Confirm**. El robot se reinicia y, al arrancar el asistente, se conecta al servidor elegido. Esta pantalla no necesita red ni servidor: siempre se puede volver a la nube desde aquí.

### Cómo funciona (código: `firmware/main/custom/servidor_ia.cpp`)

- El firmware de xiaozhi (`xiaozhi-esp32/main/ota.cc`, `Ota::GetCheckVersionUrl()`) lee la clave `ota_url` del espacio `wifi` de la NVS. Si no existe, usa `CONFIG_OTA_URL` (la nube).
- Activar «servidor de casa» guarda la dirección de casa en `wifi/ota_url` y **borra los espacios `mqtt` y `websocket`** de la NVS (la conexión que dio la nube). Motivo: `application.cc` usa el MQTT guardado si la OTA no responde o no trae protocolo, así que sin borrarlo el robot podría volver a la nube por su cuenta si el servidor de casa está apagado. Así, si el servidor de casa no responde, el robot da error y se queda sin asistente; la voz no sale de casa.
- Desactivarlo borra `wifi/ota_url` y el espacio `websocket`; la nube vuelve a mandar su configuración (MQTT) en la siguiente OTA. La vinculación con la app no se toca.
- No se toca nada más de la NVS: WiFi, calibración de los servos y vinculación siguen igual.
- El menú reinicia el robot al salir (`_need_warm_reset`), que es cuando se vuelve a leer la dirección.
- La entrada del menú está en `firmware/main/apps/app_setup/app_setup.cpp` (sección «AI.Agent», tras «Power Saving»).

### Cambiarlo a mano

- **Cambiar la dirección del servidor de casa** (otra IP o puerto): en `idf.py menuconfig`, menú de stackchan-home, «Dirección OTA del servidor de IA de casa», o en `sdkconfig` la línea `CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL="http://IP:8003/xiaozhi/ota/"` (la barra final es obligatoria). Compilar con `idf.py reconfigure build`, grabar, y en el robot apagar y volver a encender el interruptor (si no, sigue guardada la dirección vieja). También hay que cambiar `server.websocket` en la configuración de xiaozhi-server y las reglas del cortafuegos.
- **Volver a la nube sin la pantalla de ajustes**: grabar otro firmware no basta (todos leen `wifi/ota_url`). La forma segura es restaurar la copia de la flash de fábrica (ver «Para volver al de fábrica» en el estado del homelab), que deja la NVS como venía.
- **Comprobar qué servidor usa**: la pantalla de ajustes muestra el interruptor según lo guardado. En el registro serie sale `Setup-ServidorIA` al guardar. En la VM 102, `sudo docker logs xiaozhi` muestra cada conexión del robot (si no aparece nada al hablarle, está usando la nube).

## Modo silencio (avisos solo en pantalla)

Para reuniones: el aviso sale en la cara (tarjeta) pero sin sonido ni voz. Tres formas, que se suman:

- **Campo `modo` de cada aviso** en `avisos.json`: `"pantalla"` = solo tarjeta; `"voz"` o sin campo = tarjeta, sonido y voz. Piper no genera audio para los avisos `"pantalla"`.
- **Franjas `silencio`** en `avisos.json` (al mismo nivel que `fecha`): `[{"desde":"10:00","hasta":"11:00"}]`, hora de Madrid, `desde` incluido y `hasta` excluido (`"24:00"` vale como fin del día), como mucho 24, sin cruzar la medianoche. Valen también para los avisos por defecto: un `avisos.json` de hoy con `silencio` y sin `avisos` deja los de por defecto.
- **Tecla M de la Cardputer** (`homelab-monitor`), por ESP-NOW, protocolo SCH1 (texto ASCII, <= 32 bytes): `SCH1 SIL <1-480>` silencia esos minutos, `SCH1 VOZ` lo quita, `SCH1 EST` pregunta. El robot contesta `SCH1 OK SIL HH:MM` (hora de Madrid en que acaba) u `SCH1 OK VOZ`. Solo acepta mensajes de `CONFIG_STACKCHAN_HOME_CARDPUTER_MAC` (menuconfig, `stackchan-home`); vacía, no escucha ESP-NOW (`CONFIG_STACKCHAN_HOME_SILENCIO_ESPNOW` lo apaga del todo). El silencio de la tecla vive solo en memoria: al reiniciar, vuelve la voz. ESP-NOW arranca cuando el asistente está listo (WiFi conectada), en el canal de la WiFi de casa, sin cifrar.

Mientras hay silencio (por franja o por tecla), la cara lleva una etiqueta "Silencio" arriba a la derecha.

**Corte de textos por caracteres:** el robot (`recortar_caracteres`, `kMaxCaracteresAviso` = 300 y `kMaxCaracteresResumen` = 2000) y Piper (`MAX_CARACTERES_AVISO` y `MAX_CARACTERES_RESUMEN` en `voz.py`) cortan igual, por caracteres y no por bytes, para que el FNV-1a del texto, y por tanto el nombre del audio, coincida. Si se cambia uno, hay que cambiar el otro.

## Idioma y conexión con el servidor de casa (desde el 3-12-2026)

- **Idioma (español / inglés):** tecla I de la Cardputer (`homelab-monitor`), mensaje ESP-NOW `SCH1 IDI es|en` (respuestas `SCH1 OK IDI xx`, `SCH1 ERR IDI NUBE`, `SCH1 ERR IDI`). El robot cambia `ota_url` en la NVS al xiaozhi de ese idioma (español `:8003`, inglés `:8013`, `CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL_EN`), borra `websocket` y se reinicia. El idioma se guarda (sigue al apagar). La NVS se toca desde la tarea principal (`Application::Schedule`), nunca desde la tarea de ESP-NOW, que tiene la pila en la PSRAM: tocar la flash desde ahí cuelga el robot.
- **MQTT + UDP en vez de WebSocket:** cada xiaozhi tiene su pasarela (ver `servidor/xiaozhi/LEEME.md`). La OTA devuelve `mqtt` y el robot manda la voz por UDP, como con la nube. Con WebSocket (TCP) el robot se quedaba sin RAM interna con una WiFi regular (`EspTcp: Send failed: errno=11`): voz a trozos y, arrancando directo al asistente, sin micrófono.
- **WiFi** (`firmware/sdkconfig.defaults`): sin ahorro de energía, buffers de envío **dinámicos** (`CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER=y`; con los estáticos que dejó la prueba de `SPIRAM_TRY_ALLOCATE_WIFI_LWIP` el robot se colgaba al buscar la WiFi) y 16 buffers dinámicos de recepción con ventana BA de 6.
- **Ojo con `sdkconfig`:** no está en git. Al cambiar opciones de `sdkconfig.defaults`, comprobar después con `grep` en `build/config/sdkconfig.h` que han entrado; y al deshacer una prueba, revisar también las opciones que dependían de ella.

## Historial de la voz con el servidor de casa

Qué se probó el 3-12-2026 y por qué está como está (WebSocket frente a MQTT + UDP,
colchón de audio, alias del modelo y el modo dormido descartado), con cómo volver
atrás y cómo medir las pérdidas de audio: [HISTORIAL-VOZ.md](HISTORIAL-VOZ.md).
