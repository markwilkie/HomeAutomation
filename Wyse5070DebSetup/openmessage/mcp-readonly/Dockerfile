# Read-only MCP front for OpenMessage (see server.py, setup-openmessage.sh).
FROM python:3.13.18-slim@sha256:168d3a5d10f2152f8e8d77b6843ac82c22a846cfefeef7afdf9aa630404e82a7
WORKDIR /app
COPY requirements.txt .
RUN pip install --no-cache-dir --root-user-action=ignore -r requirements.txt
COPY server.py .
USER nobody
CMD ["python", "server.py"]
