// USB serial link to pc/pc_mic.py (wire format: serial_proto.h). Runs in its own task on core 0; shares every request handler
// with the HTTP server through netDispatch(). The firmware only emits frames while a PC says hello (T_PC_HELLO, ~1 per second),
// so a plain serial monitor stays free of binary data when no pc_mic.py is attached.
#pragma once
#include <stdint.h>

void serialLinkBegin();    // after Serial.begin(); creates the task
bool serialLinkUp();       // a PC frame arrived in the last 3 s (cheap, any task)
