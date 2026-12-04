# Robot voice with the home server: what was tried and why it is set up this way

Notes from 3 December 2026. They are here so you can roll back without
repeating mistakes: going back to WebSocket, picking up sleep mode again, or
changing the model.

## Current state (21:45)

- Robot firmware: `8b5a47f` (`stack-chan.bin` SHA-256 `48f5cd19…`). The code
  at `17a26b4` is identical.
- Transport: **MQTT + UDP**, through the gateways `mqtt-gateway` (Spanish,
  1883 and 8884/udp) and `mqtt-gateway-en` (English, 1884 and 8885/udp).
  Details in `servidor/xiaozhi/LEEME.md` and `servidor/mqtt-gateway/`.
- Server audio pre-buffer: `PRE_BUFFER_COUNT = 2` (the upstream default).
- Model: `qwen3:4b-instruct`, which xiaozhi uses under the name
  `stackchan-llm`.

**Update, 4 December (15:00):** same robot firmware. The server now tells the
robot that its speech is 24 kHz (patch `helloHandle.py`, section 6). With
this, the user reports it sounds "much better" again. A firmware change to
the network buffers was tried and reverted (section 7).

## 1. WebSocket vs MQTT + UDP

**With WebSocket (TCP)**, any audio that cannot be sent stays in the robot's
internal RAM, which is extremely tight: about 20 KB free at idle and
0.8–1 KB during a conversation. On a mediocre WiFi link this caused:
- `EspTcp: Send failed: errno=11` every few seconds;
- choppy speech;
- when booting straight into the assistant, the robot did not send the
  microphone.

**With MQTT + UDP**, as the xiaozhi cloud does, the robot keeps nothing: lost
packets are simply lost. This has been in use since 19:40.

**To go back to WebSocket:**
1. Remove `mqtt_gateway`, `udp_gateway` and `mqtt_signature_key` from the
   Spanish `.config.yaml`.
2. Regenerate the English config with `generar-en.py --aplicar`.
3. Restart both xiaozhi containers. The OTA reply then has no `mqtt` block,
   and the robot uses WebSocket from its next boot.
4. Consider raising `PRE_BUFFER_COUNT` again (section 2).

## 2. Audio pre-buffer (`PRE_BUFFER_COUNT`)

Set by the patch `servidor/xiaozhi/parches/sendAudioHandle.py`.

- **Raised from 2 to 8 with WebSocket** (480 ms of speech sent ahead) to ride
  out WiFi dropouts.
- **8 was worse with MQTT + UDP.** The 8 packets arrive in one burst, and the
  robot, short of internal RAM, drops some of them. Its USB log showed
  `MQTT: Received audio packet with wrong sequence: X, expected: Y`. In a
  single reply, 36 of about 110 packets were lost, including a gap of 8 in a
  row at the start of the reply.
- **With 2** (since 21:40), the user reports it sounds "much better".
- **If you go back to WebSocket**, try 8 again.

**How to measure it:**
- **Robot speech (downlink):** capture the robot's USB log while it speaks
  (`/root/leer.py` on the Proxmox host) and count the "wrong sequence" lines.
  Each line means `X - Y` lost packets.
- **Microphone (uplink):** count gaps in the sequence numbers in
  `docker logs mqtt-gateway`. At 21:31 about 45 of 1,519 packets were lost
  (3 %). Over UDP, Whisper then hears clipped audio and sometimes invents
  phrases ("¡Suscríbete!").
- **WiFi at idle:** `ping -c 200 -i 0.05 192.168.1.46` from VM 102 showed 0 %
  loss. The losses come from the robot's RAM, not from the radio link.

## 3. Model name `stackchan-llm` (alias of `qwen3:4b-instruct`)

xiaozhi (`core/providers/llm/ollama/ollama.py`) prepends `/no_think ` to the
user's message whenever the model name starts with `qwen3`. Because it does
not copy each message, the prefix stays in the conversation history.
`qwen3:4b-instruct` does not have a thinking mode and does not understand that
instruction. With short or badly transcribed phrases it replied "I don't
understand what you mean by '/no_think …'".

The fix is an alias, which takes no extra disk space:

    docker exec ollama ollama cp qwen3:4b-instruct stackchan-llm

and `model_name: stackchan-llm` in the config.

**If you switch to a model that does think** (a hybrid `qwen3`), `/no_think`
is useful there, so use its real name.

## 4. Sleep mode (dropped; notes in case it is picked up again)

**What was asked for:** "switching the robot off and on" from the Cardputer.
Screen off, servos relaxed, not listening or seeing, with only the ESP-NOW
radio still on. The protocol is in section 4 of `stackchan-silencio.md` in
the project docs.

**What was built:** commit `b217e5e`, in `firmware/main/custom/home_plan.cpp`:
- `SCH1 DOR` puts the robot to sleep and replies `SCH1 OK DOR`.
- `SCH1 DES`, or touching the screen, wakes it up.
- All actions run on the main task (`Application::Schedule`).
- While asleep, a 1 s timer turns listening off again.

Firmware `e2b619e3…`, with a copy at
`/mnt/datos/stackchan-fw/stack-chan-dormido.bin`.

**Why it was removed:** with that firmware flashed, the speech became choppy
again. After flashing `48f5cd19` again it improved. The cause was never
found: while awake, that code does almost nothing. Suspects:
- a few KB less internal RAM, from the `#include <board.h>`, the new code, and
  registering the Cardputer as an ESP-NOW peer;
- it coinciding with VM 102's cold start;
- or the 8-packet pre-buffer from section 2, which was fixed afterwards.

**To pick it up again:**
1. `git revert 17a26b4`, which brings `b217e5e` back.
2. Before flashing, measure free internal RAM with and without the change
   (the log line `SystemInfo: free sram … minimal sram …`), and count the
   "wrong sequence" lines with the pre-buffer already at 2.
3. If RAM drops, create the timer and register the ESP-NOW peer only when
   going to sleep, not at boot.
4. The Z key in `homelab-monitor` already exists. The monitor session added
   it, and it has been on the SD card since 21:30.

## 5. Other related changes made that afternoon

- VM 102 starts with the Proxmox host (`onboot 1`). After a boot, the first
  reply takes about 30 s unless something has already loaded the model.
- The robot is on the 2.4 GHz WiFi of the office extender. Its IP is tracked
  by the `stackchan-ip` task on the host (firewall IP set `stackchan`).
- Robot WiFi buffers: dynamic TX buffers (`99f036e`), 16 RX buffers and a BA
  window of 6 (`8b5a47f`).

## 6. Speech sample rate: tell the robot the truth (24 kHz)

Set by the patch `servidor/xiaozhi/parches/helloHandle.py` (4 December).

- xiaozhi-server already encodes its speech at **24 kHz** (`xiaozhi.audio_params.sample_rate`
  in its default `config.yaml`; the log line is `配置输出音频采样率为: 24000`).
- But when the robot says hello, `core/handle/helloHandle.py` copies the
  robot's own `audio_params` into the reply. The robot records at 16 kHz, so
  the server answered **16 kHz**.
- The robot believed it: it decoded the Opus speech at 16 kHz (losing the
  treble) and then resampled it to 24 kHz for its speaker. Its log said
  `Server sample rate 16000 does not match device output 24000, resampling`.
  That costs CPU and internal RAM at the worst moment, while it speaks.
- The patch keeps the robot's format but replies with the server's real rate:
  `conn.welcome_msg["audio_params"] = {**audio_params, "sample_rate": conn.sample_rate}`.
  Uplink (microphone) audio is not affected: the server decodes it at 16 kHz
  with fixed decoders.
- **To roll back:** remove the `helloHandle.py` mount from both xiaozhi
  services in `compose.yaml` (backup `compose.yaml.antes-24k` on VM 102) and
  run `docker compose up -d xiaozhi xiaozhi-en`.

## 7. Choppy speech on 4 December: what did not help

Symptom: gaps between words, worst during long answers. The robot's USB log
showed bursts of losses about 8 s into speech (for example 27 packets in 10
gaps within 3 s). WiFi at idle lost nothing.

- **Server "burst" patch (reverted).** Hypothesis: when the server falls
  behind, xiaozhi's rate controller (`core/utils/audioRateController.py`)
  catches up by sending a burst. The patch moved the schedule forward instead
  of bursting and logged when it did. The log never fired, so the hypothesis
  was wrong; it was removed. The script is `/root/parche_rafaga.py` on the
  Proxmox host.
- **Power.** Not the cause: still choppy on a wall charger. WiFi power save
  was already off (`CONFIG_STACKCHAN_HOME_WIFI_SIN_AHORRO`).
- **Network buffers in firmware (reverted).** Tried in `sdkconfig.defaults`:
  `CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP=y`, `CONFIG_LWIP_UDP_RECVMBOX_SIZE=32`
  (default 6) and `CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=32`. The robot
  joined WiFi but hung in `activating`: it never sent a packet to the server.
  The likely culprit is the WiFi/lwIP-in-PSRAM option. Flashed back the
  previous firmware (copy in `/mnt/datos/stackchan-fw/backup/firmware-antes-udp32/`;
  the failed build is in `.../firmware-udp32-fallido/`).
  **If you try again**, change only `CONFIG_LWIP_UDP_RECVMBOX_SIZE` (it costs
  a few hundred bytes of internal RAM). Remember that `sdkconfig` is not in
  git and keeps old values, including the deprecated aliases
  (`CONFIG_UDP_RECVMBOX_SIZE`): delete them so the defaults take effect, then
  check `build/config/sdkconfig.h`.
- **Moving the decode queue to PSRAM** would not help: the "wrong sequence"
  errors mean packets never reached that queue (20 packets, 1.2 s, never full
  with a pre-buffer of 2).
