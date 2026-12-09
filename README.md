# picon
**picon** is an effort to emulate a Joy-Con using the original Raspberry Pi Pico W. This includes Bluetooth Classic HID support and a wired connection to the Switch.

## protocol structure
**picon** is build around two processes running on the Pico W. Each process gets a core, one for running bluetooth classic, and another for wired UART communication. All GPIO assignment for peripherals/inputs is in `main.c`.

The Joycon implementation is styled after a Java class, with high level methods to be called in `main.c`. The project is currently in a testing phase without finished boards, so communication instead runs through `keyboard_demo.py`.


## parts that are not on the pcb
- **battery**
- **programming cable**
- **rumble motor**
- **joystick**
- **Pico W**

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
│   ├── joycon_link.c
│   ├── joycon_link.h
│   ├── joycon_uart.c
│   ├── joycon_uart.h
│   ├── joycon_wired_protocol.c
│   ├── joycon_wired_protocol.h
│   └── main.c
├── kicad/
│   ├── module/
│   │   └── kicad project files
│   ├── ribbon-breakout/
│   │   └── FPC breakout for prototyping
│   └── surface mnt pico w/
│       └── kicad project files
├── tests/
│   └── keyboard_demo.py
│   └── wiring.txt
└── TODO.txt
```

**last updated**: Dec 8, 2026
