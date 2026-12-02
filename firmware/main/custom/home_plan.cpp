/*
 * stackchan-home: avisos de ejercicio y resumen del día.
 *
 * Funcionamiento:
 *  - Una tarea de FreeRTOS propia (no bloquea la del avatar) descarga cada
 *    CONFIG_STACKCHAN_HOME_FETCH_MINUTES minutos avisos.json y resumen.json
 *    del servidor de casa.
 *  - La hora la da el servidor (/hora); cada 20 s mira la hora local y dispara los avisos que tocan: tarjeta en
 *    la cara, sonido y, si está activado, voz del asistente.
 *  - El resumen del día se pide por voz al asistente (herramienta MCP
 *    self.robot.resumen_del_dia): se muestra y se lee en local; a la nube solo
 *    va la petición, nunca el texto.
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
#include <mcp_server.h>

#include <esp_http_client.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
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

// Hora propia: la da el servidor de casa (/hora) y se cuenta con el temporizador
// monotónico del chip. El reloj del sistema no sirve: el firmware de fábrica lo
// mueve (le suma el desfase horario de su servidor al arrancar el asistente y
// luego lo corrige por SNTP), y con eso las fechas salían de otro día.
static std::atomic<int64_t> _utc_base{0};      // segundos UTC en el momento de la base
static std::atomic<int64_t> _mono_base_us{0};  // esp_timer_get_time() en ese momento
static uint32_t _press_tick  = 0;

/* -------------------------------------------------------------------------- */
/*                                   Utilidades                               */
/* -------------------------------------------------------------------------- */

static bool hora_valida()
{
    return _utc_base.load() > 1735689600;  // ya tenemos hora del servidor (posterior a 2025)
}

static int64_t ahora_utc()
{
    return _utc_base.load() + (esp_timer_get_time() - _mono_base_us.load()) / 1000000;
}

// Días desde 1970-01-01 para una fecha civil (algoritmo de H. Hinnant).
static int64_t dias_desde_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<int64_t>(doe) - 719468;
}

// Desfase con UTC en segundos. Hora de Europa central: +1, y +2 entre el último
// domingo de marzo y el último de octubre (cambio a la 01:00 UTC).
static int64_t desfase(int64_t utc)
{
    int64_t off = CONFIG_STACKCHAN_HOME_UTC_OFFSET_MIN * 60;
#if CONFIG_STACKCHAN_HOME_HORARIO_VERANO_UE
    time_t t = static_cast<time_t>(utc);
    struct tm g;
    gmtime_r(&t, &g);
    int y              = g.tm_year + 1900;
    int dmarzo         = 31 - ((5 * y / 4 + 4) % 7);
    int doctubre       = 31 - ((5 * y / 4 + 1) % 7);
    int64_t inicio     = dias_desde_civil(y, 3, dmarzo) * 86400 + 3600;
    int64_t fin        = dias_desde_civil(y, 10, doctubre) * 86400 + 3600;
    if (utc >= inicio && utc < fin) off += 3600;
#endif
    return off;
}

// Hora local desglosada, sin usar la zona horaria global del firmware.
static struct tm ahora_local()
{
    int64_t utc = ahora_utc();
    time_t t    = static_cast<time_t>(utc + desfase(utc));
    struct tm l;
    gmtime_r(&t, &l);
    return l;
}

static std::string hoy()
{
    struct tm t = ahora_local();
    char buf[16];
    strftime(buf, sizeof(buf), "%Y-%m-%d", &t);
    return buf;
}

static int minuto_actual()
{
    struct tm t = ahora_local();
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
static bool http_get(const std::string& url, std::string& out, size_t maxBody = kMaxBody)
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
        if (status == 200 && len < static_cast<int64_t>(maxBody)) {
            out.clear();
            char buf[512];
            int r = 0;
            while ((r = esp_http_client_read(c, buf, sizeof(buf))) > 0) {
                out.append(buf, r);
                if (out.size() > maxBody) {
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

// Pide la hora al servidor de casa (nginx devuelve $msec: segundos UTC con
// decimales) y la toma como base. Se repite en cada descarga.
static void sincronizar_hora()
{
    std::string body;
    int64_t antes = esp_timer_get_time();
    if (!http_get(std::string(CONFIG_STACKCHAN_HOME_BASE_URL) + "/hora", body)) return;
    int64_t despues = esp_timer_get_time();
    double seg      = strtod(body.c_str(), nullptr);
    if (seg < 1735689600.0) {
        mclog::tagWarn(_tag, "hora del servidor no válida: {}", body);
        return;
    }
    _utc_base     = static_cast<int64_t>(seg);
    _mono_base_us = antes + (despues - antes) / 2;
    mclog::tagInfo(_tag, "hora del servidor: {} (hoy {} {:02}:{:02})", _utc_base.load(), hoy(),
                   minuto_actual() / 60, minuto_actual() % 60);
}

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
    struct tm t = ahora_local();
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

// Identificador del audio de un texto: FNV-1a de 64 bits en hexadecimal. El
// contenedor de Piper (servidor/piper/voz.py) calcula exactamente lo mismo.
static std::string id_audio(const std::string& texto)
{
    uint64_t h = 0xcbf29ce484222325ULL;
    for (unsigned char c : texto) {
        h ^= c;
        h *= 0x100000001b3ULL;
    }
    char buf[17];
    snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return buf;
}

// Voz local: descarga el audio que Piper generó en la torre y lo reproduce.
// Devuelve false si todavía no existe (se usa entonces la otra vía, si la hay).
static bool decir_local(const std::string& texto)
{
#if CONFIG_STACKCHAN_HOME_VOZ_LOCAL
    std::string ogg;
    std::string url = std::string(CONFIG_STACKCHAN_HOME_BASE_URL) + "/audio/" + id_audio(texto) + ".ogg";
    if (!http_get(url, ogg, 600 * 1024)) return false;
    mclog::tagInfo(_tag, "voz local: {} bytes", ogg.size());
    hal_bridge::app_play_sound(ogg);  // copia los datos: se puede liberar al volver
    return true;
#else
    return false;
#endif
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
    if (decir_local(a.texto)) return;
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
    // Si se pidió por voz, el asistente contesta primero («aquí lo tienes»):
    // espera a que acabe (como mucho 15 s) para no hablar a la vez.
    vTaskDelay(pdMS_TO_TICKS(1500));
    for (int i = 0; i < 30 && !hal_bridge::is_xiaozhi_idle(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    if (decir_local(texto)) return;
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

        if (!hal_bridge::is_xiaozhi_ready()) continue;

        uint32_t ahora_ms = GetHAL().millis();
        if (!hora_valida()) {
            // Sin hora todavía: reintenta cada 30 s.
            static uint32_t ultimo_intento = 0;
            if (ultimo_intento == 0 || ahora_ms - ultimo_intento > 30 * 1000) {
                ultimo_intento = ahora_ms;
                sincronizar_hora();
            }
            if (!hora_valida()) continue;
            primera = true;
        }

        if (primera || ahora_ms - ultima_descarga > CONFIG_STACKCHAN_HOME_FETCH_MINUTES * 60u * 1000u) {
            sincronizar_hora();
            std::string dia = hoy();
            cargar_avisos(dia);
            cargar_resumen(dia);
            ultima_descarga = ahora_ms;
            primera         = false;
        }

        if (_pedir_resumen.exchange(false)) {
            // Como mucho un resumen cada 30 s, por si el sensor da falsos toques.
            static uint32_t ultimo_resumen = 0;
            if (ultimo_resumen == 0 || ahora_ms - ultimo_resumen > 30 * 1000) {
                ultimo_resumen = ahora_ms;
                mostrar_resumen();
            }
        }

        static uint32_t ultima_revision = 0;
        if (ahora_ms - ultima_revision > 20 * 1000) {
            ultima_revision = ahora_ms;
            revisar_avisos();
        }
    }
}

// Mano apoyada en la cabeza entre 1,5 y 5 s = pedir el resumen. El firmware
// marca casi siempre un «deslizamiento» al apoyar la mano (los tres sensores se
// van tapando), así que no se tiene en cuenta; lo que separa la mano apoyada de
// una caricia (más corta) o de un falso toque del sensor (muy corto) es la duración.
[[maybe_unused]] static void on_head_gesture(HeadPetGesture g)
{
    switch (g) {
        case HeadPetGesture::Press:
            _press_tick = GetHAL().millis();
            break;
        case HeadPetGesture::Release: {
            uint32_t dur = GetHAL().millis() - _press_tick;
            if (dur >= 1500 && dur <= 5000) {
                _pedir_resumen = true;
            }
            break;
        }
        default:
            break;
    }
}

void start()
{
    static bool iniciado = false;
    if (iniciado) return;
    iniciado = true;

    _mutex = xSemaphoreCreateMutex();
#if CONFIG_STACKCHAN_HOME_RESUMEN_TOQUE
    GetHAL().onHeadPetGesture.connect(on_head_gesture);
#endif

    // Herramienta MCP: el asistente la llama cuando pides el resumen por voz.
    // El texto del resumen NO se le devuelve: el robot lo muestra y lo lee en
    // local, y a la nube solo vuelve una confirmación.
    McpServer::GetInstance().AddTool(
        "self.robot.resumen_del_dia",
        "Muestra en la pantalla del robot y lee en voz alta el resumen del día del usuario (agenda, "
        "reuniones, tareas). Úsala cuando el usuario pida su resumen, su agenda o qué tiene hoy. El "
        "contenido es privado y no se te devuelve: no lo inventes ni lo resumas; contesta solo con una "
        "frase muy corta, por ejemplo «Aquí lo tienes».",
        std::vector<Property>{}, [](const PropertyList&) -> ReturnValue {
            _pedir_resumen = true;
            return std::string("Hecho: el robot ya lo está mostrando y leyendo. Responde solo «Aquí lo tienes».");
        });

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
