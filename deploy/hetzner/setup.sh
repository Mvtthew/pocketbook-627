#!/usr/bin/env bash
# One-time setup of a fresh Ubuntu 24.04 VM for the dashboard server.
# Run as root:  sudo bash setup.sh
# Safe to run again: every step checks or overwrites its own state.
set -euo pipefail

if [[ $EUID -ne 0 ]]; then
  echo "Run as root (sudo bash $0)" >&2
  exit 1
fi

. /etc/os-release
if [[ "${ID:-}" != "ubuntu" ]]; then
  echo "Warning: written for Ubuntu 24.04, this is ${PRETTY_NAME:-unknown}" >&2
fi

export DEBIAN_FRONTEND=noninteractive

echo "==> Base packages"
apt-get update -q
apt-get install -y -q ca-certificates curl ufw openssl

echo "==> Docker apt repository"
install -m 0755 -d /etc/apt/keyrings
if [[ ! -s /etc/apt/keyrings/docker.asc ]]; then
  curl -fsSL https://download.docker.com/linux/ubuntu/gpg -o /etc/apt/keyrings/docker.asc
fi
chmod a+r /etc/apt/keyrings/docker.asc
cat > /etc/apt/sources.list.d/docker.sources <<SRC
Types: deb
URIs: https://download.docker.com/linux/ubuntu
Suites: ${UBUNTU_CODENAME:-$VERSION_CODENAME}
Components: stable
Architectures: $(dpkg --print-architecture)
Signed-By: /etc/apt/keyrings/docker.asc
SRC
rm -f /etc/apt/sources.list.d/docker.list  # older one-line format, if present

echo "==> Docker Engine and compose plugin"
apt-get update -q
apt-get install -y -q docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
systemctl enable --now docker

echo "==> Firewall (ufw): allow 22/tcp and 80/tcp only"
ufw default deny incoming
ufw default allow outgoing
ufw allow 22/tcp
ufw allow 80/tcp
ufw --force enable
ufw status verbose

# Note: ports published by Docker bypass ufw's INPUT rules. Only 80 is published
# (compose.yaml), so this matches the rules above; use a Hetzner Cloud Firewall
# as well if you want filtering in front of the VM.

ip=$(curl -fsS4 --max-time 5 https://api.ipify.org 2>/dev/null || hostname -I | awk '{print $1}')
cat <<NEXT

Done. Docker $(docker --version | awk '{print $3}' | tr -d ,) and $(docker compose version --short) are installed.

Next steps (in the repo's deploy/hetzner folder):
  1. cp .env.example .env
  2. Put a token in .env:  sed -i "s/^API_TOKEN=.*/API_TOKEN=\$(openssl rand -hex 32)/" .env
  3. docker compose up -d --build
  4. curl http://${ip}/api/health      # expect {"ok":true}
  5. On the device, in pbmonitor/pbmonitor.cfg:  server_url = http://${ip}
NEXT
