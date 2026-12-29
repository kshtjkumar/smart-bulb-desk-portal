#!/usr/bin/env bash
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [[ -x "$HOME/.local/bin/uv" ]]; then
  UV_BIN="$HOME/.local/bin/uv"
elif command -v uv >/dev/null 2>&1; then
  UV_BIN="$(command -v uv)"
else
  echo "ERROR: uv binary not found" >&2
  exit 1
fi

if [[ -f "$REPO_ROOT/.flash_boards.env" && ! -L "$REPO_ROOT/.flash_boards.env" ]]; then
  while IFS='=' read -r _k _v || [[ -n "$_k" ]]; do
    _k="${_k%$'\r'}"
    _v="${_v%$'\r'}"
    _k="${_k#"${_k%%[![:space:]]*}"}"
    _k="${_k%"${_k##*[![:space:]]}"}"
    [[ -z "$_k" || "$_k" == \#* ]] && continue
    _v="${_v%%#*}"
    _v="${_v#"${_v%%[![:space:]]*}"}"
    _v="${_v%"${_v##*[![:space:]]}"}"
    case "$_v" in
      \"*\") _v="${_v#\"}"; _v="${_v%\"}" ;;
      \'*\') _v="${_v#\'}"; _v="${_v%\'}" ;;
    esac
    case "$_k" in
      ESP1_MAC) ESP1_MAC="${ESP1_MAC:-$_v}" ;;
      ESP2_MAC) ESP2_MAC="${ESP2_MAC:-$_v}" ;;
    esac
  done < "$REPO_ROOT/.flash_boards.env"
fi
ESP1_MAC="$(printf '%s' "${ESP1_MAC:-}" | tr '[:upper:]' '[:lower:]')"
ESP2_MAC="$(printf '%s' "${ESP2_MAC:-}" | tr '[:upper:]' '[:lower:]')"

usage() {
  cat <<'EOF'
Usage: ./flash.sh <command> [--port /dev/cu.xxx|/dev/ttyACM0] [--force]

Commands:
  check      Identify connected ESP chip, MAC, flash size, and assigned role
  hotspot    Build and flash ESP #1 NAT Hotspot (esp_hotspot/)
  notifier   Build and flash ESP #2 Bulb Notifier (esp_notifier/)
  monitor    Open 115200 baud serial monitor on the connected ESP

Options:
  --port DEV Override USB serial port (default: auto-detect single USB ESP port on macOS/Linux)
  --force    Allow flashing ESP #1 <-> ESP #2 even if MAC belongs to the other role
  -h, --help Show this help
EOF
}

validate_port() {
  local p="$1"
  if [[ "$p" == *".."* ]] || [[ ! "$p" =~ ^/dev/(cu\.[A-Za-z0-9._-]+|tty\.[A-Za-z0-9._-]+|tty(ACM|USB)[0-9]+|serial/by-id/[A-Za-z0-9._:-]+)$ ]]; then
    echo "ERROR: Invalid serial port path '$p'" >&2
    exit 1
  fi
  if [[ ! -e "$p" ]]; then
    echo "ERROR: Serial port '$p' does not exist" >&2
    exit 1
  fi
}

detect_port() {
  local -a matches=()
  local pat
  shopt -s nullglob
  for pat in /dev/cu.usbmodem* /dev/cu.usbserial* /dev/cu.SLAB_USBtoUART* /dev/cu.wchusbserial* /dev/ttyACM* /dev/ttyUSB*; do
    matches+=("$pat")
  done
  shopt -u nullglob

  if (( ${#matches[@]} == 0 )); then
    echo "ERROR: No ESP USB serial port found (/dev/cu.usbmodem*, /dev/cu.usbserial*, /dev/ttyACM*, /dev/ttyUSB*)." >&2
    echo "Plug an ESP32 into USB (on Linux ensure dialout/uucp group), or pass --port <device>." >&2
    exit 1
  fi
  if (( ${#matches[@]} > 1 )); then
    echo "ERROR: Multiple USB serial ports detected:" >&2
    printf '  %s\n' "${matches[@]}" >&2
    echo "Unplug the other ESP or pass --port <device> so the right board is flashed." >&2
    exit 1
  fi
  printf '%s\n' "${matches[0]}"
}

run_esptool_flash_id() {
  local port="$1"
  local cached_esptool="$HOME/.platformio/packages/tool-esptool/esptool"
  if [[ -x "$cached_esptool" ]]; then
    "$cached_esptool" --port "$port" flash-id
  else
    "$UV_BIN" run --offline --python 3.12 --with esptool esptool --port "$port" flash-id 2>/dev/null || \
      "$UV_BIN" run --python 3.12 --with esptool esptool --port "$port" flash-id
  fi
}

run_pio() {
  if "$UV_BIN" run --offline --python 3.12 --with platformio pio --version >/dev/null 2>&1; then
    exec "$UV_BIN" run --offline --python 3.12 --with platformio pio "$@"
  else
    exec "$UV_BIN" run --python 3.12 --with platformio pio "$@"
  fi
}

probe_chip_and_mac() {
  local port="$1"
  local out chip mac flash
  out="$(run_esptool_flash_id "$port" 2>&1)" || {
    echo "$out" >&2
    echo "ERROR: Failed to probe ESP on $port" >&2
    exit 1
  }
  chip="$(printf '%s\n' "$out" | awk -F': ' '/Detecting chip type\.\.\./ {print $2; exit}' | tr -d '\r')"
  if [[ -z "$chip" ]]; then
    chip="$(printf '%s\n' "$out" | awk -F'Chip type:' '/Chip type:/ {print $2; exit}' | sed 's/ (.*//; s/^[[:space:]]*//; s/[[:space:]]*$//' | tr -d '\r')"
  fi
  mac="$(printf '%s\n' "$out" | awk -F'MAC:' '/^MAC:/ {print $2; exit}' | tr -d ' \r' | tr '[:upper:]' '[:lower:]')"
  flash="$(printf '%s\n' "$out" | awk -F'Detected flash size:' '/Detected flash size:/ {print $2; exit}' | tr -d ' \r')"
  printf '%s|%s|%s\n' "$chip" "$mac" "$flash"
}

describe_role() {
  local mac="$1"
  if [[ -n "$ESP1_MAC" && "$mac" == "$ESP1_MAC" ]]; then
    printf 'ESP #1 (NAT Hotspot)'
  elif [[ -n "$ESP2_MAC" && "$mac" == "$ESP2_MAC" ]]; then
    printf 'ESP #2 (Bulb Notifier)'
  else
    printf 'New/Replacement ESP'
  fi
}

if (( $# == 0 )); then
  usage
  exit 1
fi

CMD="$1"
shift

if [[ "$CMD" == "-h" || "$CMD" == "--help" ]]; then
  usage
  exit 0
fi

PORT=""
FORCE=0

while (( $# > 0 )); do
  case "$1" in
    --port)
      if (( $# < 2 )); then
        echo "ERROR: --port requires a device path" >&2
        exit 1
      fi
      PORT="$2"
      shift 2
      ;;
    --force)
      FORCE=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "ERROR: Unknown argument '$1'" >&2
      usage >&2
      exit 1
      ;;
  esac
done

case "$CMD" in
  check|hotspot|notifier|monitor)
    ;;
  *)
    echo "ERROR: Unknown command '$CMD'" >&2
    usage >&2
    exit 1
    ;;
esac

if [[ -z "$PORT" ]]; then
  PORT="$(detect_port)"
fi
validate_port "$PORT"

if [[ "$CMD" == "monitor" ]]; then
  echo "Opening 115200 serial monitor on $PORT (Ctrl+C to exit)..."
  run_pio device monitor --port "$PORT" --baud 115200
fi

INFO="$(probe_chip_and_mac "$PORT")"
IFS='|' read -r CHIP MAC FLASH <<< "$INFO"
ROLE="$(describe_role "$MAC")"

echo "Port:  $PORT"
echo "Chip:  ${CHIP:-unknown}"
echo "MAC:   ${MAC:-unknown}"
echo "Flash: ${FLASH:-unknown}"
echo "Role:  $ROLE"

if [[ "$CMD" == "check" ]]; then
  exit 0
fi

if [[ "$CMD" == "hotspot" ]]; then
  if [[ ! -f "$REPO_ROOT/esp_hotspot/include/secrets.h" ]]; then
    echo "ERROR: Missing $REPO_ROOT/esp_hotspot/include/secrets.h (copy from secrets.h.example first)" >&2
    exit 1
  fi
  if [[ -n "$ESP2_MAC" && "$MAC" == "$ESP2_MAC" && "$FORCE" -ne 1 ]]; then
    echo "REFUSING: $PORT is ESP #2 ($MAC). Pass --force if you really want to overwrite it with hotspot firmware." >&2
    exit 1
  fi
  case "$CHIP" in
    ESP32-C3)
      ENV_NAME="esp32-c3-devkitm-1"
      ;;
    ESP32-S3)
      ENV_NAME="esp32-s3-devkitc-1"
      ;;
    *)
      echo "ERROR: Unsupported chip '$CHIP' for esp_hotspot (expected ESP32-C3 or ESP32-S3)" >&2
      exit 1
      ;;
  esac
  echo "Flashing esp_hotspot [$ENV_NAME] to $PORT..."
  run_pio run -d "$REPO_ROOT/esp_hotspot" -e "$ENV_NAME" -t upload --upload-port "$PORT"
fi

if [[ "$CMD" == "notifier" ]]; then
  if [[ ! -f "$REPO_ROOT/esp_notifier/include/secrets.h" ]]; then
    echo "ERROR: Missing $REPO_ROOT/esp_notifier/include/secrets.h (copy from secrets.h.example first)" >&2
    exit 1
  fi
  if [[ -n "$ESP1_MAC" && "$MAC" == "$ESP1_MAC" && "$FORCE" -ne 1 ]]; then
    echo "REFUSING: $PORT is ESP #1 ($MAC). Pass --force if you really want to overwrite it with notifier firmware." >&2
    exit 1
  fi
  case "$CHIP" in
    ESP32-S3)
      ENV_NAME="esp32-s3-devkitc-1"
      ;;
    ESP32-C3)
      ENV_NAME="esp32-c3-devkitm-1"
      ;;
    ESP32)
      ENV_NAME="esp32dev"
      ;;
    *)
      echo "ERROR: Unsupported chip '$CHIP' for esp_notifier (expected ESP32-S3, ESP32-C3, or ESP32)" >&2
      exit 1
      ;;
  esac
  echo "Validating and syncing bulb_config.json -> esp_notifier/include/bulb_config.h..."
  python3 -B "$REPO_ROOT/tools/sync_config.py"
  echo "Flashing esp_notifier [$ENV_NAME] to $PORT..."
  run_pio run -d "$REPO_ROOT/esp_notifier" -e "$ENV_NAME" -t upload --upload-port "$PORT"
fi
