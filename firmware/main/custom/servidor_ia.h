/*
 * stackchan-home: elegir el servidor de la IA (casa o nube) desde los ajustes del robot.
 * Ajustes -> AI.Agent -> Servidor. Ver servidor_ia.cpp y el README del repositorio.
 */
#pragma once
#include "../apps/app_setup/workers/workers.h"
#include <memory>

#include <string>

namespace stackchan_home {
// true si el robot está configurado para usar el servidor de casa.
bool servidor_local_activo();
// Guarda la elección en la NVS. Hace falta reiniciar para que se use.
bool usar_servidor_local(bool local);

// Idioma del servidor de casa según ota_url: "es", "en" o "" (nube u otra URL).
std::string idioma_servidor();

// Apunta ota_url al servidor de casa de ese idioma ("es" o "en"). false si el robot usa la nube.
bool usar_idioma(const std::string& idioma);
}  // namespace stackchan_home

class ServidorIaWorker : public setup_workers::WorkerBase {
public:
    ServidorIaWorker();
    void update() override;

private:
    std::unique_ptr<uitk::lvgl_cpp::Container> _panel;
    std::unique_ptr<uitk::lvgl_cpp::Container> _panel_switch;
    std::unique_ptr<uitk::lvgl_cpp::Label> _label_title;
    std::unique_ptr<uitk::lvgl_cpp::Switch> _switch_local;
    std::unique_ptr<uitk::lvgl_cpp::Label> _label_hint;
    std::unique_ptr<uitk::lvgl_cpp::Button> _btn_confirm;
    bool _confirm_flag = false;
};
