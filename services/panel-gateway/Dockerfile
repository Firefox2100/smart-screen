# Panel gateway image. Build from this directory:
#   docker build -t panel-gateway .
# Configuration is environment variables only (see README.md); nothing site-specific is baked in.
FROM python:3.12-slim

COPY --from=ghcr.io/astral-sh/uv:0.9 /uv /usr/local/bin/uv

ENV UV_COMPILE_BYTECODE=1 UV_LINK_MODE=copy UV_PROJECT_ENVIRONMENT=/opt/venv \
    PYTHONUNBUFFERED=1 PATH="/opt/venv/bin:$PATH"

WORKDIR /app
COPY pyproject.toml uv.lock ./
RUN uv sync --locked --no-dev --no-install-project

COPY *.py ./
RUN rm -f test_*.py && useradd --system --no-create-home gateway
USER gateway

CMD ["python", "gateway.py"]
