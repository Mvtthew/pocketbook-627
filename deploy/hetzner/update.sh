#!/usr/bin/env bash
# Update the dashboard server on the Hetzner VM from your machine.
#
#   ./deploy/hetzner/update.sh root@<IP>      (or set PBM_HOST=root@<IP>)
#   PBM_SSH_KEY=~/.ssh/my_rsa ./deploy/hetzner/update.sh root@<IP>   (ssh -i <key>)
#
# If the VM has a git clone in /opt/pocketbook-627 it runs `git pull` there,
# otherwise it rsyncs this working copy over (keeping the VM's .env). Then it
# rebuilds and restarts the container and checks /api/health.
set -euo pipefail

HOST="${1:-${PBM_HOST:-}}"
REMOTE_DIR="${PBM_REMOTE_DIR:-/opt/pocketbook-627}"
if [[ -z "$HOST" ]]; then
  echo "usage: $0 user@host   (or set PBM_HOST)" >&2
  exit 2
fi

SSH=(ssh)
if [[ -n "${PBM_SSH_KEY:-}" ]]; then
  SSH=(ssh -i "$PBM_SSH_KEY" -o IdentitiesOnly=yes)
fi

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

if "${SSH[@]}" "$HOST" "test -d '$REMOTE_DIR/.git'"; then
  echo "==> git pull on $HOST:$REMOTE_DIR"
  if [[ -n "$(git -C "$REPO_ROOT" status --porcelain)" || -n "$(git -C "$REPO_ROOT" log '@{u}..' 2>/dev/null)" ]]; then
    echo "warning: local changes not committed/pushed are NOT deployed (the VM pulls from the remote)" >&2
  fi
  "${SSH[@]}" "$HOST" "cd '$REMOTE_DIR' && git pull --ff-only"
else
  echo "==> rsync $REPO_ROOT -> $HOST:$REMOTE_DIR"
  rsync -az --delete -e "${SSH[*]}" \
    --exclude .git --exclude node_modules --exclude dist --exclude 'device/build-*' \
    --exclude .env --exclude device/pbmonitor.cfg \
    "$REPO_ROOT/" "$HOST:$REMOTE_DIR/"
fi

echo "==> rebuild and restart"
"${SSH[@]}" "$HOST" "cd '$REMOTE_DIR/deploy/hetzner' && docker compose up -d --build && docker image prune -f >/dev/null"

echo "==> health check"
IP="${HOST#*@}"
for _ in $(seq 1 15); do
  if curl -fsS --max-time 3 "http://$IP/api/health" >/dev/null 2>&1; then
    echo "ok: http://$IP/api/health"
    exit 0
  fi
  sleep 2
done
echo "health check failed; logs: ${SSH[*]} $HOST 'cd $REMOTE_DIR/deploy/hetzner && docker compose logs --tail 50'" >&2
exit 1
