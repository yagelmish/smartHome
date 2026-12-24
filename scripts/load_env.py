import os
import sys

Import("env")

REQUIRED_STR_VARS = [
    "WIFI_SSID",
    "WIFI_PASSWORD",
    "MQTT_BROKER_IP",
    "MQTT_USER",
    "MQTT_PASSWORD",
]

OPTIONAL_STR_VARS = {
    "OTA_PASSWORD": "",
}

OPTIONAL_INT_VARS = {
    "MQTT_PORT": 1883,
}


def parse_dotenv(filepath):
    values = {}
    if not os.path.isfile(filepath):
        return values

    with open(filepath, "r", encoding="utf-8") as f:
        for raw_line in f:
            line = raw_line.strip()
            if not line or line.startswith("#"):
                continue
            if line.startswith("export "):
                line = line[len("export "):].strip()
            if "=" not in line:
                continue

            key, val = line.split("=", 1)
            key = key.strip()
            val = val.strip()

            # Strip surrounding matching quotes if present
            if len(val) >= 2 and val[0] == val[-1] and val[0] in ('"', "'"):
                val = val[1:-1]

            values[key] = val

    return values


project_dir = env.subst("$PROJECT_DIR")
dotenv_path = os.path.join(project_dir, ".env")
dotenv_values = parse_dotenv(dotenv_path)


def get_var(name, default=None):
    # OS environment variables override .env values (useful for CI/CD)
    if name in os.environ:
        return os.environ[name]
    if name in dotenv_values:
        return dotenv_values[name]
    return default


missing = []
defines = []

for var_name in REQUIRED_STR_VARS:
    val = get_var(var_name)
    if val is None or val == "":
        missing.append(var_name)
    else:
        defines.append((var_name, env.StringifyMacro(val)))

for var_name, default_val in OPTIONAL_STR_VARS.items():
    val = get_var(var_name, default_val)
    defines.append((var_name, env.StringifyMacro(val)))

for var_name, default_val in OPTIONAL_INT_VARS.items():
    raw_val = get_var(var_name, str(default_val))
    try:
        int_val = int(raw_val)
    except (TypeError, ValueError):
        sys.stderr.write(
            f"[load_env.py] Error: {var_name} must be an integer, got '{raw_val}'.\n"
        )
        if not env.IsIntegrationDump():
            env.Exit(1)
        int_val = default_val
    defines.append((var_name, int_val))

if missing:
    msg = (
        "\n[load_env.py] Missing required environment variables: "
        + ", ".join(missing)
        + "\nCopy '.env.example' to '.env' in the project root and fill in your credentials.\n"
    )
    sys.stderr.write(msg)
    if not env.IsIntegrationDump():
        env.Exit(1)

if defines:
    env.Append(CPPDEFINES=defines)
