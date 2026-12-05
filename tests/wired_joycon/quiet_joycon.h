// force included into joycon.c for this test only. its message per subcommand floods the
// serial port at one every 15 ms and costs time inside the console link
#include <stdio.h>
#define printf(...) ((void)0)
