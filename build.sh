#!/bin/sh
# Builds the plugin folder for both MPC generations with the official SDK (the submodule in vendor/, or MPC_SDK).
# Needs Pillow for the skin (tools/requirements.txt); set PYTHON to an interpreter that has it. Arguments go to the SDK.
set -e
cd "$(dirname "$0")"
SDK=${MPC_SDK:-$PWD/vendor/mpc-plugin-builder-sdk}
PYTHON=${PYTHON:-python3}
"$PYTHON" "$SDK/tools/build.py" . --target native --no-ui --no-validate > /dev/null
"$PYTHON" tools/make_skin.py "$SDK" build/params.json
"$PYTHON" "$SDK/tools/build.py" . "$@"
