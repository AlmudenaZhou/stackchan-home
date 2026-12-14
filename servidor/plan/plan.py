#!/usr/bin/env python3
"""plan.py: genera avisos.json para el Stack-chan a partir de calendarios ICS.

- Calendario de trabajo (ICS publicado por Outlook, solo libre/ocupado): sus
  franjas ocupadas son reuniones. Durante las reuniones no hay avisos.
- Calendario personal (opcional, cualquier ICS): sus eventos son ratos en la
  mesa con proyectos personales. Durante ellos también hay avisos.
- Ventanas con avisos: los días laborables en casa, VENTANA_LABORABLE (8-18);
  cualquier día, los eventos del calendario personal.
- Si un calendario no se puede descargar, usa la última copia buena (hasta
  14 días; las reuniones recurrentes siguen saliendo bien). Un día en casa sin
  calendario de trabajo (ni enlace ni copia) no escribe nada: el robot sigue
  con lo que tenga. Sin calendario personal, simplemente no hay ratos extra.
- No pisa un avisos.json de hoy escrito a mano: si alguien lo sube, el script
  lo respeta hasta el día siguiente (o hasta que se borre).

Uso:
  plan.py --prueba                 enseña el plan de hoy, no escribe nada
  plan.py --prueba --fecha 2026-12-04 --ics-trabajo f.ics [--ics-personal g.ics]
  plan.py                          una pasada y escribe
  plan.py --bucle                  una pasada cada INTERVALO segundos
  plan.py --progreso [DIAS]        qué se hizo según los botones del robot (7 días)
"""

import argparse
import datetime as dt
import hashlib
import json
import os
import random
import re
import sys
import tempfile
import time
import urllib.request
from zoneinfo import ZoneInfo

import icalendar
import recurring_ical_events

MADRID = ZoneInfo("Europe/Madrid")
MAX_AVISOS = 48           # límite del robot
MAX_TEXTO = 250           # el robot acepta menos de 250 caracteres por aviso
MAX_FRANJAS = 24          # límite de franjas de silencio del robot
MAX_ICS = 5 * 1024 * 1024


def env(nombre, defecto):
    return os.environ.get(nombre, defecto)


SALIDA = env("SALIDA", "/datos/avisos.json")
DIAS_JSON = env("DIAS_JSON", "/datos/dias.json")
ESTADO_DIR = env("ESTADO_DIR", "/estado")
REGISTRO = env("REGISTRO", "/registro/registro.log")  # botones Hecho/Cancelar del robot (nginx)
SETS = env("SETS", "/app/sets.json")
NIVEL = env("NIVEL", "/datos/nivel.json")   # paso actual de cada familia (Hybrid Calisthenics)
ICS_TRABAJO_FILE = env("ICS_TRABAJO_FILE", "/run/secrets/ics_trabajo")
ICS_PERSONAL_FILE = env("ICS_PERSONAL_FILE", "/run/secrets/ics_personal")
PERSONAL_FILTRO = env("PERSONAL_FILTRO", "")
VENTANA_LABORABLE = env("VENTANA_LABORABLE", "08:00-18:00")
DIAS_SEMANA = ["LUNES", "MARTES", "MIERCOLES", "JUEVES", "VIERNES", "SABADO", "DOMINGO"]
COMIDA = env("COMIDA", "13:30-16:00")                    # pausa por defecto los días en casa; "" = sin pausa
DIAS_LABORABLES = env("DIAS_LABORABLES", "0,1,2,3,4")   # 0 = lunes
DIAS_OFICINA = env("DIAS_OFICINA", "1,2")               # martes y miércoles
CACHE_MAX_DIAS = int(env("CACHE_MAX_DIAS", "14"))
INTERVALO = int(env("INTERVALO", "600"))

# Reglas (minutos)
AVISO_ANTES = 5       # set suave antes de una reunión
CORTESIA = int(env("CORTESIA", "5"))  # minutos de margen tras una reunión, por si se alarga
MIN_SENTADO = 50      # recordatorio si llevas este rato sin moverte
HUECO_CINTA = 25      # hueco mínimo para proponer cinta
HUECO_SET = 8         # hueco mínimo para un mini set
SEPARACION = 5        # mínimo entre dos avisos (la tarjeta dura 5 min)
DURACION_SET = 3


def log(msg):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), msg, flush=True)


def hm(texto):
    h, m = texto.strip().split(":")
    return int(h) * 60 + int(m)


def fmt(minuto):
    return "24:00" if minuto >= 1440 else f"{minuto // 60:02d}:{minuto % 60:02d}"


def lista_int(texto):
    return {int(x) for x in texto.split(",") if x.strip()}


# ---------------------------------------------------------------- calendarios

def leer_url(fichero):
    """URL guardada en un fichero de secreto. '' si no hay."""
    try:
        with open(fichero, encoding="utf-8") as f:
            url = f.read().strip()
    except (FileNotFoundError, IsADirectoryError):
        return ""
    if url.startswith("webcal://"):
        url = "https://" + url[len("webcal://"):]
    if url and not url.startswith("https://"):
        raise ValueError("la URL del calendario tiene que empezar por https://")
    return url


def descargar(url):
    req = urllib.request.Request(url, headers={"User-Agent": "stackchan-plan/1"})
    with urllib.request.urlopen(req, timeout=30) as r:
        datos = r.read(MAX_ICS + 1)
    if len(datos) > MAX_ICS:
        raise ValueError("el calendario ocupa más de 5 MB")
    if b"BEGIN:VCALENDAR" not in datos[:2048]:
        raise ValueError("lo descargado no parece un calendario ICS")
    return datos


def obtener_ics(nombre, fichero_url, fichero_local, prueba):
    """Devuelve (bytes, origen) o (None, motivo). Nunca escribe la URL en el registro."""
    if fichero_local:
        with open(fichero_local, "rb") as f:
            return f.read(), f"fichero {fichero_local}"
    cache = os.path.join(ESTADO_DIR, f"cache-{nombre}.ics")
    try:
        url = leer_url(fichero_url)
    except ValueError as e:
        return None, str(e)
    if not url:
        return None, "sin enlace configurado"
    try:
        datos = descargar(url)
        if not prueba:
            escribir_atomico(cache, datos, 0o600)
        return datos, "descargado"
    except Exception as e:  # red, HTTP, formato
        motivo = f"{type(e).__name__}: {e}"
        try:
            edad = time.time() - os.path.getmtime(cache)
            if edad < CACHE_MAX_DIAS * 86400:
                with open(cache, "rb") as f:
                    return f.read(), f"copia de hace {edad / 3600:.0f} h (falló la descarga: {motivo})"
        except FileNotFoundError:
            pass
        return None, f"falló la descarga y no hay copia reciente ({motivo})"


def eventos_del_dia(datos, fecha):
    cal = icalendar.Calendar.from_ical(datos)
    ini = dt.datetime.combine(fecha, dt.time(), MADRID)
    fin = ini + dt.timedelta(days=1)
    return ini, recurring_ical_events.of(cal).between(ini, fin)


def a_minutos(valor, ini_dia):
    if not isinstance(valor, dt.datetime):
        valor = dt.datetime.combine(valor, dt.time())
    if valor.tzinfo is None:
        valor = valor.replace(tzinfo=MADRID)
    delta = valor.astimezone(MADRID) - ini_dia
    return max(0, min(1440, int(delta.total_seconds() // 60)))


def es_todo_el_dia(ev):
    return not isinstance(ev.get("DTSTART").dt, dt.datetime)


def bloques_trabajo(datos, fecha):
    """Reuniones, pausas y si hay ausencia de todo el día.

    - Ocupado o provisional (Busy, Tentative): reunión. Silencio durante, set
      suave antes y mini set al terminar.
    - Ausente (Away / OOF) con hora: pausa (comida, salir). Sin avisos ni
      antes, ni durante, ni después; al volver, el contador de rato sentada
      empieza de cero.
    - Ausente todo el día: día sin avisos de trabajo (vacaciones).
    """
    ini_dia, eventos = eventos_del_dia(datos, fecha)
    reuniones, pausas, ausencia = [], [], False
    for ev in eventos:
        if str(ev.get("STATUS", "")).upper() == "CANCELLED":
            continue
        estado = str(ev.get("X-MICROSOFT-CDO-BUSYSTATUS", "BUSY")).upper()
        transp = str(ev.get("TRANSP", "OPAQUE")).upper()
        if es_todo_el_dia(ev):
            if estado == "OOF":
                ausencia = True
            continue
        if transp == "TRANSPARENT" or estado not in ("BUSY", "TENTATIVE", "OOF"):
            continue
        a = a_minutos(ev.get("DTSTART").dt, ini_dia)
        b = a_minutos(ev.get("DTEND").dt if ev.get("DTEND") else ev.get("DTSTART").dt, ini_dia)
        if b > a:
            (pausas if estado == "OOF" else reuniones).append((a, b))
    pausas = unir(pausas)
    reuniones = restar(unir(reuniones), pausas)
    return reuniones, pausas, ausencia


def restar(bloques, quitar):
    """Quita de cada bloque los trozos que caen en 'quitar'."""
    res = []
    for a, b in bloques:
        trozos = [(a, b)]
        for qa, qb in quitar:
            nuevos = []
            for x, y in trozos:
                if qb <= x or qa >= y:
                    nuevos.append((x, y))
                    continue
                if x < qa:
                    nuevos.append((x, qa))
                if qb < y:
                    nuevos.append((qb, y))
            trozos = nuevos
        res.extend(trozos)
    return unir(res)


def bloques_personal(datos, fecha):
    """Ratos de proyectos personales (eventos con hora, opcionalmente filtrados por título)."""
    ini_dia, eventos = eventos_del_dia(datos, fecha)
    filtro = re.compile(PERSONAL_FILTRO, re.I) if PERSONAL_FILTRO else None
    bloques = []
    for ev in eventos:
        if es_todo_el_dia(ev) or str(ev.get("STATUS", "")).upper() == "CANCELLED":
            continue
        if filtro and not filtro.search(str(ev.get("SUMMARY", ""))):
            continue
        a = a_minutos(ev.get("DTSTART").dt, ini_dia)
        b = a_minutos(ev.get("DTEND").dt if ev.get("DTEND") else ev.get("DTSTART").dt, ini_dia)
        if b > a:
            bloques.append((a, b))
    return unir(bloques)


def unir(bloques):
    res = []
    for a, b in sorted(bloques):
        if res and a <= res[-1][1]:
            res[-1] = (res[-1][0], max(res[-1][1], b))
        else:
            res.append((a, b))
    return res


def franjas_silencio(bloques):
    franjas = list(bloques)
    while len(franjas) > MAX_FRANJAS:   # junta las dos más cercanas
        i = min(range(len(franjas) - 1), key=lambda k: franjas[k + 1][0] - franjas[k][1])
        franjas[i:i + 2] = [(franjas[i][0], franjas[i + 1][1])]
    return [{"desde": fmt(a), "hasta": fmt(b)} for a, b in franjas]


# ---------------------------------------------------------------- días

def dias_forzados():
    """dias.json opcional: {"casa": ["2026-12-09"], "oficina": ["2026-12-11"]}."""
    try:
        with open(DIAS_JSON, encoding="utf-8") as f:
            d = json.load(f)
        return set(d.get("casa", [])), set(d.get("oficina", []))
    except FileNotFoundError:
        return set(), set()
    except Exception as e:
        log(f"dias.json no es válido, se ignora ({type(e).__name__})")
        return set(), set()


def dia_en_casa(fecha):
    """True si es laborable en casa; motivo si no."""
    casa, oficina = dias_forzados()
    iso = fecha.isoformat()
    if iso in oficina:
        return False, "oficina (dias.json)"
    if iso in casa:
        return True, "casa (dias.json)"
    if fecha.weekday() not in lista_int(DIAS_LABORABLES):
        return False, "fin de semana"
    if fecha.weekday() in lista_int(DIAS_OFICINA):
        return False, "día de oficina"
    return True, "laborable en casa"


# ---------------------------------------------------------------- avisos

class Textos:
    """Cada mini set se compone con un ejercicio de cada grupo.

    Las familias de Hybrid Calisthenics (flexiones, tracciones, sentadillas,
    puentes, elevaciones y giros) usan el paso en que está la usuaria
    (nivel.json; si no hay, el «actual» de sets.json) y se mezclan con unos
    pocos extras. Normal: superior + abdomen + piernas + un estiramiento.
    Suave (antes de una reunión): un ejercicio suave de cada grupo. En un
    día no se repite un ejercicio de un grupo hasta haber usado todos.
    """

    ORDEN = {"normal": ["superior", "abdomen", "piernas", "estiramiento"],
             "suave": ["superior", "abdomen", "piernas"]}

    def __init__(self, fichero, fecha, fichero_nivel=None):
        with open(fichero, encoding="utf-8") as f:
            datos = json.load(f)
        self.problemas = []
        nivel = {}
        if fichero_nivel:
            try:
                with open(fichero_nivel, encoding="utf-8") as f:
                    nivel = json.load(f)
            except FileNotFoundError:
                pass
            except Exception as e:
                self.problemas.append(f"nivel.json no es válido, se ignora ({type(e).__name__})")
        normal = {g: list(l) for g, l in datos.get("extras", {}).items()}
        normal["estiramiento"] = list(datos.get("estiramiento", []))
        self.pasos = {}
        for nombre, fam in datos.get("familias", {}).items():
            pasos = {p["paso"]: p["textos"] for p in fam["pasos"]}
            paso = nivel.get(nombre, fam["actual"])
            if paso not in pasos:
                self.problemas.append(f"nivel.json: «{paso}» no es un paso de {nombre}; uso «{fam['actual']}»")
                paso = fam["actual"]
            self.pasos[nombre] = paso
            normal.setdefault(fam["grupo"], [])[:0] = pasos[paso]
        self.grupos = {"normal": normal, "suave": datos.get("suaves") or normal}
        self.normales, self.suaves = "normal", "suave"
        self.fecha = fecha.isoformat()
        self.usados = {}

    def _rng(self, minuto, tipo):
        return random.Random(f"{self.fecha}-{minuto}-{tipo}")

    def _set(self, modo, minuto):
        partes = []
        for grupo in self.ORDEN[modo]:
            lista = self.grupos[modo].get(grupo, [])
            if not lista:
                continue
            clave = (modo, grupo)
            usados = self.usados.setdefault(clave, set())
            libres = [e for e in lista if e not in usados] or lista
            if len(libres) == len(lista):
                usados.clear()
            e = self._rng(minuto, f"{modo}-{grupo}").choice(libres)
            usados.add(e)
            partes.append(e)
        if len(partes) > 1:
            texto = "; ".join(partes[:-1]) + "; y " + partes[-1]
        else:
            texto = "".join(partes)
        return texto[0].upper() + texto[1:] + "." if texto else ""

    def _elige(self, minuto, tipo, frases):
        return self._rng(minuto, tipo).choice(frases)

    def antes_reunion(self, minuto):
        intro = self._elige(minuto, "pre", [
            "Reunión en cinco minutos. Activación suave:",
            "Antes de la reunión, unos movimientos suaves:",
        ])
        return limitar(f"{intro} {self._set(self.suaves, minuto)}")

    def despues_reunion(self, minuto):
        intro = self._elige(minuto, "post", [
            "Reunión terminada. Arriba:",
            "Se acabó la reunión. Mini set:",
            "Fin de la reunión. A moverse:",
        ])
        return limitar(f"{intro} {self._set(self.normales, minuto)}")

    def mini_set(self, minuto):
        intro = self._elige(minuto, "set", [
            "Llevas un rato sin moverte. Mini set:",
            "Toca moverse. Mini set:",
            "Pausa activa:",
        ])
        return limitar(f"{intro} {self._set(self.normales, minuto)}")

    def cinta(self, minuto, libre, minutos, antes_de_reunion):
        if antes_de_reunion:
            frases = [
                "Tienes {libre} minutos hasta la reunión: {min} minutos de cinta.",
                "Hueco de {libre} minutos antes de la reunión. Cinta, {min} minutos.",
            ]
        else:
            frases = [
                "Buen momento para la cinta: {min} minutos.",
                "{min} minutos de cinta y sigues.",
                "A la cinta, {min} minutos.",
            ]
        f = self._elige(minuto, "cinta", frases)
        return limitar(f.format(libre=libre, min=minutos))

    def vuelta_pausa(self, minuto):
        intro = self._elige(minuto, "vuelta", [
            "De vuelta a la mesa. Antes de sentarte:",
            "Fin de la pausa. Mini set:",
        ])
        return limitar(f"{intro} {self._set(self.normales, minuto)}")

    def levantarse(self, minuto):
        return limitar(self._elige(minuto, "lev", [
            "Levántate y camina un minuto.",
            "Ponte de pie y estira los brazos un momento.",
            "Un minuto de pie antes de seguir.",
        ]))


def limitar(texto):
    return texto if len(texto) < MAX_TEXTO else texto[:MAX_TEXTO - 2].rstrip() + "…"


def calcular_avisos(fecha, ventanas, reuniones, textos, pausas=()):
    """Barre el día minuto a minuto y aplica las reglas."""
    activo = [False] * 1440
    for a, b in ventanas:
        for t in range(a, min(b, 1440)):
            activo[t] = True
    en_reunion = [False] * 1440
    for a, b in reuniones:
        for t in range(a, min(b, 1440)):
            en_reunion[t] = True
    inicios = sorted(a for a, _ in reuniones)
    finales = {b for _, b in reuniones}
    fin_pausas = {b for _, b in pausas}
    fin_ventana = {}
    for a, b in ventanas:
        for t in range(a, min(b, 1440)):
            fin_ventana[t] = b

    avisos = []
    ultimo_mov = None
    ultimo_aviso = -10_000
    ultima_pausa = None      # "cinta" o "set": se alternan

    def anadir(t, tipo, texto):
        nonlocal ultimo_aviso
        avisos.append({"hora": fmt(t), "tipo": tipo, "texto": texto})
        ultimo_aviso = t

    for t in range(1440):
        if not activo[t]:
            ultimo_mov = None
            continue
        if ultimo_mov is None:          # empieza una ventana: te acabas de sentar
            ultimo_mov = t
        if en_reunion[t]:
            continue
        if any(0 <= t - f < CORTESIA for f in finales):
            continue  # margen de cortesía: la reunión puede estar alargándose
        prox = next((a for a in inicios if a > t), None)
        limite = fin_ventana[t]
        libre = (min(prox, limite) if prox is not None else limite) - t
        separado = t - ultimo_aviso >= SEPARACION

        if prox is not None and prox - t == AVISO_ANTES and separado and t - ultimo_mov >= 20:
            anadir(t, "movilidad", textos.antes_reunion(t))
            ultimo_mov = t + DURACION_SET
        elif t in fin_pausas and separado and libre >= HUECO_SET:
            anadir(t, "movilidad", textos.vuelta_pausa(t))   # al volver de la comida
            ultimo_mov = t + DURACION_SET
        elif (t - CORTESIA) in finales and separado:
            if libre >= 10:
                anadir(t, "movilidad", textos.despues_reunion(t))
                ultimo_mov = t + DURACION_SET
            elif libre >= 3:
                anadir(t, "levantarse", textos.levantarse(t))
                ultimo_mov = t + 1
        elif t - ultimo_mov >= MIN_SENTADO and separado:
            reunion_cerca = prox is not None and prox <= limite and prox - t <= 45
            if libre >= HUECO_CINTA and ultima_pausa != "cinta":
                minutos = max(10, min(15, libre - 10))
                anadir(t, "cinta", textos.cinta(t, libre, minutos, reunion_cerca))
                ultimo_mov = t + minutos
                ultima_pausa = "cinta"
            elif libre >= HUECO_SET:
                anadir(t, "movilidad", textos.mini_set(t))
                ultimo_mov = t + DURACION_SET
                ultima_pausa = "set"
            elif libre >= 2:
                anadir(t, "levantarse", textos.levantarse(t))
                ultimo_mov = t + 1
        if len(avisos) >= MAX_AVISOS:
            break
    return avisos


def generar(fecha, args):
    """Devuelve (plan, resumen)."""
    en_casa, motivo = dia_en_casa(fecha)
    resumen = [f"{fecha.isoformat()}: {motivo}"]

    reuniones, pausas, ausencia = [], [], False
    datos, origen = obtener_ics("trabajo", ICS_TRABAJO_FILE, args.ics_trabajo, args.prueba)
    resumen.append(f"calendario de trabajo: {origen}")
    if datos:
        reuniones, pausas, ausencia = bloques_trabajo(datos, fecha)
    elif en_casa:
        # Sin saber cuándo hay reuniones no se escribe nada: el robot sigue con
        # lo que tenga (fichero manual o sus avisos de serie).
        resumen.append("día en casa sin calendario de trabajo: no se escribe avisos.json")
        return None, resumen
    if ausencia and en_casa:
        en_casa = False
        resumen.append("ausencia de todo el día en el calendario de trabajo")

    personales = []
    datos_p, origen_p = obtener_ics("personal", ICS_PERSONAL_FILE, args.ics_personal, args.prueba)
    resumen.append(f"calendario personal: {origen_p}")
    if datos_p:
        personales = bloques_personal(datos_p, fecha)

    # Horario y comida por día: VENTANA_VIERNES, COMIDA_VIERNES… mandan sobre
    # los generales (COMIDA_<DÍA> vacío = ese día sin pausa de comida).
    dia = DIAS_SEMANA[fecha.weekday()]
    ventana_dia = os.environ.get(f"VENTANA_{dia}", VENTANA_LABORABLE)
    comida_dia = os.environ.get(f"COMIDA_{dia}", COMIDA)
    ventanas = []
    if en_casa:
        a, b = ventana_dia.split("-")
        ventanas.append((hm(a), hm(b)))
        if ventana_dia != VENTANA_LABORABLE:
            resumen.append(f"horario de hoy: {ventana_dia}")
    COMIDA_HOY = comida_dia
    if en_casa and COMIDA_HOY:
        # Pausa de la comida por defecto, salvo que ese día haya un «Away» que
        # la toque: entonces mandan los «Away» de Outlook.
        ca, cb = (hm(x) for x in COMIDA_HOY.split("-"))
        if not any(a < cb and b > ca for a, b in pausas):
            pausas = unir(pausas + [(ca, cb)])
            reuniones = restar(reuniones, [(ca, cb)])
            resumen.append(f"comida por defecto: {COMIDA_HOY}")
        else:
            resumen.append("comida: la marca un «Away» de Outlook")
    ventanas = unir(ventanas + personales)
    if not en_casa:
        reuniones, pausas = [], []  # en la oficina o de vacaciones, el calendario de trabajo no cuenta
    ventanas = restar(ventanas, pausas)  # las pausas mandan, también sobre «Mesa»

    textos = Textos(SETS, fecha, NIVEL)
    resumen.extend(textos.problemas)
    resumen.append("pasos: " + ", ".join(f"{k} {v}" for k, v in textos.pasos.items()))
    avisos = calcular_avisos(fecha, ventanas, reuniones, textos, pausas)
    plan = {"fecha": fecha.isoformat()}
    if reuniones:
        plan["silencio"] = franjas_silencio(reuniones)
    plan["avisos"] = avisos
    resumen.append("ventanas: " + (", ".join(f"{fmt(a)}-{fmt(b)}" for a, b in ventanas) or "ninguna"))
    resumen.append("reuniones: " + (", ".join(f"{fmt(a)}-{fmt(b)}" for a, b in reuniones) or "ninguna"))
    resumen.append("pausas: " + (", ".join(f"{fmt(a)}-{fmt(b)}" for a, b in pausas) or "ninguna"))
    resumen.append(f"avisos: {len(avisos)}")
    return plan, resumen


# ---------------------------------------------------------------- escritura

def escribir_atomico(ruta, datos, modo):
    carpeta = os.path.dirname(ruta) or "."
    fd, tmp = tempfile.mkstemp(dir=carpeta, prefix=".tmp-", suffix=".part")
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(datos)
            f.flush()
            os.fsync(f.fileno())
        os.chmod(tmp, modo)
        os.replace(tmp, ruta)
    except BaseException:
        try:
            os.unlink(tmp)
        except FileNotFoundError:
            pass
        raise


MAX_BYTES = 15 * 1024


def serializar(plan):
    """Un aviso por línea: compacto y fácil de leer."""
    lineas = ["{" + f'"fecha":"{plan["fecha"]}",']
    if "silencio" in plan:
        lineas.append('"silencio":' + json.dumps(plan["silencio"], ensure_ascii=False, separators=(",", ":")) + ",")
    avisos = [json.dumps(a, ensure_ascii=False, separators=(",", ":")) for a in plan["avisos"]]
    lineas.append('"avisos":[' + ("\n " + ",\n ".join(avisos) + "\n" if avisos else "") + "]}")
    return ("\n".join(lineas) + "\n").encode("utf-8")


def leer(ruta):
    try:
        with open(ruta, "rb") as f:
            return f.read()
    except FileNotFoundError:
        return None


def huella(datos):
    return hashlib.sha256(datos).hexdigest() if datos is not None else None


def pasada(args):
    fecha = dt.date.fromisoformat(args.fecha) if args.fecha else dt.datetime.now(MADRID).date()
    plan, resumen = generar(fecha, args)
    if plan is None:
        if args.prueba:
            print("\n".join(resumen))
        else:
            avisar_una_vez("sin-trabajo", fecha, " | ".join(resumen))
        return
    nuevo = serializar(plan)
    while len(nuevo) >= MAX_BYTES and plan["avisos"]:   # el robot no lee ficheros de 16 KB o más
        plan["avisos"].pop()
        nuevo = serializar(plan)

    if args.prueba:
        print("\n".join(resumen))
        print()
        for a in plan["avisos"]:
            print(f"  {a['hora']}  {a['tipo']:<10} {a['texto']}")
        print()
        print(nuevo.decode("utf-8"))
        return

    estado_f = os.path.join(ESTADO_DIR, "estado.json")
    try:
        with open(estado_f, encoding="utf-8") as f:
            estado = json.load(f)
    except (FileNotFoundError, ValueError):
        estado = {}

    actual = leer(SALIDA)
    if actual == nuevo:
        if not os.path.exists(os.path.join(ESTADO_DIR, "historial", f"{fecha.isoformat()}.json")):
            guardar_historial(fecha, nuevo)
        return
    if actual is not None and huella(actual) != estado.get("huella"):
        try:
            fecha_actual = json.loads(actual).get("fecha")
        except Exception:
            fecha_actual = None
        if fecha_actual == fecha.isoformat():
            if estado.get("manual_avisado") != fecha.isoformat():
                log("avisos.json de hoy escrito a mano: no lo toco hasta mañana (bórralo para devolverme el control)")
                estado["manual_avisado"] = fecha.isoformat()
                guardar_estado(estado_f, estado)
            return

    escribir_atomico(SALIDA, nuevo, 0o644)
    guardar_historial(fecha, nuevo)
    estado["huella"] = huella(nuevo)
    guardar_estado(estado_f, estado)
    log("avisos.json actualizado | " + " | ".join(resumen))


def guardar_historial(fecha, datos):
    """Copia del plan del día en ESTADO_DIR/historial/AAAA-MM-DD.json.

    Se sobrescribe durante el día; al final queda el último plan, el que el
    robot tuvo. Se guarda un año.
    """
    carpeta = os.path.join(ESTADO_DIR, "historial")
    try:
        os.makedirs(carpeta, mode=0o700, exist_ok=True)
        escribir_atomico(os.path.join(carpeta, f"{fecha.isoformat()}.json"), datos, 0o600)
        limite = time.time() - 366 * 86400
        for nombre in os.listdir(carpeta):
            ruta = os.path.join(carpeta, nombre)
            if nombre.endswith(".json") and os.path.getmtime(ruta) < limite:
                os.unlink(ruta)
    except OSError as e:
        log(f"no se pudo guardar el historial ({type(e).__name__})")


def id_audio(texto):
    """FNV-1a de 64 bits del texto, igual que el robot y Piper."""
    h = 0xCBF29CE484222325
    for b in texto.encode("utf-8"):
        h = ((h ^ b) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{h:016x}"


def progreso(dias):
    """Qué se propuso (historial) y qué se respondió en el robot (registro de nginx)."""
    respuestas = {}
    try:
        with open(REGISTRO, encoding="utf-8", errors="replace") as f:
            for linea in f:
                m = re.match(r"\S+ /registro/(hecho|cancelado|sin_respuesta)/"
                             r"(\d{4}-\d\d-\d\d)/(\d\d:\d\d)/([0-9a-f]{16})$", linea.strip())
                if m:
                    respuestas[(m[2], m[3], m[4])] = m[1]  # si hay dos, manda la última
    except FileNotFoundError:
        print(f"(sin registro de respuestas en {REGISTRO})")
    hoy = dt.datetime.now(MADRID).date()
    total = {}
    for i in range(dias - 1, -1, -1):
        fecha = (hoy - dt.timedelta(days=i)).isoformat()
        try:
            with open(os.path.join(ESTADO_DIR, "historial", f"{fecha}.json"), encoding="utf-8") as f:
                avisos = json.load(f).get("avisos", [])
        except (FileNotFoundError, ValueError):
            avisos = []
        delDia = {k: v for k, v in respuestas.items() if k[0] == fecha}
        if not avisos and not delDia:
            continue
        print(f"{fecha}:")
        vistos = set()
        for a in avisos:
            clave = (fecha, a["hora"], id_audio(a["texto"]))
            vistos.add(clave)
            r = respuestas.get(clave, "-")
            total[r] = total.get(r, 0) + 1
            print(f"  {a['hora']}  {r:<13} {a['texto']}")
        for clave, r in sorted(delDia.items()):
            if clave not in vistos:
                total[r] = total.get(r, 0) + 1
                print(f"  {clave[1]}  {r:<13} (fuera del plan: set de reserva o avisos a mano)")
    print("total: " + (", ".join(f"{k} {v}" for k, v in sorted(total.items())) or "nada")
          + "   (- = sin respuesta apuntada: robot apagado, aviso saltado o firmware anterior)")


def avisar_una_vez(clave, fecha, mensaje):
    """Escribe un mensaje en el registro una vez al día, no cada 10 minutos."""
    ruta = os.path.join(ESTADO_DIR, "estado.json")
    try:
        with open(ruta, encoding="utf-8") as f:
            estado = json.load(f)
    except (FileNotFoundError, ValueError):
        estado = {}
    if estado.get(clave) != fecha.isoformat():
        log(mensaje)
        estado[clave] = fecha.isoformat()
        guardar_estado(ruta, estado)


def guardar_estado(ruta, estado):
    escribir_atomico(ruta, (json.dumps(estado) + "\n").encode("utf-8"), 0o600)


def main():
    p = argparse.ArgumentParser(description="Genera avisos.json para el Stack-chan.")
    p.add_argument("--prueba", action="store_true", help="enseña el plan, no escribe nada")
    p.add_argument("--fecha", help="fecha a calcular (AAAA-MM-DD); por defecto, hoy")
    p.add_argument("--ics-trabajo", help="usar un fichero ICS local en vez del enlace")
    p.add_argument("--ics-personal", help="usar un fichero ICS local en vez del enlace")
    p.add_argument("--bucle", action="store_true", help=f"repetir cada {INTERVALO} s")
    p.add_argument("--progreso", type=int, nargs="?", const=7, metavar="DIAS",
                   help="enseña qué ejercicios se hicieron (botones del robot) en los últimos DIAS días (7)")
    args = p.parse_args()
    if args.progreso:
        progreso(args.progreso)
        return
    if args.fecha and not args.prueba:
        p.error("--fecha solo se puede usar con --prueba")

    if not args.bucle:
        pasada(args)
        return
    log(f"arrancado: una pasada cada {INTERVALO} s")
    while True:
        try:
            pasada(args)
        except Exception as e:
            log(f"error en la pasada: {type(e).__name__}: {e}")
        time.sleep(INTERVALO)


if __name__ == "__main__":
    sys.exit(main())
