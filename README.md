<h1 align="center">ThinTail</h1>

<p align="center"><img src="icons/thintail.png" alt="ThinTail icon" width="48"></p>

A lightweight XFCE panel control center for Wi-Fi, volume, brightness and battery in one compact popup. It replaces nm-applet, the PulseAudio panel plugin and the Power Manager panel plugin.

ThinTail runs inside the existing `xfce4-panel` process, so it adds no background processes and uses far less RAM than the three plugins it replaces (about 4.3 MiB vs 29 MiB PSS in testing).

## Screenshots

![Panel icons](screenshots/panel.png)

<img src="screenshots/popup.png" alt="Popup" width="200">

<img src="screenshots/wifi-list.png" alt="Wi-Fi list" width="200">

![Properties](screenshots/properties.png)

## Install

For Debian 13 (trixie) amd64, download `xfce4-thintail-plugin_0.1.0_amd64.deb` from the Releases page and run:

```sh
sudo apt install ./xfce4-thintail-plugin_0.1.0_amd64.deb
xfce4-panel -r
```

If the panel does not come back, start it with `xfce4-panel &`. Then right-click the panel, choose **Panel > Add New Items...** and add **ThinTail**. `apt` installs the dependencies automatically; do not use `dpkg -i`.

To build from source:

```sh
sudo apt install cmake ninja-build pkg-config libgtk-3-dev libxfce4panel-2.0-dev libpulse-dev libnm-dev libkeybinder-3.0-dev
cmake -S . -B build -G Ninja
cmake --build build
sudo cmake --install build
xfce4-panel -r
```

## License

MIT. See [LICENSE](LICENSE).
