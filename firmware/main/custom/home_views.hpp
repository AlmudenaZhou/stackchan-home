/*
 * stackchan-home: tarjetas en pantalla para avisos y resumen.
 *
 * Usa la fuente de texto del propio firmware (BUILTIN_TEXT_FONT), que lleva
 * más caracteres que las Montserrat de LVGL (estas solo traen ASCII y no
 * pintarían tildes ni la ñ).
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once
#include <lvgl.h>
#include <hal/hal.h>
#include <smooth_lvgl.hpp>
#include <uitk/short_namespace.hpp>
#include <stackchan/stackchan.h>
#include <string>
#include <string_view>
#include <memory>
#include <atomic>
#include <functional>

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);

namespace home {

class CardView : public stackchan::avatar::Decorator {
public:
    // autoCloseMs = 0 -> se queda hasta que se pulse OK.
    CardView(std::string_view title, std::string_view text, uint32_t colorBg, uint32_t colorText,
             uint32_t autoCloseMs, std::function<void(int)> alAccion = nullptr)
        : _auto_close_ms(autoCloseMs), _created(GetHAL().millis()), _al_accion(std::move(alAccion))
    {
        _panel = std::make_unique<uitk::lvgl_cpp::Container>(lv_screen_active());
        _panel->setBgColor(lv_color_hex(0x000000));
        _panel->removeFlag(LV_OBJ_FLAG_SCROLLABLE);
        _panel->align(LV_ALIGN_CENTER, 0, 0);
        _panel->setBorderWidth(0);
        _panel->setSize(320, 240);
        _panel->setRadius(0);

        _card = std::make_unique<uitk::lvgl_cpp::Container>(_panel->get());
        _card->setBgColor(lv_color_hex(colorBg));
        _card->align(LV_ALIGN_CENTER, 0, -26);
        _card->setBorderWidth(0);
        _card->setSize(304, 172);
        _card->setRadius(18);
        // El resumen puede ser largo: la tarjeta deja desplazar el texto con el dedo.
        _card->addFlag(LV_OBJ_FLAG_SCROLLABLE);

        _title = std::make_unique<uitk::lvgl_cpp::Label>(_card->get());
        _title->align(LV_ALIGN_TOP_LEFT, 0, 0);
        _title->setText(title);
        _title->setTextFont(&BUILTIN_TEXT_FONT);
        _title->setTextColor(lv_color_hex(colorText));

        _msg = std::make_unique<uitk::lvgl_cpp::Label>(_card->get());
        _msg->align(LV_ALIGN_TOP_LEFT, 0, 30);
        _msg->setWidth(272);
        _msg->setText(text);
        _msg->setTextFont(&BUILTIN_TEXT_FONT);
        _msg->setTextColor(lv_color_hex(colorText));
        lv_label_set_long_mode(_msg->get(), LV_LABEL_LONG_WRAP);

        _btn_ok = std::make_unique<uitk::lvgl_cpp::Button>(_panel->get());
        _btn_ok->align(LV_ALIGN_CENTER, 0, 88);
        _btn_ok->setBgColor(lv_color_hex(0xB8D3FD));
        _btn_ok->setBorderWidth(0);
        _btn_ok->setShadowWidth(0);
        _btn_ok->setRadius(18);
        _btn_ok->setSize(304, 44);
        _btn_ok->label().setTextFont(&BUILTIN_TEXT_FONT);
        _btn_ok->label().setTextColor(lv_color_hex(0x26206A));
        _btn_ok->label().setText("OK");
        if (!_al_accion) {
            _btn_ok->onClick().connect([this]() { requestDestroy(); });
        } else {
            // Tarjeta de aviso: «Hecho» y «Cancelar» en lugar de OK.
            _btn_ok->setSize(148, 44);
            _btn_ok->align(LV_ALIGN_CENTER, -78, 88);
            _btn_ok->label().setText("Hecho");
            _btn_ok->onClick().connect([this]() { _accion(0); });

            _btn_no = std::make_unique<uitk::lvgl_cpp::Button>(_panel->get());
            _btn_no->align(LV_ALIGN_CENTER, 78, 88);
            _btn_no->setBgColor(lv_color_hex(0xF6C4C4));
            _btn_no->setBorderWidth(0);
            _btn_no->setShadowWidth(0);
            _btn_no->setRadius(18);
            _btn_no->setSize(148, 44);
            _btn_no->label().setTextFont(&BUILTIN_TEXT_FONT);
            _btn_no->label().setTextColor(lv_color_hex(0x26206A));
            _btn_no->label().setText("Cancelar");
            _btn_no->onClick().connect([this]() { _accion(1); });
        }
    }

    void _update() override
    {
        if (_auto_close_ms > 0 && GetHAL().millis() - _created > _auto_close_ms) {
            if (_al_accion) _accion(2); else requestDestroy();
        }
    }

private:
    uint32_t _auto_close_ms;
    uint32_t _created;
    std::function<void(int)> _al_accion;  // 0 hecho, 1 cancelado, 2 sin respuesta
    bool _respondida = false;
    std::unique_ptr<uitk::lvgl_cpp::Container> _panel;
    std::unique_ptr<uitk::lvgl_cpp::Container> _card;
    std::unique_ptr<uitk::lvgl_cpp::Label> _title;
    std::unique_ptr<uitk::lvgl_cpp::Label> _msg;
    std::unique_ptr<uitk::lvgl_cpp::Button> _btn_ok;
    std::unique_ptr<uitk::lvgl_cpp::Button> _btn_no;

    void _accion(int a)
    {
        if (_respondida) return;
        _respondida = true;
        if (_al_accion) _al_accion(a);
        requestDestroy();
    }
};

// Indicador de silencio: una etiqueta pequeña arriba a la derecha de la cara. Se quita sola
// cuando *visible pasa a false; al destruirse pone *vivo a false para que se pueda volver a poner.
class SilencioView : public stackchan::avatar::Decorator {
public:
    SilencioView(const std::atomic<bool>* visible, std::atomic<bool>* vivo) : _visible(visible), _vivo(vivo)
    {
        _pill = std::make_unique<uitk::lvgl_cpp::Container>(lv_screen_active());
        _pill->setBgColor(lv_color_hex(0x26206A));
        _pill->removeFlag(LV_OBJ_FLAG_SCROLLABLE);
        _pill->removeFlag(LV_OBJ_FLAG_CLICKABLE);  // no tapa los toques a la cara
        _pill->setBorderWidth(0);
        _pill->setRadius(14);
        _pill->setSize(104, 30);
        _pill->align(LV_ALIGN_TOP_RIGHT, -6, 6);
        _label = std::make_unique<uitk::lvgl_cpp::Label>(_pill->get());
        _label->setText("Silencio");
        _label->setTextFont(&BUILTIN_TEXT_FONT);
        _label->setTextColor(lv_color_hex(0xFFFFFF));
        _label->align(LV_ALIGN_CENTER, 0, 0);
    }
    ~SilencioView()
    {
        if (_vivo) _vivo->store(false);
    }
    void _update() override
    {
        if (!_visible->load()) requestDestroy();
    }

private:
    const std::atomic<bool>* _visible;
    std::atomic<bool>* _vivo;
    std::unique_ptr<uitk::lvgl_cpp::Container> _pill;
    std::unique_ptr<uitk::lvgl_cpp::Label> _label;
};

}  // namespace home
