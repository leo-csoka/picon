# picon
**picon** is an effort to emulate a Joy-Con using the original Raspberry Pi Pico W. This includes Bluetooth Classic HID support and a wired connection to the Switch. More information will be available soon.

## repository structure
```text
.
├── .gitignore
├── build.sh
├── CMakeLists.txt
├── LICENSE
├── pico_sdk_import.cmake
├── push.sh
├── README.md
├── src/
│   ├── btstack_config.h
│   ├── btstack_config_common.h
│   ├── joycon.c
│   ├── joycon.h
│   ├── joycon_bt.c
│   ├── joycon_bt.h
│   ├── joycon_descriptor.c
│   ├── joycon_descriptor.h
│   ├── joycon_link.c           picks bluetooth or the rail
│   ├── joycon_link.h
│   ├── joycon_uart.c           rail link, second core
│   ├── joycon_uart.h
│   ├── joycon_wired_protocol.c rail packet format
│   ├── joycon_wired_protocol.h
│   └── main.c
├── kicad/
│   ├── module/
│   │   └── kicad project files
│   ├── ribbon-breakout/
│   │   └── FPC breakout for prototyping
│   └── smd-board/
│       └── kicad project files
├── tests/
│   └── keyboard_demo.py
└── TODO.txt
```

**last updated**: Dec 5, 2026
