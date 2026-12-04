# Running the dashboard server on Hetzner Cloud

This runs `server/` in Docker on a small Hetzner Cloud VM (Ubuntu 24.04, x86
or ARM) on port 80. The PocketBook connects to it over plain HTTP at the VM's
public IP.

> **Security: the traffic is unencrypted HTTP.** Anyone who knows the IP can
> read the dashboard (`/api/state`, `/api/events`, `/api/map.gray`), and anyone
> on the network path can read or change the traffic, including the
> `API_TOKEN` sent with each POST. The token only stops other people from
> **writing** widgets. Put nothing on the dashboard that you would not show
> publicly. HTTPS is out of scope here (the device app talks plain HTTP).

Files in this folder:

| File | |
|---|---|
| `setup.sh` | One-time VM setup: Docker Engine + compose plugin from Docker's apt repo, ufw allowing 22/tcp and 80/tcp |
| `compose.yaml` | Builds `../../server`, publishes `80:8080`, `restart: unless-stopped`, healthcheck on `/api/health` |
| `.env.example` | Every setting the server reads, with defaults. Copy to `.env` (gitignored) |

## 1. Create the server (Hetzner Console)

1. <https://console.hetzner.cloud> → your project → **Add Server**.
2. **Location:** an EU one (Falkenstein, Nuremberg or Helsinki).
3. **Image:** Ubuntu 24.04.
4. **Type:** the smallest shared vCPU type (e.g. CX22 on x86 or CAX11 on
   ARM). Both work: the image builds for amd64 and arm64.
5. **SSH key:** add your public key (`cat ~/.ssh/id_ed25519.pub`). Password
   login is then off.
6. Create it and note the **public IPv4**, below `IP`.

Optional, recommended: **Firewalls → Create Firewall** with inbound rules
TCP 22 and TCP 80 (any source, or just your own IP for 22), and apply it to
the server. It filters before traffic reaches the VM, and it also covers the
port Docker publishes (Docker's port rules bypass ufw on the VM).

## 2. Copy the repo to the VM

Either clone it on the VM:

```sh
ssh root@IP
apt-get update && apt-get install -y git
git clone <your repo URL> /opt/pocketbook-627
```

or copy it from your machine (without build output):

```sh
rsync -az --delete --exclude node_modules --exclude dist --exclude 'device/build-*' \
  --exclude .env ./ root@IP:/opt/pocketbook-627/
```

Only `server/` and `deploy/` are needed on the VM.

## 3. Install Docker and the firewall

```sh
ssh root@IP
cd /opt/pocketbook-627/deploy/hetzner
bash setup.sh
```

The script can be run again at any time. It prints the next steps at the end.

## 4. Configure and start

```sh
cd /opt/pocketbook-627/deploy/hetzner
cp .env.example .env
sed -i "s/^API_TOKEN=.*/API_TOKEN=$(openssl rand -hex 32)/" .env
chmod 600 .env
nano .env                       # optional: title, weather place, map area ...
docker compose up -d --build
```

The first build takes a few minutes. Check:

```sh
docker compose ps               # STATUS should become "healthy"
curl http://IP/api/health       # {"ok":true}
curl http://IP/api/state | head -c 300
```

Test a write (from anywhere; take the token from `.env`):

```sh
curl -X POST -H "Authorization: Bearer $TOKEN" -d '{"value":"1"}' http://IP/api/tiles/hello   # 201
curl -X POST -d '{"value":"1"}' http://IP/api/tiles/hello                                    # 401
```

## 5. Point the device at it

In the device's `pbmonitor/pbmonitor.cfg` (on the USB drive):

```
server_url = http://IP
```

No port is needed (80 is the HTTP default). Restart the app on the device.

## Updating

From your machine, in the repo root:

```sh
./deploy/hetzner/update.sh root@IP      # or: PBM_HOST=root@IP ./deploy/hetzner/update.sh
PBM_SSH_KEY=~/.ssh/my_rsa ./deploy/hetzner/update.sh root@IP   # use a specific key (ssh -i)
```

If the VM has a git clone it runs `git pull` there, so commit and push first.
Otherwise it rsyncs your working copy, keeping the VM's `.env`. It then rebuilds,
restarts and checks `/api/health`.

By hand on the VM:

```sh
cd /opt/pocketbook-627
git pull                        # or rsync again from your machine
cd deploy/hetzner
docker compose up -d --build
docker image prune -f           # optional: drop old images
```

After editing only `.env`, `docker compose up -d` is enough (it recreates the
container with the new settings).

## Logs

```sh
cd /opt/pocketbook-627/deploy/hetzner
docker compose logs -f          # follow
docker compose logs --since 1h  # last hour
```

Logs are rotated by Docker (3 × 10 MB). If `API_TOKEN` is empty, the log
starts with a warning that POST is open.

## Stopping

```sh
docker compose down
```
