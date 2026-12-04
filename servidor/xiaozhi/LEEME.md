# Servidor de voz del Stack-chan (VM 102)

Copia **sin claves** de lo que corre en la VM 102 (`/opt/ia`), para poder rehacerlo. Lo de verdad está en la VM; esto es la referencia.

## Qué hay

| Fichero | Dónde va en la VM | Para qué |
|---|---|---|
| `config.ejemplo-es.yaml` | `/opt/ia/xiaozhi/data/.config.yaml` | Configuración del xiaozhi en español (solo los cambios sobre el `config.yaml` de serie). Las claves salen como `"<CAMBIAR>"`. |
| `config.ejemplo-en.yaml` | `/opt/ia/xiaozhi-en/data/.config.yaml` | La del inglés. **No se edita a mano:** la genera `idiomas/generar-en.py`. |
| `plantilla-es.txt`, `plantilla-en.txt` | `data/` de cada xiaozhi | Plantilla del prompt (en vez de la de serie en chino). La inglesa la escribe el generador. |
| `idiomas/generar-en.py` | `/opt/ia/xiaozhi/idiomas/` | Copia la configuración española y cambia lo del idioma (Whisper `en`, voz `lessac`, plantilla, puertos 8010/8013, pasarela MQTT del inglés). Sin argumentos, prueba en seco; con `--aplicar`, escribe. |
| `parches/asr_openai.py` (+ `.diff`) | `/opt/ia/xiaozhi/parches/`, montado en solo lectura sobre `core/providers/asr/openai.py` | Manda el idioma a Whisper y permite guardar los WAV de prueba (`guardar_wav`). |
| `parches/sendAudioHandle.py` (+ `.diff`) | igual, sobre `core/handle/sendAudioHandle.py` | `PRE_BUFFER_COUNT` de 2 a 8: 480 ms de colchón de audio contra los cortes de la WiFi. |
| `parches/helloHandle.py` (+ `.diff`) | igual, sobre `core/handle/helloHandle.py` | Al saludar, responde al robot con la frecuencia real de la voz del servidor (24 kHz) en vez de copiar la del micrófono (16 kHz). Así el robot no remuestrea. |
| `compose.ejemplo.yaml` | `/opt/ia/compose.yaml` | Todos los servicios: `ollama`, `speaches`, `xiaozhi`, `xiaozhi-en`, `mqtt-gateway`, `mqtt-gateway-en`. |
| `../mqtt-gateway/` | `/opt/ia/mqtt-gateway` y `/opt/ia/mqtt-gateway-en` | Configuración de las dos pasarelas MQTT + UDP (ver abajo). |

**Al actualizar xiaozhi**, comprobar que los dos parches siguen cuadrando con los ficheros nuevos (`diff` contra los `.diff` de aquí).

## Puertos (cortafuegos de Proxmox: solo el grupo `stackchan`)

| Idioma | OTA | WebSocket | MQTT | Audio UDP |
|---|---|---|---|---|
| Español (`xiaozhi`) | 8003 | 8000 | 1883 (`mqtt-gateway`) | 8884 |
| Inglés (`xiaozhi-en`) | 8013 | 8010 | 1884 (`mqtt-gateway-en`) | 8885 |

El robot pregunta a la OTA de su idioma (la elige con la tecla I de la Cardputer, `SCH1 IDI`). Si la respuesta trae `mqtt`, usa MQTT + UDP; si solo trae `websocket`, WebSocket.

## Por qué MQTT + UDP y no WebSocket

Con WebSocket la voz va por TCP: cada trozo de audio se queda en la RAM interna del robot hasta que el servidor confirma que le llegó. Con una WiFi regular se acumulan y el robot (con muy poca RAM interna) se queda sin memoria: `EspTcp: Send failed: errno=11`, voz a trozos y, al arrancar directo al asistente, ni siquiera manda el micrófono. Con UDP, como en la nube de xiaozhi, el audio no se guarda: si se pierde un trozo, se oye un salto y ya. Es para lo que está pensado el firmware.

## Pasarelas MQTT (`../mqtt-gateway/`)

- Código: `xinnan-tech/xiaozhi-mqtt-gateway`, commit `a6562e7`, clonado en `/opt/ia/mqtt-gateway` (y copiado a `mqtt-gateway-en`), con `npm install --omit=dev` hecho una vez. Corren con `node:20-alpine` fijada por su digest (node 20.20.2). Ver `VERSION-HOMELAB.txt`.
- `mqtt.es.json` / `mqtt.en.json` → `config/mqtt.json` de cada una: a qué xiaozhi reenvían (`ws://xiaozhi:8000/...` o `ws://xiaozhi-en:8000/...`, red interna de Docker).
- `env.ejemplo-es` / `env.ejemplo-en` → `.env` de cada una (permisos 600). `MQTT_SIGNATURE_KEY` tiene que ser la misma que `server.mqtt_signature_key` de su xiaozhi; cada idioma, la suya. El puerto de gestión (8007/8008) no se publica fuera de Docker.

## Montarlo desde cero

1. Clonar la pasarela: `docker run --rm -v /opt/ia:/w -w /w alpine/git clone https://github.com/xinnan-tech/xiaozhi-mqtt-gateway.git mqtt-gateway` y `git -C mqtt-gateway checkout a6562e7`.
2. `docker run --rm -v /opt/ia/mqtt-gateway:/app -w /app node:20-alpine npm install --omit=dev`; copiar `mqtt.es.json` a `config/mqtt.json` y crear `.env` desde `env.ejemplo-es` con una clave nueva (`head -c 200 /dev/urandom | tr -dc A-Za-z0-9 | head -c 24`).
3. Lo mismo para `mqtt-gateway-en` (puertos 1884/8885/8008, otra clave).
4. Poner la clave del español en `server.mqtt_signature_key` de `.config.yaml`; `python3 idiomas/generar-en.py --aplicar` para el inglés (lee su clave del `.env`).
5. Cortafuegos de la VM 102: 1883/tcp, 8884/udp, 1884/tcp y 8885/udp solo desde `+stackchan`.
6. `cd /opt/ia && docker compose up -d`. Comprobar: `docker logs mqtt-gateway` (MQTT en 1883, UDP en 8884) y que la OTA devuelve un bloque `mqtt`.

## Deshacer (volver a WebSocket)

Quitar `mqtt_gateway`, `mqtt_signature_key` y `udp_gateway` de `.config.yaml` (y las tres líneas `mqtt` de `generar-en.py`), `generar-en.py --aplicar`, `docker compose stop mqtt-gateway mqtt-gateway-en` y reiniciar los dos xiaozhi. El robot vuelve solo a WebSocket en el siguiente arranque. En la VM quedan las copias `.antes-mqtt` de cada fichero.

## Nombre del modelo: stackchan-llm

xiaozhi (core/providers/llm/ollama/ollama.py) mete "/no_think " delante del
mensaje del usuario si el nombre del modelo empieza por "qwen3", y como copia
la lista sin copiar cada mensaje, el prefijo se queda en el historial. qwen3:4b-instruct
no piensa y no entiende esa orden: con frases cortas o mal transcritas contestaba
"No entiendo que quieres decir con /no_think ...". Por eso se usa un alias que no
empieza por qwen3 (mismo modelo, sin ocupar disco):

    docker exec ollama ollama cp qwen3:4b-instruct stackchan-llm

y model_name: stackchan-llm en la configuracion. Para deshacerlo: volver a
qwen3:4b-instruct en model_name y docker exec ollama ollama rm stackchan-llm.

## Colchon de audio con MQTT + UDP

Con WebSocket se uso PRE_BUFFER_COUNT = 8 (480 ms). Con MQTT + UDP, esa rafaga de
8 paquetes llega de golpe y el robot, sin RAM interna, tira parte: el registro del
robot mostraba 36 de ~110 paquetes perdidos ("wrong sequence"). Desde el 3 de
diciembre, 21:40, el parche deja PRE_BUFFER_COUNT = 2 (el valor de serie) y la voz
se oye bien. Si se vuelve a WebSocket, valorar subirlo otra vez.

## Filtro de voz y frases inventadas (asr_openai.py)

Desde el 4 de diciembre (00:25) el parche de asr_openai.py manda vad_filter=true a
speaches: Whisper quita los trozos sin voz antes de transcribir (con 2 s de ruido
blanco, sin filtro devolvia "Gracias."; con filtro, nada). Ademas descarta las
frases que Whisper se inventa con ruido (FRASES_FALSAS: "suscribete", "gracias por
ver", "subtitulos por", "thanks for watching"...; se comparan en minusculas, por
subcadena) y lo apunta en el registro como "frase inventada descartada". Se
configura en ASR.OpenaiASR con vad_filter: false o frases_falsas: [...]. Copia
anterior en la VM: parches/asr_openai.py.antes-vad. Script: parche_vad.py.

## Cache del prompt de Ollama (4 de diciembre de 2026)

Leer el prompt (~2 200 tokens) le cuesta a la GTX 1660 Super unos 10 s (~220 tokens/s;
medido, y no mejora sin flash attention). Por eso el prompt no debe cambiar entre llamadas:

- parches/connection.py: no anade la herramienta virtual direct_answer. Antes iba solo en
  la primera llamada, asi que la segunda (tras usar una herramienta) cambiaba la lista de
  herramientas y perdia la cache: ~10 s en cada pregunta con herramienta.
- parches/plugin_executor.py: get_lunar deja de ser obligatoria (prompt mas corto).
- parches/fecha_hoy.py: herramienta nueva con la fecha de hoy (Europe/Madrid); la plantilla
  ya no lleva {{today_date}} ni {{today_weekday}}, asi que el prompt no cambia al cambiar de
  dia. Va en Intent.function_call.functions: [fecha_hoy].

Script: parches/cambios_cache.py (prueba en seco; --aplicar guarda copias *.antes-cache).
Para deshacer en la VM: restaurar compose.yaml, .config.yaml, plantilla-es.txt y
generar-en.py desde sus *.antes-cache, generar-en.py --aplicar y docker compose up -d
xiaozhi xiaozhi-en. Al actualizar xiaozhi, rehacer los .orig.py y revisar los .diff.
