/*
 * stackchan-home: avisos de ejercicio y resumen del día.
 *
 * Funcionamiento:
 *  - Una tarea de FreeRTOS propia (no bloquea la del avatar) descarga cada
 *    CONFIG_STACKCHAN_HOME_FETCH_MINUTES minutos avisos.json y resumen.json
 *    del servidor de casa.
 *  - Cada 20 s mira la hora local y dispara los avisos que tocan: tarjeta en
 *    la cara, sonido y, si está activado, voz del asistente.
 *  - Un toque corto en la cabeza (sin deslizar) muestra el resumen del día.
 *  - Si no hay avisos.json de hoy, usa avisos por defecto (levantarse una vez
 *    por hora dentro del horario de trabajo).
 *
 * Nada de esto toca los servos ni las funciones de fábrica.
 *
 * SPDX-License-Identifier: MIT
 */
#include "home_plan.h"
#include "sdkconfig.h"

#if CONFIG_STACKCHAN_HOME_ENABLE

#include "home_views.hpp"
#include <hal/hal.h>
#include <hal/board/hal_bridge.h>
#include <stackchan/stackchan.h>
#include <assets/assets.h>
#include <mooncake_log.h>
#include <ArduinoJson.h>
#include <application.h>

#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstdio>
#include <ctime>
#include <string>
#include <vector>

namespace home {

static const std::string_view _tag = "Home";

// Tamaño máximo aceptado de cada JSON. Lo que pase de aquí se descarta.
static constexpr size_t kMaxBody = 16 * 1024;
// Un aviso solo se dispara si su hora pasó hace menos de esto (así, al
// encender el robot a media mañana no suelta todos los avisos atrasados).
static constexpr int kMargenMin = 10;

struct Aviso {
    int minuto = 0;  // minutos desde las 00:00
    std::string tipo;
    std::string texto;
    bool hecho = false;
};

struct Estado {
    std::string fechaAvisos;  // "AAAA-MM-DD" del avisos.json cargado ("" si no hay)
    std::vector<Aviso> avisos;
    std::string fechaPorDefecto;  // día para el que se generaron los avisos por defecto
    std::vector<Aviso> porDefecto;
    std::string fechaResumen;
    std::string textoResumen;
};

static Estado _estado;
static SemaphoreHandle_t _mutex = nullptr;
static std::atomic<bool> _pedir_resumen{false};
static uint32_t _press_tick  = 0;
static bool _hubo_deslizar   = false;

/* -------------------------------------------------------------------------- */
/*                                   Utilidades                               */
/* -------------------------------------------------------------------------- */

static bool hora_valida()
{
    return time(nullptr) > 1735689600;  // posterior a 2025-01-01: el reloj ya está en hora
}

static std::string hoy()
{
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    char buf[16];
    strftime(buf, sizeof(buf), "%Y-%m-%d", &t);
    return buf;
}

static int minuto_actual()
{
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    return t.tm_hour * 60 + t.tm_min;
}

static bool parse_hora(const char* s, int& minuto)
{
    int h = -1, m = -1;
    if (!s || sscanf(s, "%d:%d", &h, &m) != 2) return false;
    if (h < 0 || h > 23 || m < 0 || m > 59) return false;
    minuto = h * 60 + m;
    return true;
}

// Descarga una URL a 'out'. Solo acepta 200 y cuerpos menores de kMaxBody.
static bool http_get(const std::string& url, std::string& out)
{
    esp_http_client_config_t cfg{};
    cfg.url                   = url.c_str();
    cfg.timeout_ms            = 5000;
    cfg.disable_auto_redirect = true;

    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return false;

    bool ok = false;
    if (esp_http_client_open(c, 0) == ESP_OK) {
        int64_t len = esp_http_client_fetch_headers(c);
        int status  = esp_http_client_get_status_code(c);
        if (status == 200 && len < static_cast<int64_t>(kMaxBody)) {
            out.clear();
            char buf[512];
            int r = 0;
            while ((r = esp_http_client_read(c, buf, sizeof(buf))) > 0) {
                out.append(buf, r);
                if (out.size() > kMaxBody) {
                    out.clear();
                    r = -1;
                    break;
                }
            }
            ok = (r == 0) && !out.empty();
        } else if (status != 200) {
            mclog::tagWarn(_tag, "GET {} -> HTTP {}", url, status);
        }
    } else {
        mclog::tagWarn(_tag, "GET {} -> sin conexión", url);
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    return ok;
}

/* -------------------------------------------------------------------------- */
/*                                  Descargas                                 */
/* -------------------------------------------------------------------------- */

static void cargar_avisos(const std::string& dia)
{
    std::string body;
    if (!http_get(std::string(CONFIG_STACKCHAN_HOME_BASE_URL) + "/avisos.json", body)) return;

    JsonDocument doc;
    if (deserializeJson(doc, body)) {
        mclog::tagWarn(_tag, "avisos.json no es JSON válido");
        return;
    }
    const char* fecha = doc["fecha"] | "";
    if (dia != fecha) {
        mclog::tagInfo(_tag, "avisos.json es de {}, hoy es {}: se ignora", fecha, dia);
        return;
    }

    std::vector<Aviso> nuevos;
    for (JsonObject a : doc["avisos"].as<JsonArray>()) {
        Aviso av;
        const char* texto = a["texto"] | "";
        if (!parse_hora(a["hora"] | "", av.minuto) || texto[0] == '\0') continue;
        av.tipo  = a["tipo"] | "aviso";
        av.texto = texto;
        if (av.texto.size() > 300) av.texto.resize(300);
        nuevos.push_back(std::move(av));
        if (nuevos.size() >= 48) break;
    }

    xSemaphoreTake(_mutex, portMAX_DELAY);
    // Conserva qué avisos ya se dieron si el fichero se vuelve a descargar igual.
    if (_estado.fechaAvisos == dia) {
        for (auto& n : nuevos) {
            for (auto& v : _estado.avisos) {
                if (v.hecho && v.minuto == n.minuto && v.texto == n.texto) n.hecho = true;
            }
        }
    }
    _estado.fechaAvisos = dia;
    _estado.avisos      = std::move(nuevos);
    xSemaphoreGive(_mutex);
    mclog::tagInfo(_tag, "avisos de hoy cargados: {}", _estado.avisos.size());
}

static void cargar_resumen(const std::string& dia)
{
    std::string body;
    if (!http_get(std::string(CONFIG_STACKCHAN_HOME_BASE_URL) + "/resumen.json", body)) return;

    JsonDocument doc;
    if (deserializeJson(doc, body)) {
        mclog::tagWarn(_tag, "resumen.json no es JSON válido");
        return;
    }
    const char* fecha = doc["fecha"] | "";
    const char* texto = doc["texto"] | "";
    if (dia != fecha || texto[0] == '\0') return;

    xSemaphoreTake(_mutex, portMAX_DELAY);
    _estado.fechaResumen = dia;
    _estado.textoResumen = texto;
    if (_estado.textoResumen.size() > 2000) _estado.textoResumen.resize(2000);
    xSemaphoreGive(_mutex);
    mclog::tagInfo(_tag, "resumen de hoy cargado");
}

static bool es_laborable()
{
    time_t now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    return t.tm_wday >= 1 && t.tm_wday <= 5;  // lunes a viernes
}

static void generar_por_defecto(const std::string& dia)
{
    if (_estado.fechaPorDefecto == dia) return;
    _estado.porDefecto.clear();
    _estado.fechaPorDefecto = dia;
    if (!es_laborable()) return;  // fines de semana, sin avisos por defecto
    for (int h = CONFIG_STACKCHAN_HOME_JORNADA_INICIO; h < CONFIG_STACKCHAN_HOME_JORNADA_FIN; ++h) {
        Aviso a;
        a.minuto = h * 60 + 55;
        a.tipo   = "levantarse";
        a.texto  = "Llevas un rato sentada. Levántate y estira un momento.";
        _estado.porDefecto.push_back(std::move(a));
    }
}

/* -------------------------------------------------------------------------- */
/*                                  Salidas                                   */
/* -------------------------------------------------------------------------- */

static void mostrar(std::string_view titulo, std::string_view texto, uint32_t colorBg, uint32_t colorTexto,
                    uint32_t autoCloseMs)
{
    LvglLockGuard lock;
    auto& avatar = GetStackChan().avatar();
    avatar.addDecorator(std::make_unique<CardView>(titulo, texto, colorBg, colorTexto, autoCloseMs));
}

// Pide al asistente de fábrica que lo diga en voz alta. El texto pasa por su
// servidor en la nube: no usar para nada privado.
static void decir_por_asistente(const std::string& texto)
{
    std::string orden = "Di en voz alta exactamente esta frase, sin añadir nada más: ";
    orden += texto;
    Application::GetInstance().WakeWordInvoke(orden);
}

static void disparar_aviso(const Aviso& a)
{
    mclog::tagInfo(_tag, "aviso {}: {}", a.tipo, a.texto);
    mostrar("¡Toca moverse!", a.texto, 0xFFDF9A, 0x47330A, 5 * 60 * 1000);
    hal_bridge::app_play_sound(OGG_NEW_NOTIFICATION);
#if CONFIG_STACKCHAN_HOME_VOZ_AVISOS
    vTaskDelay(pdMS_TO_TICKS(1500));  // que termine el sonido antes de hablar
    decir_por_asistente(a.texto);
#endif
}

static void mostrar_resumen()
{
    std::string dia = hoy();
    std::string texto;
    bool hay = false;

    xSemaphoreTake(_mutex, portMAX_DELAY);
    if (_estado.fechaResumen == dia && !_estado.textoResumen.empty()) {
        texto = _estado.textoResumen;
        hay   = true;
    }
    xSemaphoreGive(_mutex);

    if (!hay) {
        mostrar("Resumen del día", "Todavía no hay resumen de hoy.", 0xDDE7F5, 0x1F2A44, 15 * 1000);
        return;
    }
    mostrar("Resumen del día", texto, 0xDDE7F5, 0x1F2A44, 0);
#if CONFIG_STACKCHAN_HOME_VOZ_RESUMEN
    decir_por_asistente(texto);
#endif
}

/* -------------------------------------------------------------------------- */
/*                                   Tarea                                    */
/* -------------------------------------------------------------------------- */

static void revisar_avisos()
{
    std::string dia = hoy();
    int ahora       = minuto_actual();
    std::vector<Aviso> toca;

    xSemaphoreTake(_mutex, portMAX_DELAY);
    std::vector<Aviso>* lista = nullptr;
    if (_estado.fechaAvisos == dia) {
        lista = &_estado.avisos;
    } else {
        generar_por_defecto(dia);
        lista = &_estado.porDefecto;
    }
    for (auto& a : *lista) {
        if (!a.hecho && ahora >= a.minuto && ahora - a.minuto <= kMargenMin) {
            a.hecho = true;
            toca.push_back(a);
        } else if (!a.hecho && ahora - a.minuto > kMargenMin) {
            a.hecho = true;  // pasado hace demasiado: no se dice
        }
    }
    xSemaphoreGive(_mutex);

    for (auto& a : toca) {
        disparar_aviso(a);
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

static void tarea(void*)
{
    mclog::tagInfo(_tag, "tarea iniciada, servidor {}", CONFIG_STACKCHAN_HOME_BASE_URL);

    uint32_t ultima_descarga = 0;
    bool primera             = true;

    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));

        if (!hal_bridge::is_xiaozhi_ready() || !hora_valida()) continue;

        uint32_t ahora_ms = GetHAL().millis();
        if (primera || ahora_ms - ultima_descarga > CONFIG_STACKCHAN_HOME_FETCH_MINUTES * 60u * 1000u) {
            std::string dia = hoy();
            cargar_avisos(dia);
            cargar_resumen(dia);
            ultima_descarga = ahora_ms;
            primera         = false;
        }

        if (_pedir_resumen.exchange(false)) {
            mostrar_resumen();
        }

        static uint32_t ultima_revision = 0;
        if (ahora_ms - ultima_revision > 20 * 1000) {
            ultima_revision = ahora_ms;
            revisar_avisos();
        }
    }
}

// Toque corto en la cabeza (pulsar y soltar en menos de 0,7 s sin deslizar)
// = pedir el resumen. Las caricias (deslizar) siguen siendo del firmware.
static void on_head_gesture(HeadPetGesture g)
{
    switch (g) {
        case HeadPetGesture::Press:
            _press_tick    = GetHAL().millis();
            _hubo_deslizar = false;
            break;
        case HeadPetGesture::SwipeForward:
        case HeadPetGesture::SwipeBackward:
            _hubo_deslizar = true;
            break;
        case HeadPetGesture::Release:
            if (!_hubo_deslizar && GetHAL().millis() - _press_tick < 700) {
                _pedir_resumen = true;
            }
            break;
        default:
            break;
    }
}

void start()
{
    static bool iniciado = false;
    if (iniciado) return;
    iniciado = true;

    if (sizeof(CONFIG_STACKCHAN_HOME_TZ) > 1) {
        setenv("TZ", CONFIG_STACKCHAN_HOME_TZ, 1);
        tzset();
    }

    _mutex = xSemaphoreCreateMutex();
    GetHAL().onHeadPetGesture.connect(on_head_gesture);

    // Pila en PSRAM, como las tareas del propio firmware; prioridad baja.
    xTaskCreatePinnedToCoreWithCaps(tarea, "home", 8 * 1024, nullptr, 2, nullptr, 1, MALLOC_CAP_SPIRAM);
}

}  // namespace home

#else  // CONFIG_STACKCHAN_HOME_ENABLE

namespace home {
void start()
{
}
}  // namespace home

#endif
