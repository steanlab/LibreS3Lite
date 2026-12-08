FROM python:3.12-slim

WORKDIR /app

COPY scripts/requirements.txt ./
RUN pip install --no-cache-dir -r requirements.txt

COPY scripts/picooc_bia.py scripts/mqtt_bia_bridge.py ./

ENV PROFILES_PATH=/data/profiles.json
VOLUME ["/data"]

CMD ["python", "-u", "mqtt_bia_bridge.py"]
