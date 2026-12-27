#!/usr/bin/env bash
# vf-launcher.sh -- Linux 绿色便携包唯一用户启动入口。
# 直接启动与管理同目录的 linux_local_service（Linux 无 vf_service_guard）。
# 约定：LF 行尾；菜单项与子命令和 Windows 的 vf-launcher.bat 对称。

set -u

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SERVICE="$SCRIPT_DIR/linux_local_service"
TOOLS_DIR="$SCRIPT_DIR/tools"
PAIR_PY="$TOOLS_DIR/assistant_pair_nodes.py"
ADBOPS_PY="$TOOLS_DIR/assistant_adb_ops.py"
DEFAULT_PORT=8080

PROMPT_RESULT=""
RESOLVED_PORT="$DEFAULT_PORT"

print_usage() {
  cat <<'EOF'
用法: ./vf-launcher.sh [子命令] [参数...]

无参数运行时显示中文交互菜单：
  [1] 便携模式启动（默认推荐，自动打开浏览器）
  [2] 系统目录模式启动
  [3] 局域网安全模式启动（配合桌面助手）
  [4] 服务健康检查
  [5] 打开 Web 控制台
  [6] 桌面助手运维工具箱

子命令:
  portable [额外参数...]   便携模式启动（数据写入包内 data/，透传 --portable 与额外参数）
  system   [额外参数...]   系统目录模式启动（使用 $XDG_CONFIG_HOME/vf_service）
  lan --token <值> [额外参数...]
                           局域网安全模式：携带 --portable --host 0.0.0.0 启动；
                           未提供 --token 且未设置 VF_SERVICE_HTTP_AUTH_TOKEN 时拒绝启动
  health [port]            探测 /api/v1/health 与 /api/v1/acceleration（需要 curl）
  open   [port]            在默认浏览器打开 Web 控制台（无桌面环境时打印 URL）
  toolbox                  桌面助手运维工具箱

注意：lan 模式的 Bearer Token 仅通过环境变量 VF_SERVICE_HTTP_AUTH_TOKEN 传给服务，
      启动器不回显 Token，也不写入任何日志文件。
EOF
}

require_service() {
  if [ ! -f "$SERVICE" ]; then
    printf '错误：未找到同目录的 linux_local_service（%s），请确认已完整解压便携包。\n' "$SERVICE" >&2
    exit 1
  fi
  if [ ! -x "$SERVICE" ]; then
    chmod +x "$SERVICE" 2>/dev/null || true
  fi
  if [ ! -x "$SERVICE" ]; then
    printf '错误：%s 不可执行，请先执行 chmod +x 后重试。\n' "$SERVICE" >&2
    exit 1
  fi
}

prompt_line() {
  PROMPT_RESULT=""
  printf '%s' "$1"
  if ! IFS= read -r PROMPT_RESULT; then
    PROMPT_RESULT=""
  fi
}

validate_port() {
  case "$1" in
    ''|*[!0-9]*) return 1 ;;
  esac
  if [ "${#1}" -gt 10 ]; then
    return 1
  fi
  local value=$((10#$1))
  [ "$value" -ge 1 ] && [ "$value" -le 65535 ]
}

resolve_port() {
  RESOLVED_PORT="$DEFAULT_PORT"
  if [ $# -eq 0 ]; then
    return 0
  fi
  local candidate=""
  if [ $# -eq 1 ]; then
    case "$1" in
      --port=*) candidate="${1#--port=}" ;;
      --port)
        printf '错误：--port 缺少端口参数值。\n' >&2
        return 2
        ;;
      *) candidate="$1" ;;
    esac
  elif [ $# -eq 2 ] && [ "$1" = "--port" ]; then
    candidate="$2"
  else
    printf '错误：无效的端口参数，用法: health [port] 或 health --port 端口。\n' >&2
    return 2
  fi
  if ! validate_port "$candidate"; then
    printf '错误：端口必须是 1-65535 的整数。\n' >&2
    return 2
  fi
  RESOLVED_PORT="$((10#$candidate))"
  return 0
}

find_port_in_args() {
  local result="$DEFAULT_PORT"
  local candidate=""
  local -a args=()
  if [ $# -gt 0 ]; then
    args=("$@")
  fi
  local i=0
  while [ "$i" -lt "${#args[@]}" ]; do
    case "${args[$i]}" in
      --port)
        if [ $((i + 1)) -lt "${#args[@]}" ]; then
          candidate="${args[$((i + 1))]}"
          if validate_port "$candidate"; then
            result="$((10#$candidate))"
          fi
        fi
        i=$((i + 1))
        ;;
      --port=*)
        candidate="${args[$i]#--port=}"
        if validate_port "$candidate"; then
          result="$((10#$candidate))"
        fi
        ;;
    esac
    i=$((i + 1))
  done
  printf '%s' "$result"
}

print_lan_hint() {
  local port="$1"
  local ip=""
  if command -v hostname >/dev/null 2>&1; then
    local addrs=""
    addrs="$(hostname -I 2>/dev/null || true)"
    ip="${addrs%% *}"
  fi
  if [ -n "$ip" ]; then
    printf '局域网接入地址：http://%s:%s/（请先在桌面助手中配置同一 Bearer Token）\n' "$ip" "$port"
  else
    printf '局域网接入地址：http://<本机局域网 IP>:%s/（请先在桌面助手中配置同一 Bearer Token）\n' "$port"
  fi
}

cmd_portable() {
  require_service
  exec "$SERVICE" --portable "$@"
}

cmd_system() {
  require_service
  # 系统目录模式必须真正落到宿主机配置目录，避免外部 VF_SERVICE_DATA_DIR 造成半便携状态。
  unset VF_SERVICE_DATA_DIR
  exec "$SERVICE" "$@"
}

cmd_lan() {
  local token="${VF_SERVICE_HTTP_AUTH_TOKEN:-}"
  local -a extra=()
  while [ $# -gt 0 ]; do
    case "$1" in
      --token)
        if [ $# -lt 2 ] || [ -z "$2" ]; then
          printf '错误：--token 缺少 Bearer Token 参数值，已拒绝启动。\n' >&2
          exit 2
        fi
        token="$2"
        shift 2
        ;;
      --token=*)
        token="${1#--token=}"
        if [ -z "$token" ]; then
          printf '错误：--token 缺少 Bearer Token 参数值，已拒绝启动。\n' >&2
          exit 2
        fi
        shift
        ;;
      *)
        extra+=("$1")
        shift
        ;;
    esac
  done
  if [ -z "$token" ]; then
    printf '错误：局域网安全模式必须提供 Bearer Token（--token 参数或环境变量 VF_SERVICE_HTTP_AUTH_TOKEN），已拒绝启动。\n' >&2
    exit 2
  fi
  export VF_SERVICE_HTTP_AUTH_TOKEN="$token"
  require_service
  local hint_port=""
  hint_port="$(find_port_in_args ${extra[@]+"${extra[@]}"})"
  printf '局域网安全模式：监听 0.0.0.0，实际端口 %s（默认 %s）；Bearer Token 仅经环境变量传递，不回显也不写日志。\n' "$hint_port" "$DEFAULT_PORT"
  print_lan_hint "$hint_port"
  if [ "${#extra[@]}" -gt 0 ]; then
    exec "$SERVICE" --portable --host 0.0.0.0 "${extra[@]}"
  fi
  exec "$SERVICE" --portable --host 0.0.0.0
}

cmd_health() {
  if ! resolve_port "$@"; then
    return 2
  fi
  local port="$RESOLVED_PORT"
  if ! command -v curl >/dev/null 2>&1; then
    printf '错误：未找到 curl，无法探测健康检查端点，请先安装 curl。\n' >&2
    return 1
  fi
  local health_url="http://127.0.0.1:${port}/api/v1/health"
  local accel_url="http://127.0.0.1:${port}/api/v1/acceleration"
  printf '正在探测 %s ...\n' "$health_url"
  if ! curl -fsS --max-time 3 "$health_url"; then
    printf '\n健康检查失败：无法访问 %s ，服务可能尚未启动。\n' "$health_url" >&2
    return 1
  fi
  printf '\n'
  printf '正在探测 %s ...\n' "$accel_url"
  if ! curl -fsS --max-time 3 "$accel_url"; then
    printf '\n加速状态检查失败：无法访问 %s 。\n' "$accel_url" >&2
    return 1
  fi
  printf '\n健康检查通过。\n'
  return 0
}

cmd_open() {
  if ! resolve_port "$@"; then
    return 2
  fi
  local port="$RESOLVED_PORT"
  local url="http://127.0.0.1:${port}/"
  if command -v xdg-open >/dev/null 2>&1 && { [ -n "${DISPLAY:-}" ] || [ -n "${WAYLAND_DISPLAY:-}" ]; }; then
    if xdg-open "$url" >/dev/null 2>&1; then
      printf '已在默认浏览器打开 %s\n' "$url"
      return 0
    fi
  fi
  printf '未检测到可用桌面环境，请在浏览器中手动打开：%s\n' "$url"
  return 0
}

find_python() {
  if command -v python3 >/dev/null 2>&1; then
    printf 'python3'
    return 0
  fi
  if command -v python >/dev/null 2>&1; then
    printf 'python'
    return 0
  fi
  return 1
}

cmd_toolbox() {
  local py=""
  if ! py="$(find_python)"; then
    printf '错误：未找到 python3/python，无法运行桌面助手运维工具箱。\n' >&2
    return 1
  fi
  local choice=""
  local serial=""
  local out_dir=""
  local config_path=""
  while true; do
    printf '\n===== 桌面助手运维工具箱 =====\n'
    printf '  [1] 生成三节点 PSK 配对包\n'
    printf '  [2] ADB :5555 前置检查\n'
    printf '  [3] 开通 Device Owner\n'
    printf '  [4] 紧急 ADB 逃生解锁\n'
    printf '  [5] 导入节点配置\n'
    printf '  [0] 返回\n'
    printf '请选择: '
    if ! IFS= read -r choice; then
      printf '\n'
      return 0
    fi
    case "$choice" in
      1)
        if [ ! -f "$PAIR_PY" ]; then
          printf '错误：未找到 %s，请确认包内 tools/ 目录完整。\n' "$PAIR_PY" >&2
          continue
        fi
        prompt_line "配对包输出目录，直接回车使用 $SCRIPT_DIR/data/assistant/pairing: "
        out_dir="$PROMPT_RESULT"
        if [ -z "$out_dir" ]; then
          out_dir="$SCRIPT_DIR/data/assistant/pairing"
        fi
        mkdir -p "$out_dir"
        "$py" "$PAIR_PY" --out-dir "$out_dir"
        ;;
      2|3|4)
        if [ ! -f "$ADBOPS_PY" ]; then
          printf '错误：未找到 %s，请确认包内 tools/ 目录完整。\n' "$ADBOPS_PY" >&2
          continue
        fi
        prompt_line "请输入 ADB 设备序列号，例如 192.168.5.2:5555: "
        serial="$PROMPT_RESULT"
        if [ -z "$serial" ]; then
          printf '错误：设备序列号不能为空。\n' >&2
          continue
        fi
        case "$choice" in
          2) "$py" "$ADBOPS_PY" verify --serial "$serial" ;;
          3) "$py" "$ADBOPS_PY" provision --serial "$serial" ;;
          4) "$py" "$ADBOPS_PY" emergency-unlock --serial "$serial" ;;
        esac
        ;;
      5)
        if [ ! -f "$ADBOPS_PY" ]; then
          printf '错误：未找到 %s，请确认包内 tools/ 目录完整。\n' "$ADBOPS_PY" >&2
          continue
        fi
        prompt_line "请输入 ADB 设备序列号，例如 192.168.5.2:5555: "
        serial="$PROMPT_RESULT"
        if [ -z "$serial" ]; then
          printf '错误：设备序列号不能为空。\n' >&2
          continue
        fi
        prompt_line "请输入本地 node_import.json 路径: "
        config_path="$PROMPT_RESULT"
        if [ -z "$config_path" ]; then
          printf '错误：配置文件路径不能为空。\n' >&2
          continue
        fi
        "$py" "$ADBOPS_PY" import-node-config --serial "$serial" --config "$config_path"
        ;;
      0) return 0 ;;
      *) printf '无效选项：%s\n' "$choice" >&2 ;;
    esac
  done
}

generate_token() {
  local token=""
  if command -v openssl >/dev/null 2>&1; then
    token="$(openssl rand -hex 16 2>/dev/null || true)"
    if [ -n "$token" ]; then
      printf '%s' "$token"
      return 0
    fi
  fi
  if [ -r /dev/urandom ]; then
    token="$(LC_ALL=C tr -dc 'A-Za-z0-9' < /dev/urandom | head -c 32 || true)"
    if [ -n "$token" ]; then
      printf '%s' "$token"
      return 0
    fi
  fi
  return 1
}

wait_for_health() {
  local port="${1:-$DEFAULT_PORT}"
  if ! command -v curl >/dev/null 2>&1; then
    return 1
  fi
  local tries=0
  while [ "$tries" -lt 20 ]; do
    if curl -fsS --max-time 1 "http://127.0.0.1:${port}/api/v1/health" >/dev/null 2>&1; then
      return 0
    fi
    tries=$((tries + 1))
    sleep 1
  done
  return 1
}

cmd_portable_auto_open() {
  require_service
  "$SERVICE" --portable &
  local pid=$!
  if wait_for_health "$DEFAULT_PORT"; then
    cmd_open "$DEFAULT_PORT"
  else
    printf '警告：服务未在预期时间内就绪，请查看上方服务输出；稍后可在浏览器打开 http://127.0.0.1:%s/\n' "$DEFAULT_PORT" >&2
  fi
  wait "$pid"
}

cmd_lan_interactive() {
  printf '请输入 Bearer Token，直接回车自动生成 32 字符随机 Token（输入不回显）: '
  local token=""
  if ! IFS= read -rs token; then
    token=""
  fi
  printf '\n'
  if [ -z "$token" ]; then
    if ! token="$(generate_token)"; then
      printf '\n错误：无法生成随机 Token，已拒绝启动。\n' >&2
      return 2
    fi
    printf '\n已生成随机 32 字符 Token，仅通过环境变量传递给服务，不回显也不写日志。\n'
  fi
  if [ -z "$token" ]; then
    printf '错误：Token 不能为空，已拒绝启动。\n' >&2
    return 2
  fi
  export VF_SERVICE_HTTP_AUTH_TOKEN="$token"
  cmd_lan
}

show_menu() {
  printf '\n========== 视觉识别本地服务 便携包启动器 ==========\n'
  printf '  [1] 便携模式启动（默认推荐，自动打开浏览器）\n'
  printf '  [2] 系统目录模式启动\n'
  printf '  [3] 局域网安全模式启动（配合桌面助手）\n'
  printf '  [4] 服务健康检查\n'
  printf '  [5] 打开 Web 控制台\n'
  printf '  [6] 桌面助手运维工具箱\n'
  printf '  [0] 退出\n'
}

interactive_menu() {
  local choice=""
  while true; do
    show_menu
    printf '请输入选项编号: '
    if ! IFS= read -r choice; then
      printf '\n'
      return 0
    fi
    case "$choice" in
      1) cmd_portable_auto_open ;;
      2)
        require_service
        unset VF_SERVICE_DATA_DIR
        "$SERVICE" || true
        ;;
      3) cmd_lan_interactive ;;
      4) cmd_health "$DEFAULT_PORT" || true ;;
      5) cmd_open "$DEFAULT_PORT" ;;
      6) cmd_toolbox || true ;;
      0) return 0 ;;
      *) printf '无效选项：%s\n' "$choice" >&2 ;;
    esac
  done
}

main() {
  if [ $# -eq 0 ]; then
    interactive_menu
    return 0
  fi
  local cmd="$1"
  shift
  case "$cmd" in
    portable) cmd_portable "$@" ;;
    system) cmd_system "$@" ;;
    lan) cmd_lan "$@" ;;
    health) cmd_health "$@" ;;
    open|web) cmd_open "$@" ;;
    toolbox|tools) cmd_toolbox "$@" ;;
    menu) interactive_menu ;;
    -h|--help|help) print_usage ;;
    *)
      printf '错误：未知子命令 %s\n' "$cmd" >&2
      print_usage >&2
      return 2
      ;;
  esac
}

main "$@"
