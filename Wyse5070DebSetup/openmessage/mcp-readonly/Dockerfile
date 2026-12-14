# Read-only MCP front for OpenMessage (see server.py, setup-openmessage.sh).
FROM python:3.13.9-slim@sha256:326df678c20c78d465db501563f3492d17c42a4afe33a1f2bf5406a1d56b0e86
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir --root-user-action=ignore -r requirements.txt
COPY server.py .
USER nobody
CMD ["python", "server.py"]
