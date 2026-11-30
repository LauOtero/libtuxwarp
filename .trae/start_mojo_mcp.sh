#!/bin/bash
# Recibimos el workspace como primer argumento
WORKSPACE_DIR="$1"

# Definimos la ruta al python de pixi de forma relativa al workspace
PYTHON_EXEC="$WORKSPACE_DIR/.pixi/envs/default/bin/python"

# Ejecutamos el servidor
exec "$PYTHON_EXEC" "$WORKSPACE_DIR/.trae/mcp/mojo_server.py" \
  --workspace "$WORKSPACE_DIR" \
  --timeout 900 \
  --backend auto \
  --log-level info