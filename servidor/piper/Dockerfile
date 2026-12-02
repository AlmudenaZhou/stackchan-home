# Piper (voz local) + ffmpeg para convertir a OGG/Opus, que es lo que reproduce el robot.
FROM python:3.12-slim
RUN apt-get update && apt-get install -y --no-install-recommends ffmpeg ca-certificates \
    && rm -rf /var/lib/apt/lists/*
RUN pip install --no-cache-dir piper-tts==1.3.0
ARG VOZ=es_ES-davefx-medium
ENV VOZ=${VOZ}
# La voz se descarga al construir la imagen: después el contenedor no necesita internet.
RUN mkdir -p /voces && cd /voces && python3 -m piper.download_voices "${VOZ}"
COPY voz.py /voz.py
CMD ["python3", "-u", "/voz.py"]
