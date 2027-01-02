#!/bin/bash
# Qt is bundled with the application. Only the system package manager runs elevated.
set -eu
root=$(cd -- "$(dirname -- "$0")" && pwd -P)
export PATH="$root/tools/python/bin:$root/tools/cmake/bin:$root/tools:/usr/bin:/bin"
unset PYTHONHOME PYTHONPATH QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH QML_IMPORT_PATH QML2_IMPORT_PATH
export PYTHONDONTWRITEBYTECODE=1
packages=(
  g++ pkg-config libgl-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libasound2-dev
  libegl1 libfontconfig1 libx11-xcb1 libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4
  libxcb-keysyms1 libxcb-randr0 libxcb-shape0 libxcb-sync1 libxcb-xfixes0 libxcb-xkb1
  libwayland-client0 libwayland-cursor0 libwayland-egl1 libdbus-1-3 libgl1
  libavcodec-dev libavformat-dev libavutil-dev
  libswscale-dev libswresample-dev
)
ready() {
  local result
  result=$(/usr/bin/dpkg-query -W -f='${db:Status-Status}\n' "${packages[@]}" 2>/dev/null) || return 1
  ! grep -qvx installed <<< "$result"
}
if [[ -x /usr/bin/apt-get && -x /usr/bin/dpkg-query ]] && ! ready; then
  prompt="Install missing system graphics, C++ and FFmpeg packages for PS2 Native using the system package manager?"
  if [[ -x /usr/bin/zenity ]]; then
    /usr/bin/zenity --question --title=ps2-native --text="$prompt" || exit 1
  elif [[ -x /usr/bin/kdialog ]]; then
    /usr/bin/kdialog --yesno "$prompt" || exit 1
  elif [[ -t 0 ]]; then
    read -r -p "$prompt [y/N] " answer
    [[ $answer == [yY] ]] || exit 1
  fi
  if [[ -x /usr/bin/pkexec ]]; then
    authorize=/usr/bin/pkexec
  elif [[ -t 0 && -x /usr/bin/sudo ]]; then
    authorize=/usr/bin/sudo
  else
    echo "No interactive authorization agent is available." >&2
    exit 1
  fi
  "$authorize" /usr/bin/apt-get install --no-install-recommends --no-remove -y "${packages[@]}"
  ready || exit 1
fi
exec "$root/ps2-native-ui" "$@"
