#!/usr/bin/env python3
"""Parche homelab (4 de diciembre de 2026): que Ollama no pierda la caché del prompt.

1. connection.py: no añade la herramienta virtual direct_answer, así las dos llamadas
   al modelo (antes y después de usar una herramienta) llevan la misma lista.
2. plugin_executor.py: get_lunar deja de ser obligatoria (prompt más corto).
3. fecha_hoy.py: herramienta nueva con la fecha de hoy; la fecha sale de la plantilla,
   así el prompt no cambia al cambiar de día.
4. compose.yaml, .config.yaml (functions: [fecha_hoy]), plantilla-es.txt y generar-en.py.

Sin argumentos: prueba en seco (enseña los cambios). Con --aplicar: guarda copias
(*.antes-cache) y escribe. No reinicia nada.
"""
import difflib
import os
import shutil
import subprocess
import sys

IA = "/opt/ia"
P = IA + "/xiaozhi/parches"
APP = "/opt/xiaozhi-esp32-server"
APLICAR = "--aplicar" in sys.argv
cambios = []  # (ruta, texto_nuevo)


def leer(ruta):
    return open(ruta, encoding="utf8").read()


def del_contenedor(ruta_app):
    return subprocess.run(["docker", "exec", "xiaozhi", "cat", ruta_app], check=True,
                          capture_output=True, text=True).stdout


def reemplazar(texto, viejo, nuevo, nombre):
    if texto.count(viejo) != 1:
        sys.exit(f"ERROR: en {nombre} no encuentro una sola vez: {viejo[:70]!r}")
    return texto.replace(viejo, nuevo)


# 1 y 2: copias originales y parcheadas
originales = {
    "connection": APP + "/core/connection.py",
    "plugin_executor": APP + "/core/providers/tools/server_plugins/plugin_executor.py",
}
for nombre, ruta_app in originales.items():
    orig = del_contenedor(ruta_app)
    if "parche homelab" in orig:
        sys.exit(f"ERROR: {nombre} del contenedor ya lleva un parche montado; revisar a mano.")
    cambios.append((f"{P}/{nombre}.orig.py", orig))
    if nombre == "connection":
        nuevo = reemplazar(orig, "functions.append(DIRECT_ANSWER_TOOL)",
                           "pass  # parche homelab: sin direct_answer, misma lista de herramientas en cada llamada (cache de Ollama)",
                           nombre)
    else:
        nuevo = reemplazar(orig, 'necessary_functions = ["handle_exit_intent", "get_lunar"]',
                           'necessary_functions = ["handle_exit_intent"]  # parche homelab: sin get_lunar',
                           nombre)
    cambios.append((f"{P}/{nombre}.py", nuevo))

# 3: herramienta fecha_hoy
FECHA = '''# parche homelab: fecha de hoy como herramienta (la plantilla ya no lleva la fecha)
from datetime import datetime

from plugins_func.register import register_function, ToolType, ActionResponse, Action

DIAS = ["lunes", "martes", "miércoles", "jueves", "viernes", "sábado", "domingo"]
MESES = ["enero", "febrero", "marzo", "abril", "mayo", "junio", "julio", "agosto",
         "septiembre", "octubre", "noviembre", "diciembre"]
DAYS = ["Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday", "Sunday"]
MONTHS = ["January", "February", "March", "April", "May", "June", "July", "August",
          "September", "October", "November", "December"]

fecha_hoy_function_desc = {
    "type": "function",
    "function": {
        "name": "fecha_hoy",
        "description": "Today's date in Madrid (weekday, day, month, year). Use it when asked what day, date, month or year it is.",
        "parameters": {"type": "object", "properties": {}, "required": []},
    },
}


@register_function("fecha_hoy", fecha_hoy_function_desc, ToolType.WAIT)
def fecha_hoy(**kwargs):
    try:
        from zoneinfo import ZoneInfo
        ahora = datetime.now(ZoneInfo("Europe/Madrid"))
    except Exception:
        ahora = datetime.now()
    es = f"{DIAS[ahora.weekday()]}, {ahora.day} de {MESES[ahora.month - 1]} de {ahora.year}"
    en = f"{DAYS[ahora.weekday()]}, {MONTHS[ahora.month - 1]} {ahora.day}, {ahora.year}"
    return ActionResponse(Action.REQLLM, f"Hoy es {es}. In English: {en}. ISO: {ahora:%Y-%m-%d}.", None)
'''
cambios.append((f"{P}/fecha_hoy.py", FECHA))

# 4a: compose.yaml (los dos xiaozhi)
comp = leer(IA + "/compose.yaml")
lineas = comp.split("\n")
salida = []
n = 0
for l in lineas:
    salida.append(l)
    if "/xiaozhi/parches/asr_openai.py:" in l:
        ind = l[: len(l) - len(l.lstrip())]
        salida.append(f"{ind}- {P}/connection.py:{APP}/core/connection.py:ro")
        salida.append(f"{ind}- {P}/plugin_executor.py:{APP}/core/providers/tools/server_plugins/plugin_executor.py:ro")
        salida.append(f"{ind}- {P}/fecha_hoy.py:{APP}/plugins_func/functions/fecha_hoy.py:ro")
        n += 1
if n != 2:
    sys.exit(f"ERROR: esperaba 2 montajes de asr_openai.py en compose.yaml y hay {n}")
cambios.append((IA + "/compose.yaml", "\n".join(salida)))

# 4b: configuración del español (el inglés lo copia generar-en.py)
cfg = leer(IA + "/xiaozhi/data/.config.yaml")
cfg = reemplazar(cfg, "    functions: []", "    functions: [fecha_hoy]  # parche homelab", ".config.yaml")
cambios.append((IA + "/xiaozhi/data/.config.yaml", cfg))

# 4c: plantilla en español
tpl = leer(IA + "/xiaozhi/data/plantilla-es.txt")
tpl = reemplazar(tpl, "Fecha de hoy (Madrid): {{today_date}}, {{today_weekday}}.\n\n", "", "plantilla-es.txt")
viejo = [l for l in tpl.split("\n") if l.startswith("- Si te preguntan la fecha o el día")]
if len(viejo) != 1:
    sys.exit("ERROR: regla de la fecha en plantilla-es.txt")
tpl = tpl.replace(viejo[0], "- Si te preguntan la fecha, el día de la semana, el mes o el año, usa la herramienta fecha_hoy. "
                  "Si te preguntan la hora, usa la herramienta self.robot.hora si la tienes; si no, di que todavía no sabes la hora.")
cambios.append((IA + "/xiaozhi/data/plantilla-es.txt", tpl))

# 4d: generador del inglés
gen = leer(IA + "/xiaozhi/idiomas/generar-en.py")
gen = reemplazar(gen, "Today's date (Madrid): {{today_date}}, {{today_weekday}}.\n\n", "", "generar-en.py")
viejo = [l for l in gen.split("\n") if l.startswith("- If asked the date or the day")]
if len(viejo) != 1:
    sys.exit("ERROR: regla de la fecha en generar-en.py")
gen = gen.replace(viejo[0], "- If asked the date, weekday, month or year, use the fecha_hoy tool. "
                  "If asked the time, use the self.robot.hora tool if you have it; otherwise say you do not know the time yet.")
cambios.append((IA + "/xiaozhi/idiomas/generar-en.py", gen))

for ruta, nuevo in cambios:
    antes = leer(ruta) if os.path.exists(ruta) else ""
    if ruta.endswith(".orig.py") or ruta.endswith("connection.py") or ruta.endswith("plugin_executor.py"):
        d = list(difflib.unified_diff(antes.splitlines(True), nuevo.splitlines(True), ruta, ruta, n=0))
        print(f"== {ruta}: {'nuevo' if not antes else 'cambia'}; {sum(1 for x in d if x[:1] in '+-' and x[:3] not in ('+++','---'))} líneas distintas")
        if not ruta.endswith(".orig.py") and antes:
            pass
        if not antes and not ruta.endswith(".orig.py"):
            orig = [c for r, c in cambios if r == ruta.replace(".py", ".orig.py")][0]
            sys.stdout.writelines(difflib.unified_diff(orig.splitlines(True), nuevo.splitlines(True), "original", ruta, n=0))
    else:
        sys.stdout.writelines(difflib.unified_diff(antes.splitlines(True), nuevo.splitlines(True), ruta, ruta, n=0))

compile(FECHA, "fecha_hoy.py", "exec")
if APLICAR:
    for ruta, nuevo in cambios:
        if os.path.exists(ruta):
            shutil.copy2(ruta, ruta + ".antes-cache")
        open(ruta, "w", encoding="utf8").write(nuevo)
    print("\nAPLICADO. Copias: *.antes-cache. Falta: python3 xiaozhi/idiomas/generar-en.py --aplicar "
          "y docker compose up -d xiaozhi xiaozhi-en")
else:
    print("\nPrueba en seco. Para aplicar: --aplicar")
