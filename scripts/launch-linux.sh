#!/bin/bash
# Qt must be available before the UI starts. Only the system package manager runs elevated.
set -eu
root=$(cd -- "$(dirname -- "$0")" && pwd -P)
export PATH="$root/tools/python/bin:$root/tools/cmake/bin:$root/tools:/usr/bin:/bin"
unset PYTHONHOME PYTHONPATH
export PYTHONDONTWRITEBYTECODE=1
packages=(
  g++ pkg-config libgl-dev libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libasound2-dev
  qt6-qpa-plugins qt6-image-formats-plugins libqt6svg6 qt6-multimedia-dev
  qml6-module-qtqml-workerscript qml6-module-qtquick qml6-module-qtquick-controls
  qml6-module-qtquick-dialogs qml6-module-qtquick-layouts qml6-module-qtquick-templates
  qml6-module-qtquick-window qml6-module-qtquick-shapes qml6-module-qtqml-models
  qml6-module-qt-labs-folderlistmodel libavcodec-dev libavformat-dev libavutil-dev
  libswscale-dev libswresample-dev
)
ready() {
  local result
  result=$(/usr/bin/dpkg-query -W -f='${db:Status-Status}\n' "${packages[@]}" 2>/dev/null) || return 1
  ! grep -qvx installed <<< "$result"
}
if [[ -x /usr/bin/apt-get && -x /usr/bin/dpkg-query ]] && ! ready; then
  prompt="Install missing Qt, C++ and FFmpeg packages for PS2 Native using the system package manager?"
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
