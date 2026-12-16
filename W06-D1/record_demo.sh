#!/usr/bin/env bash
# W06-D2 同屏录屏：x11grab 录桌面 → drawtext 烧中文字幕 → palette 两步法转 gif。
# 用法：在 Ubuntu 22.04 桌面上、把 Gazebo 窗口与浏览器 noVNC 窗口摆好后执行：
#   ./record_demo.sh          # 默认录 45 秒（打卡要求 30–60 秒）
#   ./record_demo.sh 30       # 录 30 秒
#
# 判据（脚本末尾会打印）：demo.gif 存在、MIME 为 GIF、ffprobe 时长接近录制秒数。
# 注意：x11grab 只能抓 X11 会话；Wayland 登录下会抓成黑屏，见教程常见错误。

set -euo pipefail

DURATION="${1:-45}"
FPS=12
SCALE_W=960
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "${HERE}"

RAW="demo_raw.mp4"
SUBBED="demo_subbed.mp4"
PALETTE="palette.png"
GIF="demo.gif"
CAP="captions.txt"

echo "[1/6] 前置检查 ..."
for cmd in ffmpeg ffprobe xdpyinfo fc-match; do
  if ! command -v "${cmd}" >/dev/null 2>&1; then
    echo "缺少 ${cmd}，先 apt 安装：sudo apt install -y ffmpeg x11-utils fontconfig" >&2
    exit 1
  fi
done
if [[ "${XDG_SESSION_TYPE:-x11}" == "wayland" ]]; then
  echo "当前是 Wayland 会话，x11grab 会抓黑屏。请在登录界面选 Ubuntu on Xorg 后重登。" >&2
  exit 1
fi
if [[ ! -f "${CAP}" ]]; then
  echo "找不到字幕文件 ${CAP}，先把 captions.txt 放到本目录。" >&2
  exit 1
fi

echo "[2/6] 探测中文字体 ..."
# 关键：从 fc-list :lang=zh 的【实际列表】取路径，绝不用 fc-match ':lang=zh'。
# fontconfig 官方：匹配"总是返回一个字体，但不保证它和请求有任何相似之处"。
# fc-match 的 lang 是弱绑定、权重低于 family，即便系统有中文字体也可能回退到
# DejaVu Sans（实测踩过）。fc-list :lang=zh 只列真正支持中文的字体，取第一个必是中文体。
# 注意：这里用 awk 'NR==1{print}' 而不是 head -n 1。
# 在 set -o pipefail 下，head 读一行就退出会让 fc-list 收到 SIGPIPE（管道返回 141），
# 进而被 set -e 静默杀掉脚本——本机装了整套 Noto CJK（输出几十行）时必踩。
# awk 会把 stdin 读完再退出，不会触发 SIGPIPE；|| true 是双保险，判空在下面显式做。
FONT_FILE="$(fc-list :lang=zh -f '%{file}\n' 2>/dev/null | awk 'NR==1{print}' || true)"
if [[ -z "${FONT_FILE}" || ! -f "${FONT_FILE}" ]]; then
  echo "系统没有任何支持中文的字体，先装一个：sudo apt install -y fonts-wqy-zenhei" >&2
  exit 1
fi
FONT_FAM="$(fc-list :lang=zh -f '%{family}\n' 2>/dev/null | awk 'NR==1{print}' || true)"
echo "    fontfile = ${FONT_FILE}"
echo "    fontfam  = ${FONT_FAM}"

echo "[3/6] 探测屏幕分辨率 ..."
# xdpyinfo 失败时管道返回非零，set -euo pipefail 会直接杀掉脚本、连下面的提示都到不了。
# 用 || true 兜住，再显式判空给出可操作诊断（Wayland / DISPLAY 未设是最常见两种）。
if [[ -z "${DISPLAY:-}" ]]; then
  echo "DISPLAY 未设置：当前不在可用的 X11 图形会话里。若用 Wayland，注销后在登录界面选 Ubuntu on Xorg 重登。" >&2
  exit 1
fi
RES="$(xdpyinfo 2>/dev/null | awk '/dimensions:/{print $2}' || true)"
if [[ -z "${RES}" ]]; then
  echo "xdpyinfo 读不到分辨率（DISPLAY=${DISPLAY}，XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-未设置}）。" >&2
  echo "常见原因：Wayland 会话没 X server、DISPLAY 指向错误、或没装 x11-utils。检查：echo \$DISPLAY；echo \$XDG_SESSION_TYPE。" >&2
  exit 1
fi
echo "    screen = ${RES}"
echo "    请在 5 秒内切到已摆好 Gazebo（左）+ 浏览器 noVNC（右）的桌面 ..."
sleep 5

echo "[4/6] x11grab 录屏 ${DURATION} 秒 ..."
ffmpeg -y -video_size "${RES}" -framerate 25 -f x11grab -i :0.0+0,0 \
  -t "${DURATION}" -c:v libx264 -preset veryfast -crf 23 -pix_fmt yuv420p "${RAW}"

echo "[5/6] drawtext 烧录中文字幕 ..."
ffmpeg -y -i "${RAW}" \
  -vf "drawtext=fontfile='${FONT_FILE}':textfile='${CAP}':expansion=none:fontsize=24:fontcolor=white:box=1:boxcolor=black@0.55:boxborderw=12:x=36:y=36:line_spacing=12" \
  -c:v libx264 -preset veryfast -crf 23 -pix_fmt yuv420p "${SUBBED}"

echo "[6/6] palette 两步法转 gif（${FPS} fps / 宽 ${SCALE_W}）..."
ffmpeg -y -i "${SUBBED}" \
  -vf "fps=${FPS},scale=${SCALE_W}:-1:flags=lanczos,palettegen=stats_mode=diff" "${PALETTE}"
ffmpeg -y -i "${SUBBED}" -i "${PALETTE}" \
  -lavfi "fps=${FPS},scale=${SCALE_W}:-1:flags=lanczos[x];[x][1:v]paletteuse=dither=sierra2_4a" \
  -loop 0 "${GIF}"

echo "----- 判据 -----"
file "${GIF}"
ffprobe -v error -show_entries format=duration,size -of default=noprint_wrappers=1 "${GIF}"
ls -lh "${RAW}" "${SUBBED}" "${GIF}"
echo "----- 抽首帧人工看字幕（可选）-----"
echo "ffmpeg -y -i ${GIF} -frames:v 1 /tmp/w06d2_frame.png"
echo "若字幕是方块：确认 fc-list :lang=zh 有文泉驿字体，再重跑本脚本。"
