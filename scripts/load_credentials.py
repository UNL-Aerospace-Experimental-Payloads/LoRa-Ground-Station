"""Generate a private firmware header from the ground station's local .env."""

from pathlib import Path

Import("env")

env_path = Path(env.subst("$PROJECT_DIR")) / ".env"
build_dir = Path(env.subst("$BUILD_DIR"))
settings = {}

if env_path.is_file():
    for raw_line in env_path.read_text(encoding="utf-8-sig").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        name, separator, value = line.partition("=")
        if separator:
            value = value.strip()
            if len(value) >= 2 and value[0] in {"'", '"'} and value[-1] == value[0]:
                value = value[1:-1]
            settings[name.strip()] = value

connection = {}
for part in settings.get("GROUND_STATION_CONNECTION_STRING", "").split(";"):
    name, separator, value = part.partition("=")
    if separator:
        connection[name.strip()] = value.strip()

for setting, field in {
    "IOTHUB_HOSTNAME": "HostName",
    "IOTHUB_DEVICE_ID": "DeviceId",
    "IOTHUB_DEVICE_KEY": "SharedAccessKey",
}.items():
    if not settings.get(setting) and connection.get(field):
        settings[setting] = connection[field]

lines = ["#pragma once"]
for name in (
    "WIFI_SSID",
    "WIFI_PASSWORD",
    "WIFI_EAP_USERNAME",
    "WIFI_EAP_IDENTITY",
    "IOTHUB_HOSTNAME",
    "IOTHUB_DEVICE_ID",
    "IOTHUB_DEVICE_KEY",
):
    if name in settings:
        # Use byte escapes so quotes, backslashes, and UTF-8 pass through C++ unchanged.
        value = "".join(f"\\{byte:03o}" for byte in settings[name].encode("utf-8"))
        lines.append(f'#define {name} "{value}"')

header = build_dir / "ground_station_credentials.h"
contents = "\n".join(lines) + "\n"
build_dir.mkdir(parents=True, exist_ok=True)
if not header.exists() or header.read_text(encoding="ascii") != contents:
    header.write_text(contents, encoding="ascii")

env.Append(CPPPATH=[str(build_dir)])
