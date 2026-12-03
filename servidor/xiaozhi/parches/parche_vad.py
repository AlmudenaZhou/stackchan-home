#!/usr/bin/env python3
"""Parche homelab para asr_openai.py de xiaozhi.

1. Manda vad_filter=true a speaches: Whisper quita los trozos sin voz antes de transcribir.
2. Descarta frases que Whisper se inventa con ruido o silencio ("Suscríbete...").

Sin argumentos: prueba en seco (enseña el diff). Con --aplicar: guarda copia
asr_openai.py.antes-vad y escribe el fichero.
Se configura con `vad_filter: false` o `frases_falsas: [...]` en ASR.OpenaiASR.
"""
import difflib
import shutil
import sys

RUTA = "/opt/ia/xiaozhi/parches/asr_openai.py"
src = open(RUTA, encoding="utf8").read()
if "frases_falsas" in src:
    print("Ya aplicado; no hago nada.")
    sys.exit(0)

lineas = src.split("\n")
out = []
hecho = {"init": False, "data": False, "filtro": False}
for l in lineas:
    out.append(l)
    if "self.guardar_wav = config.get(\"guardar_wav\")" in l and not hecho["init"]:
        ind = l[: len(l) - len(l.lstrip())]
        out.append(ind + "self.vad_filter = config.get(\"vad_filter\", True)  # parche homelab: quitar trozos sin voz")
        out.append(ind + "self.frases_falsas = [f.lower() for f in config.get(\"frases_falsas\", FRASES_FALSAS)]  # parche homelab")
        hecho["init"] = True
    elif "**({\"language\": self.language} if self.language else {})," in l and not hecho["data"]:
        ind = l[: len(l) - len(l.lstrip())]
        out.append(ind + "**({\"vad_filter\": \"true\"} if self.vad_filter else {}),  # parche homelab")
        hecho["data"] = True
    elif "text = response.json().get(\"text\", \"\")" in l and not hecho["filtro"]:
        ind = l[: len(l) - len(l.lstrip())]
        out.append(ind + "limpio = text.strip().lower()  # parche homelab: frases inventadas por Whisper")
        out.append(ind + "if limpio and any(f in limpio for f in self.frases_falsas):")
        out.append(ind + "    logger.bind(tag=TAG).info(f\"parche homelab: frase inventada descartada: {text}\")")
        out.append(ind + "    text = \"\"")
        hecho["filtro"] = True

if not all(hecho.values()):
    print("No encuentro dónde parchear:", hecho)
    sys.exit(1)

# Lista por defecto, justo antes de la clase.
nuevo = "\n".join(out)
lista = (
    "# parche homelab: frases que Whisper se inventa con ruido o silencio (se compara en minúsculas, por subcadena)\n"
    "FRASES_FALSAS = [\n"
    "    \"suscríbete\", \"suscribete\", \"suscríbanse\", \"subtítulos realizados\", \"subtítulos por\",\n"
    "    \"gracias por ver\", \"gracias por vernos\", \"amara.org\",\n"
    "    \"thanks for watching\", \"thank you for watching\", \"subscribe to\", \"like and subscribe\",\n"
    "]\n\n\n"
)
i = nuevo.index("\nclass ")
nuevo = nuevo[: i + 1] + lista + nuevo[i + 1 :]

if "logger" not in src or "TAG" not in src:
    print("El fichero no tiene logger/TAG; revisar a mano.")
    sys.exit(1)

sys.stdout.writelines(difflib.unified_diff(src.splitlines(True), nuevo.splitlines(True), "antes", "despues"))
if "--aplicar" in sys.argv:
    shutil.copy2(RUTA, RUTA + ".antes-vad")
    open(RUTA, "w", encoding="utf8").write(nuevo)
    compile(nuevo, RUTA, "exec")
    print("\nAPLICADO (copia en asr_openai.py.antes-vad)")
else:
    print("\nPrueba en seco. Para aplicar: --aplicar")
