# stackchan-plan

Genera `/mnt/datos/stackchan/avisos.json` cada 10 minutos a partir de dos calendarios ICS. El robot lo lee como siempre (nginx, puerto 8090) y Piper pone la voz.

## Qué hace

- **Calendario de trabajo** (Outlook, publicado con «Can view when I'm busy»): según cómo se muestre cada evento (**Show as**):
  - **Busy / Tentative** (reuniones y bloques para concentrarse): sin avisos durante, set suave 5 minutos antes y mini set **5 minutos después de terminar** (margen de cortesía por si se alarga; `CORTESIA` en `compose.yaml`). Van también a `silencio`.
  - **Away** con hora (salir un rato, una comida distinta): sin avisos antes ni durante; al terminar, un mini set de vuelta a la mesa (si hay al menos 8 minutos libres). También manda sobre «Mesa».
- **Viernes:** avisos de 8:00 a 15:00 y sin pausa de comida (`VENTANA_VIERNES` y `COMIDA_VIERNES` en `compose.yaml`; vale igual para cualquier día: `VENTANA_LUNES`, `COMIDA_JUEVES`…).
- **Comida:** los días en casa, sin avisos de 13:30 a 16:00 y un mini set a las 16:00 (`COMIDA` en `compose.yaml`; `""` la quita). Si ese día hay un **Away** de Outlook que toque esa franja, la comida por defecto no se aplica y mandan los Away.
  - **Away** de todo el día (vacaciones): como un día de oficina.
  - **Free** y **Working elsewhere**: no cuentan.
- **Calendario personal** (opcional; mejor uno dedicado, por ejemplo «Mesa»): cada evento es un rato en la mesa con proyectos personales. Durante esos ratos también hay avisos, cualquier día y a cualquier hora.
- **Días laborables en casa** (lunes, jueves y viernes): avisos de 8:00 a 18:00. Fuera de esa franja, solo durante los eventos de «Mesa».
- **Martes, miércoles y fines de semana:** solo durante los eventos del calendario personal. Si no hay, `"avisos": []` y el robot no dice nada.
- **Ausencia de todo el día** en el calendario de trabajo (vacaciones): como un día de oficina.
- **`dias.json`** (opcional, en la carpeta compartida `stackchan`): `{"casa": ["2026-12-09"], "oficina": ["2026-12-11"]}` cambia un día concreto.

Reglas: set suave 5 minutos antes de una reunión (si no te has movido en los últimos 20); mini set al terminarla (o levantarse si la siguiente está muy cerca); tras 50 minutos sin moverte, cinta (10–15 minutos, si hay 25 libres) o mini set, alternando. Cada mini set se compone con **un ejercicio de cada grupo**: superior, abdomen, piernas y un estiramiento. Los ejercicios salen de las **familias de Hybrid Calisthenics** de `sets.json` (flexiones, tracciones, elevaciones, giros, sentadillas y puentes), cada una en el paso en que estás, más unos pocos extras (gusanos, hollow hold, gateo de oso, bestia a cangrejo, sentadillas con salto). **Subir de paso:** `nivel.json` en la carpeta compartida `stackchan` (por ejemplo `{"flexiones": "estrechas"}`; los nombres de los pasos están en `sets.json`); se lee en cada pasada, sin reiniciar nada. Si un nombre no existe, se usa el «actual» y sale en el registro. Antes de una reunión, uno suave de cada grupo de `suaves`. En un día no se repite un ejercicio de un grupo hasta haber usado todos. Cambiar ejercicios: editar `sets.json` y `docker compose up -d --build` (cada texto, como mucho unas 45 letras). Los textos salen iguales en cada pasada del mismo día, así que Piper no repite trabajo.

## Cuando algo falla

- Si no se puede descargar un calendario, usa la última copia buena (hasta 14 días). Las reuniones recurrentes siguen saliendo bien.
- Un día en casa sin calendario de trabajo (sin enlace ni copia) **no escribe nada**: el robot sigue con lo que tenga.
- Si alguien sube a mano un `avisos.json` con la fecha de hoy, el script no lo toca hasta el día siguiente. Para devolverle el control: borrar ese `avisos.json`.
- Si el servidor está apagado, el robot usa sus avisos de serie (a las :55).

## Ficheros

| Dónde | Qué |
|---|---|
| `stackchan-home/servidor/plan/` | Este código (`plan.py`, `sets.json`, `Dockerfile`, `compose.yaml`, `prueba/`) |
| `/root/stackchan-plan/ics_trabajo`, `ics_personal` (CT 100) | Los enlaces de los calendarios. Secretos: dueño 1002, permisos 400, carpeta 700. **Nunca en el repositorio ni en la carpeta compartida.** |
| `/mnt/datos/stackchan-plan/estado/` | Copias de los calendarios, `estado.json` y `historial/AAAA-MM-DD.json` (el plan de cada día, un año; permisos 700) |
| `/mnt/datos/stackchan/avisos.json` | El resultado |

## Comandos (CT 100, en esta carpeta)

```
docker compose run --rm plan python3 /app/plan.py --prueba                       # plan de hoy, sin escribir
docker compose run --rm plan python3 /app/plan.py --prueba --fecha 2026-12-04    # otro día
docker compose run --rm plan python3 /app/plan.py --prueba --fecha 2026-12-04 --ics-trabajo /app/prueba/outlook.ics --ics-personal /app/prueba/personal.ics
docker compose up -d --build        # arrancar o aplicar cambios
docker logs stackchan-plan          # registro (nunca enseña los enlaces)
```

Cambiar un enlace (no queda en el historial):

```
read -rsp 'Enlace: ' U; echo; printf '%s\n' "$U" > /root/stackchan-plan/ics_trabajo; unset U
```

El contenedor relee los enlaces en cada pasada: no hace falta reiniciarlo.

## Deshacer

```
cd /mnt/datos/stackchan-fw/stackchan-home/servidor/plan && docker compose down && docker rmi stackchan-plan:local
cp -p /root/stackchan-plan/avisos.json.antes /mnt/datos/stackchan/avisos.json   # si había copia
rm -r /root/stackchan-plan /mnt/datos/stackchan-plan
```

Y despublicar los calendarios (Outlook web: Settings → Calendar → Shared calendars → Unpublish; Google: Reset en la dirección secreta).

## Qué ejercicios se han hecho (botones del robot)

Desde el 14 de diciembre, la tarjeta de aviso del robot tiene dos botones, **Hecho** y **Cancelar** (Cancelar también corta la voz). Si no se toca, a los 5 minutos se cierra sola y cuenta como `sin_respuesta`. El robot lo apunta con un `GET /registro/<respuesta>/<fecha>/<hora>/<id>` al nginx, que solo escribe una línea en `/mnt/datos/stackchan-plan/registro/registro.log` (montado aquí en solo lectura). El plan de cada día queda en `estado/historial/AAAA-MM-DD.json`.

Para verlo junto (CT 100, en `servidor/plan`):

```
docker compose run --rm plan python3 /app/plan.py --progreso      # últimos 7 días
docker compose run --rm plan python3 /app/plan.py --progreso 30
```

Cada aviso sale con `hecho`, `cancelado`, `sin_respuesta` o `-` (no hay respuesta apuntada: robot apagado, aviso saltado o firmware anterior). El `id` es la huella FNV-1a del texto, la misma del audio de Piper.
