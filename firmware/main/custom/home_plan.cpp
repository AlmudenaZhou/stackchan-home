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
 *  - Modo silencio (avisos solo en pantalla, sin sonido ni voz): campo "modo" de
 *    cada aviso, franjas "silencio" de avisos.json y la tecla M de la Cardputer
 *    (homelab-monitor) por ESP-NOW, protocolo SCH1. Ver claude/stackchan-silencio.md.
 *
 * Nada de esto toca los servos ni las funciones de fábrica.
 *
 * SPDX-License-Identifier: MIT
 */
#include "home_plan.h"
#include "sdkconfig.h"

#if CONFIG_STACKCHAN_HOME_ENABLE

#include "home_views.hpp"
#include "servidor_ia.h"
#include <esp_system.h>
#include <atomic>
#include <hal/hal.h>
#include <hal/board/hal_bridge.h>
#include <stackchan/stackchan.h>
#include <assets/assets.h>
#include <mooncake_log.h>
#include <ArduinoJson.h>
#include <application.h>
#include <mcp_server.h>
#include <esp_now.h>
#include <esp_heap_caps.h>
#include <esp_wifi.h>
#include <freertos/queue.h>
#include <algorithm>
#include <cstring>

#include <esp_http_client.h>
#include <esp_timer.h>
#include <esp_random.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>
#include <functional>
#include <mutex>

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
    bool soloPantalla = false;  // "modo": "pantalla": solo la tarjeta, sin sonido ni voz
};

struct Estado {
    std::string fechaAvisos;  // "AAAA-MM-DD" del avisos.json cargado ("" si no hay)
    std::vector<Aviso> avisos;
    std::string fechaPorDefecto;  // día para el que se generaron los avisos por defecto
    std::vector<Aviso> porDefecto;
    std::string fechaResumen;
    std::string textoResumen;
    std::vector<std::pair<int, int>> silencio;  // franjas [desde, hasta) en minutos, de avisos.json
    bool avisosPropios = true;  // avisos.json trae "avisos" (si no, valen los de por defecto)
};

static Estado _estado;
static bool silencio_manual();
static int dia_num();
static int fin_franja_actual();
static bool en_silencio();
// Tecla M dentro de una franja: la franja queda anulada hasta su fin (solo esa).
// Día como AAAAMMDD y minuto de fin; -1 = sin anular. Solo en memoria.
static std::atomic<int> _voz_forzada_dia{0};
static std::atomic<int> _voz_forzada_hasta{-1};
static std::atomic<bool> _fin_reunion_ya{false};  // adelantar el aviso de fin de reunión
static SemaphoreHandle_t _mutex = nullptr;
static std::atomic<bool> _pedir_resumen{false};
// Botones de la tarjeta de aviso: «Cancelar» corta la voz, y cada respuesta
// (hecho, cancelado, sin_respuesta) se apunta con un GET a /registro/... del nginx.
static std::atomic<bool> _voz_cortada{false};
static std::mutex _registros_mutex;
static std::vector<std::string> _registros;

// Hora propia: la da el servidor de casa (/hora) y se cuenta con el temporizador
// monotónico del chip. El reloj del sistema no sirve: el firmware de fábrica lo
// mueve (le suma el desfase horario de su servidor al arrancar el asistente y
// luego lo corrige por SNTP), y con eso las fechas salían de otro día.
static std::atomic<int64_t> _utc_base{0};      // segundos UTC en el momento de la base
static std::atomic<int64_t> _mono_base_us{0};  // esp_timer_get_time() en ese momento
static uint32_t _press_tick  = 0;

// Silencio manual (tecla M de la Cardputer). Fin en esp_timer_get_time(); 0 = sin silencio.
// Solo en memoria: si el robot se reinicia, vuelve a tener voz.
static std::atomic<int64_t> _silencio_fin_us{0};
// Con hora válida, la tecla M silencia 60 minutos, alargados hasta el final de las
// reuniones (franjas) que estén en curso o empiecen en ese rato, encadenadas. Se guarda
// el día (AAAAMMDD) y el minuto de fin (hora de Madrid, como mucho 24:00). Sin hora
// válida se usa _silencio_fin_us (60 min), que no depende del reloj.
static std::atomic<int> _silencio_dia{0};
static std::atomic<int> _silencio_hasta_min{-1};
static std::atomic<bool> _silencio_visible{false};  // lo que debe enseñar el indicador
static std::atomic<bool> _indicador_vivo{false};    // el indicador está en pantalla

// Límites de texto, en caracteres (no en bytes). servidor/piper/voz.py corta igual
// (MAX_CARACTERES_AVISO y MAX_CARACTERES_RESUMEN): si no coinciden, el robot pide un
// audio con otro identificador y no lo encuentra.
static constexpr size_t kMaxCaracteresAviso   = 300;
static constexpr size_t kMaxCaracteresResumen = 2000;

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

// Deja como mucho 'max' caracteres (puntos de código UTF-8), sin partir ninguno.
// Igual que t[:max] en Python.
static void recortar_caracteres(std::string& s, size_t max)
{
    size_t n = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if ((static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {  // empieza un carácter
            if (n == max) {
                s.resize(i);
                return;
            }
            ++n;
        }
    }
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
        recortar_caracteres(av.texto, kMaxCaracteresAviso);
        const char* modo = a["modo"] | "voz";
        av.soloPantalla  = std::strcmp(modo, "pantalla") == 0;
        nuevos.push_back(std::move(av));
        if (nuevos.size() >= 48) break;
    }

    // Franjas de silencio: [desde, hasta) en hora de Madrid; "24:00" vale como fin del día.
    std::vector<std::pair<int, int>> franjas;
    for (JsonObject f : doc["silencio"].as<JsonArray>()) {
        int desde = 0, hasta = 0;
        const char* h = f["hasta"] | "";
        if (!parse_hora(f["desde"] | "", desde)) continue;
        if (std::strcmp(h, "24:00") == 0) {
            hasta = 24 * 60;
        } else if (!parse_hora(h, hasta)) {
            continue;
        }
        if (hasta <= desde) continue;  // no se admiten franjas que crucen la medianoche
        franjas.emplace_back(desde, hasta);
        if (franjas.size() >= 24) break;
    }
    const bool propios = doc["avisos"].is<JsonArray>();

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
    _estado.avisos        = std::move(nuevos);
    _estado.silencio      = std::move(franjas);
    _estado.avisosPropios = propios;
    xSemaphoreGive(_mutex);
    mclog::tagInfo(_tag, "avisos de hoy cargados: {}{}, franjas de silencio: {}", _estado.avisos.size(),
                   propios ? "" : " (sin lista propia: los de por defecto)", _estado.silencio.size());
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
    recortar_caracteres(_estado.textoResumen, kMaxCaracteresResumen);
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
                    uint32_t autoCloseMs, std::function<void(int)> alAccion = nullptr)
{
    LvglLockGuard lock;
    auto& avatar = GetStackChan().avatar();
    avatar.addDecorator(std::make_unique<CardView>(titulo, texto, colorBg, colorTexto, autoCloseMs, std::move(alAccion)));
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
    if (_voz_cortada.load()) return true;  // «Cancelar» mientras se descargaba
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

// soloPantalla: por el campo "modo", por una franja de silencio o por la tecla M.
static void disparar_aviso(const Aviso& a, bool soloPantalla)
{
    mclog::tagInfo(_tag, "aviso {}{}: {}", a.tipo, soloPantalla ? " (solo pantalla)" : "", a.texto);
    _voz_cortada = false;
    char hora[16];
    snprintf(hora, sizeof(hora), "%02d:%02d", (a.minuto / 60) % 24, a.minuto % 60);
    const std::string ruta = "/registro/@/" + hoy() + "/" + hora + "/" + id_audio(a.texto);
    mostrar("¡Toca moverse!", a.texto, 0xFFDF9A, 0x47330A, 5 * 60 * 1000, [ruta](int accion) {
        static const char* const kAcciones[] = {"hecho", "cancelado", "sin_respuesta"};
        if (accion < 0 || accion > 2) return;
        if (accion == 1) {
            _voz_cortada = true;
            Application::GetInstance().Schedule([]() { Application::GetInstance().GetAudioService().ResetDecoder(); });
        }
        std::string r = ruta;
        r.replace(r.find('@'), 1, kAcciones[accion]);
        std::lock_guard<std::mutex> l(_registros_mutex);
        if (_registros.size() < 16) _registros.push_back(std::move(r));
    });
    if (soloPantalla) return;  // sin sonido ni voz
    hal_bridge::app_play_sound(OGG_NEW_NOTIFICATION);
    if (decir_local(a.texto)) return;
#if CONFIG_STACKCHAN_HOME_VOZ_AVISOS
    vTaskDelay(pdMS_TO_TICKS(1500));  // que termine el sonido antes de hablar
    if (_voz_cortada.load()) return;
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
#if CONFIG_STACKCHAN_HOME_SILENCIO_TOTAL
    if (en_silencio()) return;  // en silencio, solo en pantalla
#endif
    if (decir_local(texto)) return;
#if CONFIG_STACKCHAN_HOME_VOZ_RESUMEN
    decir_por_asistente(texto);
#endif
}

/* -------------------------------------------------------------------------- */
/*                                   Tarea                                    */
/* -------------------------------------------------------------------------- */

/* -------------------------------------------------------------------------- */
/*                                  Silencio                                  */
/* -------------------------------------------------------------------------- */

static bool silencio_manual()
{
    const int d = _silencio_dia.load();
    if (d != 0 && hora_valida() && d == dia_num() && minuto_actual() < _silencio_hasta_min.load()) return true;
    int64_t fin = _silencio_fin_us.load();
    return fin > 0 && esp_timer_get_time() < fin;
}

// Si ahora cae dentro de una franja "silencio" de hoy, el minuto en que acaba; si no, -1.
static int fin_franja_actual()
{
    if (!hora_valida()) return -1;
    std::string dia = hoy();
    int ahora       = minuto_actual();
    int fin         = -1;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    if (_estado.fechaAvisos == dia) {
        for (auto& f : _estado.silencio) {
            if (ahora >= f.first && ahora < f.second) fin = std::max(fin, f.second);
        }
    }
    xSemaphoreGive(_mutex);
    return fin;
}

static int dia_num()
{
    struct tm t = ahora_local();
    return (t.tm_year + 1900) * 10000 + (t.tm_mon + 1) * 100 + t.tm_mday;
}

// La tecla M anuló la franja en curso (la reunión acabó antes).
static bool franja_anulada()
{
    return _voz_forzada_hasta.load() >= 0 && _voz_forzada_dia.load() == dia_num() &&
           minuto_actual() < _voz_forzada_hasta.load();
}

// Silencio efectivo: el manual (tecla M) manda; si no, una franja que no esté anulada.
static bool en_silencio()
{
    return silencio_manual() || (fin_franja_actual() >= 0 && !franja_anulada());
}

// Fin del silencio de la tecla M pulsada ahora: 60 minutos, alargados hasta el final de
// las franjas de hoy que se solapen con ese rato (también las que empiezan dentro).
static int fin_silencio_tecla(int ahora)
{
    int fin         = ahora + 60;
    std::string dia = hoy();
    xSemaphoreTake(_mutex, portMAX_DELAY);
    if (_estado.fechaAvisos == dia) {
        bool cambio = true;
        while (cambio) {
            cambio = false;
            for (auto& f : _estado.silencio) {
                if (f.first < fin && f.second > ahora && f.second > fin) {
                    fin    = f.second;
                    cambio = true;
                }
            }
        }
    }
    xSemaphoreGive(_mutex);
    return std::min(fin, 24 * 60);
}

static std::string hhmm_local(int64_t utc)
{
    time_t t = static_cast<time_t>(utc + desfase(utc));
    struct tm l;
    gmtime_r(&t, &l);
    char buf[8];
    snprintf(buf, sizeof(buf), "%02d:%02d", l.tm_hour, l.tm_min);
    return buf;
}

// Respuesta SCH1 con el estado: "SCH1 OK SIL HH:MM" (en silencio hasta esa hora de Madrid)
// o "SCH1 OK VOZ". Manda el silencio manual; si no lo hay, el de una franja.
static std::string estado_silencio()
{
    const int d = _silencio_dia.load();
    const int hm = _silencio_hasta_min.load();
    if (d != 0 && hora_valida() && d == dia_num() && minuto_actual() < hm) {
        char b[24];
        snprintf(b, sizeof(b), "SCH1 OK SIL %02d:%02d", (hm / 60) % 24, hm % 60);
        return b;
    }
    int64_t fin   = _silencio_fin_us.load();
    int64_t ahora = esp_timer_get_time();
    if (fin > ahora) {
        if (!hora_valida()) return "SCH1 OK SIL --:--";
        return "SCH1 OK SIL " + hhmm_local(ahora_utc() + (fin - ahora + 999999) / 1000000);
    }
    int ff = fin_franja_actual();
    if (ff >= 0 && !franja_anulada()) {
        char buf[24];
        snprintf(buf, sizeof(buf), "SCH1 OK SIL %02d:%02d", (ff / 60) % 24, ff % 60);
        return buf;
    }
    return "SCH1 OK VOZ";
}

// Pone o quita el indicador de silencio de la cara. Se llama cada segundo desde la tarea.
static void actualizar_indicador()
{
    bool sil          = en_silencio();
    _silencio_visible = sil;
    if (sil && !_indicador_vivo.load()) {
        LvglLockGuard lock;
        _indicador_vivo = true;
        GetStackChan().avatar().addDecorator(std::make_unique<SilencioView>(&_silencio_visible, &_indicador_vivo));
    }
}

#if CONFIG_STACKCHAN_HOME_SILENCIO_ESPNOW
// ESP-NOW directo con la Cardputer (homelab-monitor, tecla M). Solo se aceptan mensajes de
// CONFIG_STACKCHAN_HOME_CARDPUTER_MAC. Mensajes (texto ASCII, sin terminador, <= 32 bytes):
//   "SCH1 SIL <min>" (1-480): silencio 60 min, alargado hasta el final de las reuniones
//                            de ese rato (los minutos pedidos solo valen si no hay hora)
//   "SCH1 VOZ": quitar el silencio manual
//   "SCH1 EST": solo preguntar el estado
// El robot contesta siempre con estado_silencio(). Cualquier otro mensaje se ignora.
struct MensajeNow {
    char txt[33];
};
static QueueHandle_t _cola_now = nullptr;
static uint8_t _mac_cardputer[6];
static bool _now_intentado = false;

static bool parse_mac(const char* s, uint8_t out[6])
{
    unsigned v[6];
    if (!s || sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return false;
    for (int i = 0; i < 6; ++i) {
        if (v[i] > 255) return false;
        out[i] = static_cast<uint8_t>(v[i]);
    }
    return true;
}

// Corre en la tarea de la WiFi: solo filtra y encola, sin trabajo largo.
static void al_recibir_now(const esp_now_recv_info_t* info, const uint8_t* data, int len)
{
    if (!info || !data || len <= 0 || len > 32 || !_cola_now) return;
    if (std::memcmp(info->src_addr, _mac_cardputer, 6) != 0) return;  // solo la Cardputer
    MensajeNow m{};
    std::memcpy(m.txt, data, len);
    m.txt[len] = '\0';
    xQueueSend(_cola_now, &m, 0);
}

// Idioma del servidor de casa, leído de la NVS en la tarea principal de xiaozhi:
// la tarea de ESP-NOW tiene la pila en la PSRAM y no puede tocar la flash (se cuelga).
// 0 = aún no se sabe, 1 = es, 2 = en, 3 = nube.
static std::atomic<int> _idioma{0};
static int codigo_idioma(const std::string& i) { return i == "es" ? 1 : i == "en" ? 2 : 3; }

static void atender_now(const MensajeNow& m)
{
    const char* t = m.txt;
    if (std::strncmp(t, "SCH1 ", 5) != 0) return;
    t += 5;
    if (std::strncmp(t, "SIL ", 4) == 0) {
        int minutos = std::atoi(t + 4);
        if (minutos < 1 || minutos > 480) return;
        _voz_forzada_hasta = -1;  // el silencio manual manda sobre una franja anulada
        if (hora_valida()) {
            const int hm        = fin_silencio_tecla(minuto_actual());
            _silencio_hasta_min = hm;
            _silencio_dia       = dia_num();
            _silencio_fin_us    = 0;
            mclog::tagInfo(_tag, "silencio manual hasta {:02d}:{:02d} (Cardputer)", (hm / 60) % 24, hm % 60);
        } else {
            _silencio_fin_us = esp_timer_get_time() + static_cast<int64_t>(minutos) * 60 * 1000000;
            mclog::tagInfo(_tag, "silencio manual {} min (Cardputer, sin hora)", minutos);
        }
    } else if (std::strcmp(t, "VOZ") == 0) {
        _silencio_fin_us = 0;
        _silencio_dia    = 0;
        mclog::tagInfo(_tag, "silencio manual quitado (Cardputer)");
        // Dentro de una franja: la reunión ha acabado antes. Se anula la franja hasta su
        // fin y se adelanta el aviso de fin de reunión (o un mini set al azar).
        int ff = fin_franja_actual();
        if (ff >= 0 && hora_valida()) {
            _voz_forzada_dia   = dia_num();
            _voz_forzada_hasta = ff;
            _fin_reunion_ya    = true;
            mclog::tagInfo(_tag, "franja anulada hasta {:02d}:{:02d} (Cardputer): fin de reunión", (ff / 60) % 24, ff % 60);
        }
    } else if (std::strncmp(t, "IDI", 3) == 0 && (t[3] == '\0' || t[3] == ' ')) {
        // "SCH1 IDI": pregunta el idioma; "SCH1 IDI es|en": lo cambia y reinicia para
        // conectar con el xiaozhi de ese idioma. En la nube no hay idioma que elegir.
        std::string pedido = t[3] == ' ' ? std::string(t + 4) : std::string();
        const int actual  = _idioma.load();
        const char* nombre = actual == 1 ? "es" : "en";
        std::string r;
        if (actual == 0) {
            r = "SCH1 ERR IDI";  // todavía no se ha leído
        } else if (actual == 3) {
            r = "SCH1 ERR IDI NUBE";
        } else if (pedido.empty() || pedido == nombre) {
            r = std::string("SCH1 OK IDI ") + nombre;
        } else if (pedido == "es" || pedido == "en") {
            r = "SCH1 OK IDI " + pedido;
            // Guardar y reiniciar en la tarea principal (pila en RAM interna).
            Application::GetInstance().Schedule([pedido]() {
                if (stackchan_home::usar_idioma(pedido)) {
                    mclog::tagInfo(_tag, "idioma {} (Cardputer): reinicio para conectar con su servidor", pedido);
                    vTaskDelay(pdMS_TO_TICKS(300));
                    esp_restart();
                }
                mclog::tagError(_tag, "no se pudo cambiar el idioma a {}", pedido);
            });
        } else {
            r = "SCH1 ERR IDI";
        }
        esp_now_send(_mac_cardputer, reinterpret_cast<const uint8_t*>(r.data()), r.size());
        return;
    } else if (std::strcmp(t, "EST") != 0) {
        return;
    }
    std::string r = estado_silencio();
    esp_err_t e   = esp_now_send(_mac_cardputer, reinterpret_cast<const uint8_t*>(r.data()), r.size());
    if (e != ESP_OK) mclog::tagWarn(_tag, "ESP-NOW: no se pudo contestar ({})", static_cast<int>(e));
}

static void tarea_now(void*)
{
    MensajeNow m;
    while (true) {
        if (xQueueReceive(_cola_now, &m, portMAX_DELAY) == pdTRUE) atender_now(m);
    }
}

// Una sola vez, con la WiFi ya conectada (el asistente listo): el canal es el de la WiFi de casa.
static void iniciar_espnow()
{
    if (_now_intentado) return;
    _now_intentado = true;
    if (!parse_mac(CONFIG_STACKCHAN_HOME_CARDPUTER_MAC, _mac_cardputer)) {
        mclog::tagWarn(_tag, "ESP-NOW apagado: falta la MAC de la Cardputer (menuconfig)");
        return;
    }
    const size_t libre_antes = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    esp_err_t e = esp_now_init();
    if (e != ESP_OK) {
        mclog::tagWarn(_tag, "ESP-NOW: esp_now_init falló ({})", static_cast<int>(e));
        return;
    }
    esp_now_peer_info_t peer{};
    std::memcpy(peer.peer_addr, _mac_cardputer, 6);
    peer.channel = 0;  // el canal actual de la WiFi
    peer.ifidx   = WIFI_IF_STA;
    peer.encrypt = false;
    e = esp_now_add_peer(&peer);
    if (e != ESP_OK && e != ESP_ERR_ESPNOW_EXIST) {
        mclog::tagWarn(_tag, "ESP-NOW: no se pudo añadir la Cardputer ({})", static_cast<int>(e));
        return;
    }
    _cola_now = xQueueCreate(4, sizeof(MensajeNow));
    // Pila en la PSRAM: la RAM interna hace falta para el TLS y el audio cifrado de la nube.
    // 12 KB en la PSRAM: con 4 KB, la tecla M (fecha, franjas y registro con formato)
    // desbordaba la pila y el robot se reiniciaba (14 de diciembre).
    xTaskCreatePinnedToCoreWithCaps(tarea_now, "home_now", 12 * 1024, nullptr, 3, nullptr, 1, MALLOC_CAP_SPIRAM);
    esp_now_register_recv_cb(al_recibir_now);
    uint8_t mia[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, mia);
    mclog::tagInfo(_tag, "ESP-NOW: RAM interna libre {} -> {} bytes", libre_antes, heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    Application::GetInstance().Schedule([]() { _idioma = codigo_idioma(stackchan_home::idioma_servidor()); });
    mclog::tagInfo(_tag, "ESP-NOW escuchando (SCH1); MAC del robot {:02X}:{:02X}:{:02X}:{:02X}:{:02X}:{:02X}", mia[0], mia[1],
                   mia[2], mia[3], mia[4], mia[5]);
}
#endif

#if CONFIG_STACKCHAN_HOME_SILENCIO_TOTAL
// En silencio (franja de avisos.json o tecla M) el asistente tampoco escucha ni habla:
// se cierra cualquier conversación que se abra (un falso «Hi Stack-chan» con las voces
// de una reunión, un toque en la pantalla...). Todo en la tarea principal (Schedule).
static void aplicar_silencio_total()
{
    // No se apaga la palabra de activación: volver a encenderla reinicia el motor de
    // audio y pide RAM interna, que va justísima (el 14 de diciembre el robot se
    // reiniciaba al quitar el silencio). Si algo despierta al robot en silencio, se
    // cierra la conversación en cuanto empieza.
    if (!en_silencio()) return;
    auto& app            = Application::GetInstance();
    const DeviceState st = app.GetDeviceState();
    if (st == kDeviceStateSpeaking || st == kDeviceStateListening) {
        mclog::tagInfo(_tag, "silencio: cierro la conversación (estado {})", static_cast<int>(st));
        app.Schedule([]() {
            auto& a = Application::GetInstance();
            if (a.GetDeviceState() == kDeviceStateSpeaking) {
                a.AbortSpeaking(kAbortReasonNone);  // pasa a escuchar; la vuelta siguiente la cierra
            } else if (a.GetDeviceState() == kDeviceStateListening) {
                a.ToggleChatState();  // desde Listening cierra el canal de audio
            }
        });
    }
}
#endif

// Catálogo de mini sets: copia de servidor/plan/sets.json (familias de Hybrid con los pasos de nivel.json del 14 de diciembre, 19:00). Se usan
// cuando una reunión acaba antes y no tiene aviso propio, y en self.robot.set_aleatorio.
// Si cambia sets.json, actualizarlo aquí también.
struct MiniSet {
    const char* texto;
    bool suave;  // para justo antes de una reunión
};
static const MiniSet kSets[] = {
    {"8 flexiones en el suelo; 4 elevaciones de piernas colgada; 10 puentes rectos; y el mejor estiramiento del mundo, 2 por lado.", false},
    {"20 segundos colgada de la barra; giro con piernas rectas, 15 s por lado; 6 pasos de bestia a cangrejo; y 4 zancadas spiderman por lado.", false},
    {"6 retracciones de escápulas colgada; 20 segundos de hollow hold; 6 sentadillas con salto; y 20 segundos en sentadilla profunda.", false},
    {"4 gusanos hasta plancha; gateo de oso, 4 pasos adelante y 4 atrás; 10 sentadillas completas; y paloma, 20 segundos por lado.", false},
    {"8 flexiones en el suelo; giro con piernas rectas, 15 s por lado; 6 sentadillas con salto; y flexión hacia los pies, 20 segundos.", false},
    {"20 segundos colgada de la barra; 20 segundos de hollow hold; 10 sentadillas completas; y pecho en el marco de la puerta, 20 segundos.", false},
    {"6 retracciones de escápulas colgada; gateo de oso, 4 pasos adelante y 4 atrás; 10 puentes rectos; y postura del niño, 30 segundos.", false},
    {"4 gusanos hasta plancha; 4 elevaciones de piernas colgada; 6 pasos de bestia a cangrejo; y 6 gato-vaca.", false},
    {"20 segundos colgada de la barra; 6 bird dogs por lado; y 10 elevaciones de talones.", true},
    {"10 flexiones en la pared; 10 giros de tronco suaves; y 5 sentadillas lentas.", true},
    {"10 círculos de hombros; 6 dead bugs por lado; y 6 codo a rodilla de pie por lado.", true},
};
static constexpr size_t kNumSets = sizeof(kSets) / sizeof(kSets[0]);

// Un set al azar; con suave = true, solo de los suaves.
static const char* set_al_azar(bool suave)
{
    size_t n = 0;
    for (auto& m : kSets) n += (m.suave == suave);
    size_t k = esp_random() % n;
    for (auto& m : kSets) {
        if (m.suave != suave) continue;
        if (k-- == 0) return m.texto;
    }
    return kSets[0].texto;
}

// El aviso de ejercicio más reciente de hoy cuya hora ya ha pasado (se dijera o no).
static bool ultimo_ejercicio(Aviso& out)
{
    if (!hora_valida()) return false;
    const int ahora       = minuto_actual();
    const std::string dia = hoy();
    bool hay              = false;
    xSemaphoreTake(_mutex, portMAX_DELAY);
    std::vector<Aviso>* lista = nullptr;
    if (_estado.fechaAvisos == dia && _estado.avisosPropios) {
        lista = &_estado.avisos;
    } else {
        generar_por_defecto(dia);
        lista = &_estado.porDefecto;
    }
    for (auto& v : *lista) {
        if (v.minuto <= ahora && (!hay || v.minuto >= out.minuto)) {
            out = v;
            hay = true;
        }
    }
    xSemaphoreGive(_mutex);
    return hay;
}

// Tecla M dentro de una franja: dice ya el aviso de fin de esa reunión (el primero
// pendiente entre ahora y el fin de la franja más 10 minutos) o, si no hay, un mini set.
static void adelantar_fin_reunion()
{
    const int ahora = minuto_actual();
    const int hasta = _voz_forzada_hasta.load() + 10;
    const std::string dia = hoy();
    Aviso a;
    bool hay = false;

    xSemaphoreTake(_mutex, portMAX_DELAY);
    std::vector<Aviso>* lista = nullptr;
    if (_estado.fechaAvisos == dia && _estado.avisosPropios) {
        lista = &_estado.avisos;
    } else {
        generar_por_defecto(dia);
        lista = &_estado.porDefecto;
    }
    for (auto& v : *lista) {
        if (!v.hecho && v.minuto >= ahora && v.minuto <= hasta) {
            v.hecho = true;
            a       = v;
            hay     = true;
            break;
        }
    }
    xSemaphoreGive(_mutex);

    if (!hay) {
        a.minuto = ahora;
        a.tipo   = "movilidad";
        a.texto  = std::string("Reunión terminada. A moverse: ") + set_al_azar(false);
    }
    mclog::tagInfo(_tag, "fin de reunión adelantado: {}", hay ? "aviso de fin de reunión" : "mini set de reserva");
    disparar_aviso(a, a.soloPantalla);
}

static void revisar_avisos()
{
    std::string dia = hoy();
    int ahora       = minuto_actual();
    std::vector<Aviso> toca;

    xSemaphoreTake(_mutex, portMAX_DELAY);
    std::vector<Aviso>* lista = nullptr;
    if (_estado.fechaAvisos == dia && _estado.avisosPropios) {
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

    const bool silencio = !toca.empty() && (en_silencio());
    for (auto& a : toca) {
        disparar_aviso(a, silencio || a.soloPantalla);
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

#if CONFIG_STACKCHAN_HOME_SILENCIO_ESPNOW
        iniciar_espnow();
#endif
        actualizar_indicador();
#if CONFIG_STACKCHAN_HOME_SILENCIO_TOTAL
        aplicar_silencio_total();
#endif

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

        if (_fin_reunion_ya.exchange(false)) adelantar_fin_reunion();
        {
            // Respuestas de los botones de la tarjeta, de una en una y sin reintentos.
            std::vector<std::string> pendientes;
            {
                std::lock_guard<std::mutex> l(_registros_mutex);
                pendientes.swap(_registros);
            }
            for (auto& r : pendientes) {
                std::string cuerpo;
                bool ok = http_get(std::string(CONFIG_STACKCHAN_HOME_BASE_URL) + r, cuerpo, 64);
                mclog::tagInfo(_tag, "registro {}: {}", r, ok ? "apuntado" : "no se pudo");
            }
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

    // Repetir el último ejercicio (por si no se pudo hacer a su hora).
    McpServer::GetInstance().AddTool(
        "self.robot.ultimo_ejercicio",
        "Enseña en la pantalla del robot el último aviso de ejercicio de hoy (el más reciente cuya hora ya "
        "pasó) y devuelve su texto. Úsala cuando el usuario pida repetir el último ejercicio, diga que no "
        "pudo hacerlo o pregunte cuál era. Lee el texto devuelto tal cual, sin cambiar los números.",
        std::vector<Property>{}, [](const PropertyList&) -> ReturnValue {
            Aviso a;
            if (!ultimo_ejercicio(a)) {
                return std::string("Hoy todavía no ha habido ningún ejercicio. Díselo al usuario en una frase.");
            }
            mostrar("Último ejercicio", a.texto, 0xFFDF9A, 0x47330A, 5 * 60 * 1000);
            char hhmm[16];
            snprintf(hhmm, sizeof(hhmm), "%02d:%02d", a.minuto / 60, a.minuto % 60);
            return std::string("Último ejercicio (") + hhmm + "), ya en pantalla. Léelo tal cual: " + a.texto;
        });

    // Un mini set nuevo al azar, del mismo catálogo que los avisos.
    McpServer::GetInstance().AddTool(
        "self.robot.set_aleatorio",
        "Enseña en la pantalla del robot un mini set de ejercicio elegido al azar y devuelve su texto. "
        "Úsala cuando el usuario pida un ejercicio, un set, moverse un poco o algo para estirar. Con "
        "suave = true elige uno suave (por ejemplo, si va a entrar en una reunión). Lee el texto tal cual.",
        PropertyList({Property("suave", kPropertyTypeBoolean, false)}), [](const PropertyList& props) -> ReturnValue {
            const bool suave  = props["suave"].value<bool>();
            const char* texto = set_al_azar(suave);
            mostrar(suave ? "Set suave" : "Set al azar", texto, 0xFFDF9A, 0x47330A, 5 * 60 * 1000);
            return std::string("Set ya en pantalla. Léelo tal cual: ") + texto;
        });

    // Hora local para el LLM: el servidor no la pone en el prompt para no romper la caché de Ollama.
    McpServer::GetInstance().AddTool(
        "self.robot.hora",
        "Devuelve la hora local actual (Madrid). Úsala solo cuando el usuario pregunte qué hora es.",
        std::vector<Property>{}, [](const PropertyList&) -> ReturnValue {
            if (ahora_utc() < 1700000000) {
                return std::string("El reloj del robot aún no está en hora; di que todavía no sabes la hora.");
            }
            struct tm t = ahora_local();
            char buf[64];
            snprintf(buf, sizeof(buf), "Son las %02d:%02d (hora de Madrid).", t.tm_hour, t.tm_min);
            return std::string(buf);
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
