import os
import re

Import("env")

project_dir = env.get("PROJECT_DIR", ".")
env_files = [
    os.path.join(project_dir, ".env"),
    os.path.join(project_dir, "azure", ".env")
]

config = {}

for env_file in env_files:
    if os.path.isfile(env_file):
        try:
            with open(env_file, "r", encoding="utf-8") as f:
                for line in f:
                    line = line.strip()
                    if not line or line.startswith("#"):
                        continue
                    if "=" in line:
                        k, v = line.split("=", 1)
                        k = k.strip()
                        v = v.strip().strip("'\"")
                        if k and v and k not in config:
                            config[k] = v
        except Exception as e:
            print(f"[load_env.py] Warning: Could not read {env_file}: {e}")

# Parse connection string if direct parameters not provided
conn_str = config.get("GROUND_STATION_CONNECTION_STRING") or config.get("IOTHUB_DEVICE_CONNECTION_STRING")
if conn_str:
    parts = dict(re.findall(r"([^=;]+)=([^;]+)", conn_str))
    if "HostName" in parts and "IOTHUB_HOSTNAME" not in config:
        config["IOTHUB_HOSTNAME"] = parts["HostName"]
    if "DeviceId" in parts and "IOTHUB_DEVICE_ID" not in config:
        config["IOTHUB_DEVICE_ID"] = parts["DeviceId"]
    if "SharedAccessKey" in parts and "IOTHUB_DEVICE_KEY" not in config:
        config["IOTHUB_DEVICE_KEY"] = parts["SharedAccessKey"]

target_keys = [
    "WIFI_SSID",
    "WIFI_PASSWORD",
    "IOTHUB_HOSTNAME",
    "IOTHUB_DEVICE_ID",
    "IOTHUB_DEVICE_KEY",
]

for key in target_keys:
    if key in config and config[key]:
        val = config[key]
        # In SCons, tuple (KEY, env.StringifyMacro(val)) safely stringifies for C++
        env.Append(CPPDEFINES=[(key, env.StringifyMacro(val))])
        print(f"[load_env.py] Injected {key} from .env")
