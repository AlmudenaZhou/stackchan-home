"""Genera la voz de los avisos y del resumen del Stack-chan con Piper.

Cada 20 s lee avisos.json y resumen.json de /datos. Por cada texto que no tenga
audio todavía, crea /datos/audio/<id>.ogg (Opus, 16 kHz, mono). <id> son los
16 dígitos hexadecimales del hash FNV-1a de 64 bits del texto en UTF-8; el
firmware calcula lo mismo para saber qué fichero pedir.
Los audios que ya no se usan se borran a los 7 días.
"""
import json
import os
import subprocess
import tempfile
import time
from pathlib import Path

DATOS = Path("/datos")
AUDIO = DATOS / "audio"
VOZ = os.environ.get("VOZ", "es_ES-davefx-medium")
MODELO = Path("/voces") / f"{VOZ}.onnx"
DIAS_LIMPIEZA = 7
# Límites de texto en caracteres, iguales que kMaxCaracteresAviso y kMaxCaracteresResumen
# del firmware (home_plan.cpp): si no coinciden, el robot pide otro identificador.
MAX_CARACTERES_AVISO = 300
MAX_CARACTERES_RESUMEN = 2000


def fnv1a64(texto: str) -> str:
    h = 0xCBF29CE484222325
    for b in texto.encode("utf-8"):
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{h:016x}"


def textos() -> list[str]:
    salida = []
    for nombre, clave in (("avisos.json", "avisos"), ("resumen.json", None)):
        f = DATOS / nombre
        try:
            doc = json.loads(f.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if clave is None:
            t = doc.get("texto")
            if isinstance(t, str) and t.strip():
                salida.append(t[:MAX_CARACTERES_RESUMEN])
        else:
            for a in doc.get(clave) or []:
                if isinstance(a, dict) and a.get("modo") == "pantalla":
                    continue  # solo pantalla: el robot no lo dice, no hace falta audio
                t = a.get("texto") if isinstance(a, dict) else None
                if isinstance(t, str) and t.strip():
                    salida.append(t[:MAX_CARACTERES_AVISO])
    return salida


def generar(texto: str, destino: Path) -> None:
    with tempfile.TemporaryDirectory() as tmp:
        wav = Path(tmp) / "voz.wav"
        subprocess.run(
            ["python3", "-m", "piper", "-m", str(MODELO), "-f", str(wav), "--", texto],
            check=True, capture_output=True,
        )
        parcial = destino.with_suffix(".ogg.tmp")
        subprocess.run(
            ["ffmpeg", "-y", "-loglevel", "error", "-i", str(wav), "-ar", "16000", "-ac", "1",
             "-c:a", "libopus", "-b:a", "24k", "-frame_duration", "60", "-application", "voip",
             "-f", "ogg", str(parcial)],
            check=True,
        )
        parcial.replace(destino)  # aparece de golpe: el robot nunca ve un fichero a medias


def limpiar(usados: set[str]) -> None:
    limite = time.time() - DIAS_LIMPIEZA * 86400
    for f in AUDIO.glob("*.ogg"):
        if f.stem not in usados and f.stat().st_mtime < limite:
            f.unlink(missing_ok=True)


def main() -> None:
    AUDIO.mkdir(exist_ok=True)
    print(f"voz: {VOZ}", flush=True)
    while True:
        usados = set()
        for t in textos():
            ident = fnv1a64(t)
            usados.add(ident)
            destino = AUDIO / f"{ident}.ogg"
            if destino.exists():
                continue
            try:
                generar(t, destino)
                print(f"generado {destino.name}: {t[:60]}", flush=True)
            except subprocess.CalledProcessError as e:
                print(f"error con «{t[:40]}»: {e.stderr[-300:] if e.stderr else e}", flush=True)
        limpiar(usados)
        time.sleep(20)


if __name__ == "__main__":
    main()
