# Read-only MCP front for OpenMessage (see server.py, setup-openmessage.sh).
FROM python:3.13.18-slim@sha256:8ecf205d1da0963036b80808e1d91b2a92c6eb305ecf9e663b5b4934e33d0f1f
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir --root-user-action=ignore -r requirements.txt
COPY server.py .
USER nobody
CMD ["python", "server.py"]
