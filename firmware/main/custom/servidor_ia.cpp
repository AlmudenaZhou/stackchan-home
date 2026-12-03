/*
 * stackchan-home: elegir el servidor de la IA (casa o nube) desde los ajustes del robot.
 *
 * Cómo funciona:
 *  - El firmware de xiaozhi (ota.cc, GetCheckVersionUrl) lee la clave "ota_url" del espacio
 *    "wifi" de la NVS. Si no existe, usa CONFIG_OTA_URL (la nube de xiaozhi).
 *  - "Servidor de casa" activado: se guarda CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL en
 *    wifi/ota_url y se borran los espacios "mqtt" y "websocket" (la conexión que dio la nube).
 *    Así, si el servidor de casa no responde, el robot da error en vez de volver a la nube
 *    por su cuenta (application.cc usa MQTT guardado cuando la OTA no trae protocolo).
 *  - Desactivado: se borra wifi/ota_url y el espacio "websocket". La nube vuelve a mandar su
 *    configuración en la siguiente OTA.
 *  - No se toca nada más de la NVS (WiFi, calibración de servos, vinculación con la app).
 *  - El menú reinicia el robot al salir (_need_warm_reset), que es cuando se lee la dirección.
 */
#include "servidor_ia.h"
#include <mooncake_log.h>
#include <nvs.h>
#include <sdkconfig.h>
#include <cstring>
#include <string>

using namespace smooth_ui_toolkit::lvgl_cpp;
using namespace setup_workers;

static const std::string _tag = "Setup-ServidorIA";

namespace {
void borrar_espacio_nvs(const char* espacio)
{
    nvs_handle_t h;
    if (nvs_open(espacio, NVS_READWRITE, &h) != ESP_OK) {
        return;  // No existe: nada que borrar.
    }
    nvs_erase_all(h);
    nvs_commit(h);
    nvs_close(h);
}
}  // namespace

namespace stackchan_home {

bool servidor_local_activo()
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    char url[256] = {0};
    size_t len    = sizeof(url);
    esp_err_t err = nvs_get_str(h, "ota_url", url, &len);
    nvs_close(h);
    return err == ESP_OK && (std::strcmp(url, CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL) == 0 ||
                             std::strcmp(url, CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL_EN) == 0);
}

bool usar_servidor_local(bool local)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("wifi", NVS_READWRITE, &h);
    if (err != ESP_OK) {
        mclog::tagError(_tag, "nvs_open(wifi) fallo: {}", (int)err);
        return false;
    }
    if (local) {
        err = nvs_set_str(h, "ota_url", CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL);
    } else {
        err = nvs_erase_key(h, "ota_url");
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            err = ESP_OK;
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        mclog::tagError(_tag, "no se pudo guardar ota_url: {}", (int)err);
        return false;
    }
    borrar_espacio_nvs("websocket");
    if (local) {
        borrar_espacio_nvs("mqtt");
    }
    mclog::tagInfo(_tag, "servidor elegido: {}", local ? CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL : "nube (CONFIG_OTA_URL)");
    return true;
}

std::string idioma_servidor()
{
    nvs_handle_t h;
    if (nvs_open("wifi", NVS_READONLY, &h) != ESP_OK) {
        return "";
    }
    char url[160] = {};
    size_t len    = sizeof(url);
    esp_err_t err = nvs_get_str(h, "ota_url", url, &len);
    nvs_close(h);
    if (err != ESP_OK) return "";
    if (std::strcmp(url, CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL_EN) == 0) return "en";
    if (std::strcmp(url, CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL) == 0) return "es";
    return "";
}

bool usar_idioma(const std::string& idioma)
{
    if (idioma_servidor().empty()) return false;  // el idioma solo existe con el servidor de casa
    const char* url = idioma == "en" ? CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL_EN
                                     : CONFIG_STACKCHAN_HOME_SERVIDOR_LOCAL_OTA_URL;
    nvs_handle_t h;
    esp_err_t err = nvs_open("wifi", NVS_READWRITE, &h);
    if (err != ESP_OK) return false;
    err = nvs_set_str(h, "ota_url", url);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        mclog::tagError(_tag, "no se pudo guardar ota_url del idioma: {}", (int)err);
        return false;
    }
    borrar_espacio_nvs("websocket");  // que la OTA del otro servidor dé su WebSocket
    mclog::tagInfo(_tag, "idioma {}: {}", idioma, url);
    return true;
}

}  // namespace stackchan_home

ServidorIaWorker::ServidorIaWorker()
{
    const bool local = stackchan_home::servidor_local_activo();
    mclog::tagInfo(_tag, "start, servidor de casa = {}", local);

    _panel = std::make_unique<Container>(lv_screen_active());
    _panel->setBgColor(lv_color_hex(0xEDF4FF));
    _panel->align(LV_ALIGN_CENTER, 0, 0);
    _panel->setBorderWidth(0);
    _panel->setSize(320, 240);
    _panel->setRadius(0);
    _panel->setPadding(0, 0, 0, 0);
    _panel->removeFlag(LV_OBJ_FLAG_SCROLLABLE);

    _panel_switch = std::make_unique<Container>(_panel->get());
    _panel_switch->setSize(296, 150);
    _panel_switch->align(LV_ALIGN_TOP_MID, 0, 12);
    _panel_switch->setBgColor(lv_color_hex(0xD2E3FF));
    _panel_switch->setBorderWidth(0);
    _panel_switch->setRadius(18);
    _panel_switch->setPadding(0, 0, 0, 0);
    _panel_switch->removeFlag(LV_OBJ_FLAG_SCROLLABLE);

    // Sin tildes: la fuente montserrat del firmware solo trae ASCII.
    _label_title = std::make_unique<Label>(_panel_switch->get());
    _label_title->setText("Usar el servidor de casa:");
    _label_title->setTextFont(&lv_font_montserrat_16);
    _label_title->setTextColor(lv_color_hex(0x26206A));
    _label_title->setWidth(260);
    _label_title->setTextAlign(LV_TEXT_ALIGN_CENTER);
    _label_title->align(LV_ALIGN_TOP_MID, 0, 14);

    _switch_local = std::make_unique<Switch>(_panel_switch->get());
    _switch_local->setSize(64, 36);
    _switch_local->align(LV_ALIGN_TOP_MID, 0, 46);
    _switch_local->setBgColor(lv_color_hex(0xB8D3FD), LV_PART_MAIN);
    _switch_local->setBgColor(lv_color_hex(0x615B9E),
                              static_cast<lv_style_selector_t>(LV_PART_INDICATOR) | LV_STATE_CHECKED);
    _switch_local->setBgColor(lv_color_hex(0xFFFFFF), LV_PART_KNOB);
    if (local) {
        _switch_local->addState(LV_STATE_CHECKED);
    }

    _label_hint = std::make_unique<Label>(_panel_switch->get());
    _label_hint->setText("Activado: IA de casa (192.168.1.12)\nApagado: nube de xiaozhi");
    _label_hint->setTextFont(&lv_font_montserrat_14);
    _label_hint->setTextColor(lv_color_hex(0x26206A));
    _label_hint->setWidth(270);
    _label_hint->setTextAlign(LV_TEXT_ALIGN_CENTER);
    _label_hint->align(LV_ALIGN_TOP_MID, 0, 94);

    _btn_confirm = std::make_unique<Button>(_panel->get());
    apply_button_common_style(*_btn_confirm);
    _btn_confirm->align(LV_ALIGN_TOP_MID, 0, 176);
    _btn_confirm->setSize(290, 50);
    _btn_confirm->label().setText("Confirm");
    _btn_confirm->onClick().connect([this]() { _confirm_flag = true; });
}

void ServidorIaWorker::update()
{
    if (_confirm_flag) {
        _confirm_flag = false;
        const bool local = _switch_local->getValue();
        if (local != stackchan_home::servidor_local_activo()) {
            stackchan_home::usar_servidor_local(local);
        }
        _is_done = true;
    }
}
