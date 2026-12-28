# Linux 桌面实测用的环境：虚拟显示器（X11 和 Wayland 各一套）、模拟键鼠、拼音输入法，外加 GTK4 头文件用来核对手抄的函数表。
# 改了这个文件要重新准备一次：node tests/linux-desktop.mjs --setup
FROM debian:trixie-slim
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      libgtk-4-1 libgtk-4-dev gcc libc6-dev \
      xvfb openbox xdotool x11-utils imagemagick weston \
      dbus dbus-x11 fcitx5 fcitx5-chinese-addons fcitx5-frontend-gtk4 \
      fonts-dejavu-core fonts-noto-cjk procps \
    && rm -rf /var/lib/apt/lists/*
# 德语的小数点是逗号：GTK 启动时会套用系统区域，数字格式没守住的话整个应用都会乱
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends locales && localedef -i de_DE -f UTF-8 de_DE.UTF-8 && rm -rf /var/lib/apt/lists/*
RUN mkdir -p /root/.config/fcitx5 \
    && printf '[Groups/0]\nName=Default\nDefault Layout=us\nDefaultIM=pinyin\n[Groups/0/Items/0]\nName=keyboard-us\nLayout=\n[Groups/0/Items/1]\nName=pinyin\nLayout=\n[GroupOrder]\n0=Default\n' > /root/.config/fcitx5/profile \
    && printf 'PS1="$ "\n' > /root/.bashrc
# wss:// 和 https:// 用系统的 libcurl
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends libcurl4t64 && rm -rf /var/lib/apt/lists/*
# 真的托盘：Xfce 的面板，自己带 StatusNotifier 宿主；gdbus 用来直接问我们登记的图标和菜单
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends xfce4-panel libglib2.0-bin && rm -rf /var/lib/apt/lists/*
