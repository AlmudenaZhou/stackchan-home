/*
 * stackchan-home: avisos de ejercicio y resumen del día desde el servidor de casa.
 *
 * Lee dos ficheros JSON que sirve nginx en la red local:
 *   avisos.json  -> {"fecha":"AAAA-MM-DD","avisos":[{"hora":"HH:MM","tipo":"estirar","texto":"..."}]}
 *   resumen.json -> {"fecha":"AAAA-MM-DD","texto":"..."}
 *
 * Solo funciona en el modo de IA (xiaozhi). Todo se apaga con
 * CONFIG_STACKCHAN_HOME_ENABLE en menuconfig.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

namespace home {

// Arranca la tarea de fondo. Se llama una vez desde Hal::startXiaozhi().
void start();

}  // namespace home
