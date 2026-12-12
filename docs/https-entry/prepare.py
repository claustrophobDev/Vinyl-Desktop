"""Prepare two direct Vinyl profiles for one HTTPS endpoint."""
import argparse
import json
import re
from pathlib import Path
from uuid import uuid4

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("domain", help="DNS name pointing to your server")
parser.add_argument("directory", type=Path, help="new private output directory")
args = parser.parse_args()
domain = args.domain.lower()
labels = domain.split(".")
if len(domain) > 253 or len(labels) < 2 or not all(
    re.fullmatch(r"[a-z0-9](?:[a-z0-9-]{0,61}[a-z0-9])?", label) for label in labels
):
    parser.error("expected a DNS name, without a scheme, port or path")

templates = Path(__file__).resolve().parent
config = json.loads((templates / "xray.json").read_text(encoding="utf-8"))
client = str(uuid4())
primary = config["inbounds"][0]
primary["settings"]["clients"] = [{"id": client}]
config["inbounds"].append({
    "listen": "127.0.0.1", "port": 11084, "protocol": "vless",
    "settings": primary["settings"],
    "streamSettings": {"network": "ws", "wsSettings": {"path": "/socket"}},
})
front = (templates / "Caddyfile").read_text(encoding="utf-8").replace("{$VINYL_DOMAIN}", domain)
marker = "\thandle {"
if front.count(marker) != 1:
    raise ValueError("expected one website handler in Caddyfile")
front = front.replace(marker, "\t@socket path /socket\n\thandle @socket {\n\t\treverse_proxy 127.0.0.1:11084\n\t}\n\n" + marker)
base = f"vless://{client}@{domain}:443?encryption=none&security=tls&sni={domain}"
profiles = [
    base + "&type=xhttp&mode=packet-up&path=%2Fconnect#Vinyl-XHTTP",
    base + "&type=ws&path=%2Fsocket#Vinyl-WebSocket",
]

args.directory.mkdir(mode=0o700, parents=False, exist_ok=False)
for name, content in (
    ("Caddyfile", front), ("xray.json", json.dumps(config, indent=2)),
    ("subscription.txt", "\n".join(profiles)),
):
    (args.directory / name).write_text(content.rstrip() + "\n", encoding="utf-8")
