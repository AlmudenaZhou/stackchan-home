# Generador de avisos.json para el Stack-chan.
# Parte de la misma imagen que ya hay en el CT 100 (python:3.13-bookworm).
FROM python:3.13-bookworm
RUN pip install --no-cache-dir icalendar==7.3.2 recurring-ical-events==3.8.2
WORKDIR /app
COPY plan.py sets.json /app/
COPY prueba /app/prueba
RUN python3 -m py_compile /app/plan.py
USER 1002:1002
CMD ["python3", "/app/plan.py", "--bucle"]
