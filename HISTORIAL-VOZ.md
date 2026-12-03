# Voz del robot con el servidor de casa: qué se probó y por qué está así

Notas del 3 de diciembre de 2026. Sirven para volver atrás sin repetir errores:
volver a WebSocket, retomar el modo dormido o cambiar de modelo.

## Estado actual (21:45)

- Firmware del robot: `8b5a47f` (`stack-chan.bin` SHA-256 `48f5cd19…`). El
  código de `17a26b4` es el mismo.
- Transporte: **MQTT + UDP** con las pasarelas `mqtt-gateway` (español, 1883 y
  8884/udp) y `mqtt-gateway-en` (inglés, 1884 y 8885/udp). Detalle en
  `servidor/xiaozhi/LEEME.md` y `servidor/mqtt-gateway/`.
- Colchón de audio del servidor: `PRE_BUFFER_COUNT = 2` (el valor de serie).
- Modelo: `qwen3:4b-instruct`, que xiaozhi usa con el nombre `stackchan-llm`.

## 1. WebSocket frente a MQTT + UDP

**Con WebSocket (TCP)**, el audio que no se puede enviar se queda en la RAM
interna del robot, que va justísima: unos 20 KB libres en reposo y 0,8–1 KB
durante una conversación. Con una WiFi regular aparecían
`EspTcp: Send failed: errno=11` cada pocos segundos, la voz salía a trozos y,
al arrancar directamente en el asistente, el robot no mandaba el micrófono.

**Con MQTT + UDP**, como hace la nube de xiaozhi, el robot no guarda nada:
lo que se pierde, se pierde. Es lo que se usa desde las 19:40.

**Para volver a WebSocket:**
1. Quitar `mqtt_gateway`, `udp_gateway` y `mqtt_signature_key` del
   `.config.yaml` del español.
2. Regenerar el inglés con `generar-en.py --aplicar`.
3. Reiniciar los dos xiaozhi. La OTA deja de mandar el bloque `mqtt` y el
   robot vuelve a WebSocket en el siguiente arranque.
4. Valorar subir otra vez `PRE_BUFFER_COUNT` (apartado 2).

## 2. Colchón de audio (`PRE_BUFFER_COUNT`)

Lo define el parche `servidor/xiaozhi/parches/sendAudioHandle.py`.

- **Con WebSocket se subió de 2 a 8** (480 ms de voz por adelantado), para
  aguantar los cortes de WiFi.
- **Con MQTT + UDP, 8 era peor.** Esos 8 paquetes llegan de golpe y el robot,
  sin RAM interna, tira parte. En su registro por USB aparecía
  `MQTT: Received audio packet with wrong sequence: X, expected: Y`, y se
  perdieron 36 de unos 110 paquetes en una sola respuesta, uno de ellos un
  hueco de 8 seguidos al empezar.
- **Con 2** (desde las 21:40), el usuario lo oye «mucho mejor».
- **Si se vuelve a WebSocket:** probar otra vez con 8.

**Cómo medirlo:**
- **Lo que habla el robot (bajada):** capturar su registro por USB mientras
  habla (`/root/leer.py` en la torre) y contar los «wrong sequence». El número
  de paquetes perdidos de cada línea es `X - Y`.
- **El micrófono (subida):** contar los huecos en los números de secuencia de
  `docker logs mqtt-gateway`. A las 21:31 se perdían unos 45 de 1 519 (3 %).
  Con UDP, Whisper oye trozos cortados y a veces se inventa frases
  («¡Suscríbete!»).
- **La WiFi en reposo:** `ping -c 200 -i 0.05 192.168.1.46` desde la VM 102
  daba 0 % de pérdidas. Las pérdidas vienen de la RAM del robot, no del aire.

## 3. Modelo `stackchan-llm` (alias de `qwen3:4b-instruct`)

xiaozhi (`core/providers/llm/ollama/ollama.py`) mete `/no_think ` delante del
mensaje del usuario si el nombre del modelo empieza por `qwen3`. Como no copia
cada mensaje, el prefijo se queda en el historial. `qwen3:4b-instruct` no
piensa y no entiende esa orden, así que con frases cortas o mal transcritas
contestaba «No entiendo qué quieres decir con "/no_think …"».

Se usa un alias, que no ocupa más disco:

    docker exec ollama ollama cp qwen3:4b-instruct stackchan-llm

y en la configuración se pone `model_name: stackchan-llm`.

**Si se cambia a un modelo que sí piensa** (un `qwen3` híbrido), entonces el
`/no_think` sí sirve y conviene usar su nombre real.

## 4. Modo dormido (descartado; por si se retoma)

**Qué se pidió:** «apagar» y «encender» el robot desde la Cardputer. Pantalla
apagada, servos relajados, sin escuchar ni ver, y solo la radio ESP-NOW
encendida. El protocolo está en el documento `stackchan-silencio.md` del
proyecto, apartado 4.

**Qué se hizo:** el commit `b217e5e`, en `firmware/main/custom/home_plan.cpp`:
- `SCH1 DOR` duerme el robot y contesta `SCH1 OK DOR`.
- `SCH1 DES`, o tocar la pantalla, lo despierta.
- Las acciones se hacen en la tarea principal (`Application::Schedule`).
- Un temporizador de 1 s vuelve a apagar la escucha mientras duerme.

Firmware: `e2b619e3…`, con copia en `/mnt/datos/stackchan-fw/stack-chan-dormido.bin`.

**Por qué se quitó:** con ese firmware grabado, la voz volvió a ir a trozos.
Al grabar otra vez `48f5cd19`, mejoró. No se llegó a saber la causa: despierto,
ese código casi no hace nada. Sospechas:
- unos pocos KB menos de RAM interna, por el `#include <board.h>`, el código
  nuevo y el alta de la Cardputer como destino ESP-NOW;
- que coincidiera con el arranque en frío de la VM 102;
- o que fuera en realidad el colchón de 8 del apartado 2, que se arregló
  después.

**Para retomarlo:**
1. `git revert 17a26b4`, que vuelve a poner `b217e5e`.
2. Antes de grabarlo, medir la RAM interna libre con y sin el cambio (línea
   `SystemInfo: free sram … minimal sram …` del registro) y contar los
   «wrong sequence» con el colchón ya en 2.
3. Si la RAM baja, crear el temporizador y dar de alta el destino ESP-NOW solo
   al dormir, no al arrancar.
4. La tecla Z de `homelab-monitor` ya existe: la hizo la sesión del monitor y
   está en la SD desde las 21:30.

## 5. Otros cambios de esta tarde relacionados

- La VM 102 arranca sola con la torre (`onboot 1`). Tras arrancar, la primera
  respuesta tarda unos 30 s si nadie ha cargado el modelo.
- El robot está en la WiFi de 2,4 GHz del extensor del despacho. Su IP la
  sigue la tarea `stackchan-ip` de la torre (grupo `stackchan` del cortafuegos).
- Buffers de WiFi del robot: TX dinámicos (`99f036e`), 16 de RX y ventana BA
  de 6 (`8b5a47f`).
