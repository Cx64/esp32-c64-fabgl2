#include "patches.h"
#include "c64_fabgl_bridge.h"

static inline void kernal_rts(void)
{
    const uint8_t lo = cpu.RAM[0x0100 + ((++cpu.sp) & 0xFF)];
    const uint8_t hi = cpu.RAM[0x0100 + ((++cpu.sp) & 0xFF)];
    cpu.pc = (uint16_t)(((uint16_t)lo | ((uint16_t)hi << 8)) + 1u);
}

void patchLOAD(void)
{
    const int device = cpu.RAM[0xBA];
    if (device != 1 && device != 8) {
        cpu.pc = (uint16_t)(rom_kernal[cpu.pc - 0xe000 + 1] * 256 + rom_kernal[cpu.pc - 0xe000]);
        return;
    }

    const uint8_t  nameLen    = cpu.RAM[0xB7];
    const uint16_t namePtrAbs = (uint16_t)(cpu.RAM[0xBB] | ((uint16_t)cpu.RAM[0xBC] << 8));
    const uint8_t  sa         = cpu.RAM[0xB9];
    const uint16_t reqAddr    = (uint16_t)(cpu.x | ((uint16_t)cpu.y << 8));
    const bool     verifyOnly = (cpu.a != 0);

    char nameBuf[256];
    for (uint16_t i = 0; i < nameLen; ++i) {
        nameBuf[i] = (char)cpu.RAM[(uint16_t)(namePtrAbs + i)];
    }

    if (device == 8 && nameLen >= 1 && nameBuf[0] == '$') {
        // Directory "$": let Kernal $F49E handle it via our Virtual IEC Device 8 traps
        cpu.pc = 0xF49E;
        return;
    }

    cpu.RAM[0xC3] = cpu.x;
    cpu.RAM[0xC4] = cpu.y;
    cpu.RAM[0x93] = cpu.a;

    uint16_t loadAddr = 0;
    uint16_t endAddr  = 0;

    if (!c64_bridge_kernal_load(nameBuf, nameLen, sa, reqAddr, verifyOnly, cpu.RAM, &loadAddr, &endAddr)) {
        cpu.RAM[0x90] = 0x00;
        cpu.pc = 0xF530; // FILE NOT FOUND (A=4, SEC, RTS)
        return;
    }

    cpu.RAM[0xC3] = (uint8_t)(loadAddr & 0xFF);
    cpu.RAM[0xC4] = (uint8_t)((loadAddr >> 8) & 0xFF);
    cpu.RAM[0xAE] = (uint8_t)(endAddr & 0xFF);
    cpu.RAM[0xAF] = (uint8_t)((endAddr >> 8) & 0xFF);
    cpu.RAM[0x90] = 0x40; // EOI/EOF OK status for Kernal READST
    cpu.cia1.R[0x0D] = 0; // Real Kernal LOAD reads $DC0D via ACPTR, clearing pending CIA1 ICR flags

    cpu.cpustatus &= ~0x01; // Clear Carry = success
    cpu.x = cpu.RAM[0xAE];
    cpu.y = cpu.RAM[0xAF];
    cpu.pc = 0xF5A9; // CLC; LDX $AE; LDY $AF; RTS
}

void patchKernalTrap(void)
{
    const uint16_t trapAddr = (uint16_t)(cpu.pc - 1u);
    switch (trapAddr) {
    case 0xFFD5:
        patchLOAD();
        break;
    case 0xED0C: // LISTEN
        c64_bridge_iec_listen(cpu.a & 0x1F, &cpu.RAM[0x90]);
        cpu.RAM[0x94] = 0;
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xED09: // TALK
        c64_bridge_iec_talk(cpu.a & 0x1F, &cpu.RAM[0x90]);
        cpu.RAM[0x94] = 0;
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEDB9: // SECOND
        c64_bridge_iec_second(cpu.a, &cpu.RAM[0x90]);
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEDC7: // TKSA
        c64_bridge_iec_tksa(cpu.a, &cpu.RAM[0x90]);
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEDCC: // TKATN turnaround
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEDDD: // CIOUT
        c64_bridge_iec_ciout(cpu.a, &cpu.RAM[0x90]);
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEDFE: // UNLSN
        c64_bridge_iec_unlsn(&cpu.RAM[0x90]);
        cpu.RAM[0x94] = 0;
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEDEF: // UNTLK
        c64_bridge_iec_untlk(&cpu.RAM[0x90]);
        cpu.RAM[0x94] = 0;
        cpu.cpustatus &= ~(0x04 | 0x01);
        kernal_rts();
        break;
    case 0xEE13: { // ACPTR
        const uint8_t v = c64_bridge_iec_acptr(&cpu.RAM[0x90]);
        cpu.a = v;
        cpu.cpustatus = (cpu.cpustatus & ~(0x80 | 0x02 | 0x04 | 0x01)) | (v ? (v & 0x80) : 0x02);
        kernal_rts();
        break;
    }
    default:
        printf("CPU JAM @ $%04X\n", (unsigned)trapAddr);
        cpu_reset();
        break;
    }
}

void patchSAVE(void)
{
    const int device = cpu.RAM[0xBA];
    if (device != 1 && device != 8) {
        cpu.pc = 0xF707; // Device not present
        return;
    }

    const uint8_t nameLen = cpu.RAM[0xB7];
    if (nameLen == 0) {
        cpu.pc = 0xF710; // Missing file name
        return;
    }

    const uint16_t namePtrAbs = (uint16_t)(cpu.RAM[0xBB] | ((uint16_t)cpu.RAM[0xBC] << 8));
    const uint8_t  sa         = cpu.RAM[0xB9];
    const uint8_t  zpPtr      = cpu.a;
    const uint16_t startAddr  = (uint16_t)(cpu.RAM[zpPtr] | ((uint16_t)cpu.RAM[(uint8_t)(zpPtr + 1)] << 8));
    const uint16_t endAddr    = (uint16_t)(cpu.x | ((uint16_t)cpu.y << 8));

    cpu.RAM[0xC1] = (uint8_t)(startAddr & 0xFF);
    cpu.RAM[0xC2] = (uint8_t)((startAddr >> 8) & 0xFF);
    cpu.RAM[0xAE] = cpu.x;
    cpu.RAM[0xAF] = cpu.y;

    const uint32_t saveLen = (endAddr >= startAddr)
                                 ? (uint32_t)(endAddr - startAddr)
                                 : ((endAddr == 0u) ? (65536u - (uint32_t)startAddr) : 0u);

    char nameBuf[256];
    for (uint16_t i = 0; i < nameLen; ++i) {
        nameBuf[i] = (char)cpu.RAM[(uint16_t)(namePtrAbs + i)];
    }

    const int rc = c64_bridge_kernal_save(nameBuf, nameLen, sa, startAddr, saveLen, cpu.RAM);
    if (rc == 0) {
        cpu.RAM[0x90]    = 0x00;
        cpu.cia1.R[0x0D] = 0;
        cpu.cpustatus &= ~0x01; // Clear Carry = success
        kernal_rts();
        return;
    }
    if (rc == -2) {
        cpu.RAM[0x90] = 0x00;
        cpu.pc        = 0xF710; // Missing file name
        return;
    }
    if (rc == -3) {
        cpu.RAM[0x90] = 0x80;
        cpu.pc        = 0xF707; // Device not present
        return;
    }
    cpu.RAM[0x90] = 0x00;
    cpu.pc        = 0xF701; // I/O error
}
