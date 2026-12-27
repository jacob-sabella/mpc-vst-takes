#!/usr/bin/env bash
# Development deploy to MPC OS 3.10.1 or later: copy the plugin folder from ./build.sh to a device over SSH and restart MPC.
# Save the project first: a restart loses unsaved changes. The copy it replaces goes to <drive-root>/takes-backups/.
#   scripts/deploy.sh <device-ip> <drive-root>        the drive MPC reads plugins from, e.g. /storage or /sdcard
set -euo pipefail
cd "$(dirname "$0")/.."
HOST="root@${1:?usage: scripts/deploy.sh <device-ip> <drive-root>}"
DRIVE="${2:?usage: scripts/deploy.sh <device-ip> <drive-root>}"; DRIVE="${DRIVE%/}"
NAME="jacob-sabella - VST - Takes"
[ -f "build/$NAME/plugin.json" ] && [ -f "build/$NAME/Plugin Skins/TUI.json" ] || { echo "run ./build.sh first" >&2; exit 1; }
scripts/check_binary.sh "build/$NAME"/VST/*.so

ssh "$HOST" "rm -rf '$DRIVE/takes-new' && mkdir -p '$DRIVE/takes-new'"
tar -C "build/$NAME" -cf - . | ssh "$HOST" "tar -C '$DRIVE/takes-new' -xf -"
ssh "$HOST" "set -e; TS=\$(date +%Y%m%d-%H%M%S); D='$DRIVE/VST2 Plugins/$NAME'
  test -f '$DRIVE/takes-new/plugin.json'
  systemctl stop acvs
  mkdir -p '$DRIVE/VST2 Plugins' '$DRIVE/takes-backups'
  if [ -d \"\$D\" ]; then mv \"\$D\" '$DRIVE/takes-backups/'\$TS; fi
  mv '$DRIVE/takes-new' \"\$D\"; sync
  systemctl start acvs; echo \"deployed to \$D (\$TS)\""
