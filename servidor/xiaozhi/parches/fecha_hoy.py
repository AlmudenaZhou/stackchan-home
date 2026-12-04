# parche homelab: fecha de hoy como herramienta (la plantilla ya no lleva la fecha)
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
