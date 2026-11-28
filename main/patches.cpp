#include "patches.h"
#include "c64_fabgl_bridge.h"

void patchLOAD(void)
{
    const int device = cpu.RAM[0xBA];
    if (device != 1 && device != 8) {
        cpu.pc = (uint16_t)(rom_kernal[cpu.pc - 0xe000 + 1] * 256 + rom_kernal[cpu.pc - 0xe000]);
        return;
    }

    const uint8_t nameLen = cpu.RAM[0xB7];
    const char *  namePtr = (const char *)&cpu.RAM[cpu.RAM[0xBC] * 256 + cpu.RAM[0xBB]];
    uint16_t      endAddr = 0;

    printf("KERNAL LOAD (dev=%d, len=%u)\n", device, (unsigned)nameLen);

    if (!c64_bridge_kernal_load(namePtr, nameLen, cpu.RAM, &endAddr)) {
        printf("LOAD: file not found\n");
        cpu.pc = 0xF530; // FILE NOT FOUND
        return;
    }

    cpu.RAM[0xAE] = (uint8_t)(endAddr & 0xFF);
    cpu.RAM[0xAF] = (uint8_t)((endAddr >> 8) & 0xFF);

    cpu.cpustatus &= ~0x01; // Clear Carry = success
    cpu.x = (uint8_t)(endAddr & 0xFF);
    cpu.y = 0x49;           // Offset for "LOADING"
    cpu.pc = 0xF12B;        // Print message and return from LOAD
    printf("LOAD complete -> end=$%04X\n", endAddr);
}

void patchSAVE(void)
{
    cpu.pc = 0xF707; // Device not present
}
