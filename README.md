<img height="400" alt="Screenshot demo of the user interface (UI)" src="./assets/ui_demo.png" />
    
## Attack Shark for Linux

This software provides configuration support for Attack Shark mice, allowing users to adjust settings such as polling rate and lighting modes on Linux. It serves as an unofficial alternative to the Windows software and is actively being developed to expand feature support.

**Supported models:** [X11](https://attackshark.com/products/attack-shark-x11-wireless-gaming-mouse-charging-dock), X11SE and X6.

## Disclaimer
This is an independent, community-driven project, not affiliated with or endorsed by Attack Shark, Guangzhou Shijunxingcheng Electronics Technology Co., Ltd., or PixArt Imaging Inc. No original driver source code is used; all communication protocols were independently reverse engineered. All trademarks and product names belong to their respective owners and are used for identification purposes only.

## Install

**Build it yourself (Recommended):**
```sh
git clone https://github.com/iago-fragnan/attack-shark-linux.git
cd attack-shark-linux
cmake -S . -B build
cmake --build build
./build/attackshark
```

**Arch Linux (AUR):**
```sh
paru -S attackshark # you can also use yay
```

**Debian/Ubuntu:**
```sh
# Install dependencies
sudo dpkg -i attackshark.deb # .deb file from releases
```

## Documentation

Detailed technical documentation and reverse engineering reports are available in the [`docs/`](docs/) directory:
- [Reverse Engineering Report](docs/REVERSE_ENGINEERING.md): Comprehensive analysis of the official Windows driver (`AttackShark.exe` / `hiddriver_3.dll`), assembly disassembly snippets, hardware ACK packets, battery ADC steps, and physical button sync.
- [HID Protocol Reference](docs/PROTOCOL.md): Low-level 64-byte Feature Report layouts, 16-bit Big-Endian checksum calculations, PAW3311 step tables, and asynchronous Input Reports.

## TODO
[todo.md](TODO.md)

## Acknowledgements 

- Lightning and Settings icons provided by [Flaticon](https://www.flaticon.com/).
- Additional Reverse engineering references from [HarukaYamamoto0](https://github.com/HarukaYamamoto0/attack-shark-x11-driver/).
- Contributors.
- You, for reading this.
