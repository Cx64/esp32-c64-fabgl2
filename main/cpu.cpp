/*
    Copyright Mike Chambers, Frank Bösing, 2017
    Parts of this file are based on "Fake6502 CPU emulator core v1.1" by Mike Chambers

    Compact IRAM-resident 6502/6510 CPU core with inline PLA banking
    and fast-path CIA timer clocking for ESP32.
*/

#include "cpu.h"
#include "cartridge.h"
#include "mouse_emu.h"
#include "esp_attr.h"

#define FLAG_CARRY     0x01
#define FLAG_ZERO      0x02
#define FLAG_INTERRUPT 0x04
#define FLAG_DECIMAL   0x08
#define FLAG_BREAK     0x10
#define FLAG_CONSTANT  0x20
#define FLAG_OVERFLOW  0x40
#define FLAG_SIGN      0x80

struct tcpu cpu;
struct tio io;

void reset6502();
void cpu_nmi();

/* =========================================================================
 * Out-of-line I/O Slow Paths ($D000..$DFFF excluding Color RAM)
 * ========================================================================= */
static __attribute__((noinline)) uint8_t read6502_io(uint16_t address)
{
    switch ((address >> 8) & 0x0F) {
        case 0x0: case 0x1: case 0x2: case 0x3:
            return vic_read(address);
        case 0x4: case 0x5: case 0x6: case 0x7: {
            const uint8_t reg = (uint8_t)(address & 0x1F);
            if (reg == 0x19 || reg == 0x1A) {
                const uint8_t pa = (uint8_t)(~cpu.cia1.R[0x02] | (cpu.cia1.R[0x00] & cpu.cia1.R[0x02]));
                return mouse_emu_read_pot(reg == 0x1A, pa);
            }
#ifdef HAS_SND
            return playSID.getreg(reg);
#else
            return 0;
#endif
        }
        case 0x8: case 0x9: case 0xA: case 0xB:
            return cpu.vic.COLORRAM[address & 0x3FF];
        case 0xC:
            return cia1_read(address);
        case 0xD:
            return cia2_read(address);
        case 0xE:
            return cpu.cartActive ? cart_io1_read(address) : cpu.RAM[address];
        case 0xF:
            return cpu.cartActive ? cart_io2_read(address) : cpu.RAM[address];
        default:
            return cpu.RAM[address];
    }
}

static __attribute__((noinline)) void write6502_io(uint16_t address, uint8_t value)
{
    switch ((address >> 8) & 0x0F) {
        case 0x0: case 0x1: case 0x2: case 0x3:
            vic_write(address, value);
            break;
        case 0x4: case 0x5: case 0x6: case 0x7:
#ifdef HAS_SND
            playSID.setreg(address & 0x1F, value);
#endif
            break;
        case 0x8: case 0x9: case 0xA: case 0xB:
            cpu.vic.COLORRAM[address & 0x3FF] = value & 0x0F;
            break;
        case 0xC:
            cia1_write(address, value);
            break;
        case 0xD:
            cia2_write(address, value);
            break;
        case 0xE:
            if (cpu.cartActive) {
                cart_io1_write(address, value);
            } else {
                cpu.RAM[address] = value;
            }
            break;
        case 0xF:
            if (cpu.cartActive) {
                cart_io2_write(address, value);
            } else {
                cpu.RAM[address] = value;
            }
            break;
        default:
            cpu.RAM[address] = value;
            break;
    }
}

/* =========================================================================
 * Inline IRAM PLA Read / Write ($A000..$FFFF + Cartridges + $00/$01 Port)
 * ========================================================================= */
static __attribute__((noinline)) uint8_t read6502_hi(uint16_t address)
{
    if (__builtin_expect(cpu._exrom && !cpu._game, 0)) {
        if (address >= 0xE000u) {
            return cpu.cartRomH ? cpu.cartRomH[address & 0x1FFFu] : 0xFFu;
        }
        if (address >= 0xD000u) {
            if ((address & 0xFC00u) == 0xD800u) {
                return cpu.vic.COLORRAM[address & 0x3FFu];
            }
            return read6502_io(address);
        }
        if (address >= 0x8000u && address < 0xA000u) {
            return cpu.cartRomL ? cpu.cartRomL[address & 0x1FFFu] : 0xFFu;
        }
        return (address < 0x1000u) ? cpu.RAM[address] : 0x00u;
    }

    const uint8_t pla = cpu.plaMode;
    if (address >= 0xE000u) {
        return (pla & 0x02u) ? rom_kernal[address & 0x1FFFu] : cpu.RAM[address];
    }
    if (address >= 0xD000u) {
        if ((pla & 0x03u) == 0u) {
            return cpu.RAM[address];
        }
        if (!(pla & 0x04u)) {
            return rom_characters[address & 0x0FFFu];
        }
        if ((address & 0xFC00u) == 0xD800u) {
            return cpu.vic.COLORRAM[address & 0x3FFu];
        }
        return read6502_io(address);
    }
    if (address >= 0xC000u) {
        return cpu.RAM[address];
    }
    if (address >= 0xA000u) {
        if (!cpu._exrom && !cpu._game) {
            return (pla & 0x02u) ? (cpu.cartRomH ? cpu.cartRomH[address & 0x1FFFu] : 0xFFu)
                                 : cpu.RAM[address];
        }
        return ((pla & 0x03u) == 0x03u) ? rom_basic[address & 0x1FFFu] : cpu.RAM[address];
    }
    if (address >= 0x8000u && !cpu._exrom && (pla & 0x03u) == 0x03u) {
        return cpu.cartRomL ? cpu.cartRomL[address & 0x1FFFu] : 0xFFu;
    }
    return cpu.RAM[address];
}

static inline __attribute__((always_inline)) uint8_t rd6502(uint16_t address, const uint8_t * ram)
{
    if (__builtin_expect(address < cpu.rdFastLimit, 1)) {
        return ram[address];
    }
    return read6502_hi(address);
}

static __attribute__((noinline)) void write6502_slow(uint16_t address, uint8_t value)
{
    if (address < 0x0100u) {
        cpu.RAM[address] = value;
        if (__builtin_expect(address <= 1u, 0)) {
            cpu.plaMode = (uint8_t)(((cpu.RAM[0x01] & cpu.RAM[0x00]) | (~cpu.RAM[0x00])) & 0x07u);
        }
        return;
    }
    if (__builtin_expect(cpu._exrom && !cpu._game, 0)) {
        if (address >= 0xD000u && address < 0xE000u) {
            if ((address & 0xFC00u) == 0xD800u) {
                cpu.vic.COLORRAM[address & 0x3FFu] = value & 0x0Fu;
            } else {
                write6502_io(address, value);
            }
        } else if (address < 0x1000u) {
            cpu.RAM[address] = value;
        }
        return;
    }
    if (address < 0xE000u && (cpu.plaMode & 0x04u) && (cpu.plaMode & 0x03u)) {
        if ((address & 0xFC00u) == 0xD800u) {
            cpu.vic.COLORRAM[address & 0x3FFu] = value & 0x0Fu;
        } else {
            write6502_io(address, value);
        }
        return;
    }
    cpu.RAM[address] = value;
}

static inline __attribute__((always_inline)) void wr6502(uint16_t address, uint8_t value, uint8_t * ram)
{
    if (__builtin_expect((uint16_t)(address - 0x0100u) < cpu.wrFastSpan, 1)) {
        ram[address] = value;
        return;
    }
    write6502_slow(address, value);
}

/* =========================================================================
 * Inline IRAM CIA Fast Path
 * ========================================================================= */
static inline __attribute__((always_inline)) void cia_clock_fast(int ticks)
{
    const uint32_t r1 = cpu.cia1.R32[0x0C / 4];
    if (__builtin_expect((r1 & 0x01210000u) == 0x00010000u, 1)) {
        const int32_t t1 = cpu.cia1.R16[0x04 / 2];
        if (__builtin_expect(ticks <= t1, 1)) {
            cpu.cia1.R16[0x04 / 2] = (uint16_t)(t1 - ticks);
        } else {
            cia1_clock(ticks);
        }
    } else if (__builtin_expect((r1 & 0x01000000u) != 0u, 0)) {
        cia1_clock(ticks);
    }

    const uint32_t r2 = cpu.cia2.R32[0x0C / 4];
    if (__builtin_expect((r2 & 0x01210000u) != 0u, 0)) {
        if ((r2 & 0x01210000u) == 0x00010000u) {
            const int32_t t2 = cpu.cia2.R16[0x04 / 2];
            if (ticks <= t2) {
                cpu.cia2.R16[0x04 / 2] = (uint16_t)(t2 - ticks);
            } else {
                cia2_clock(ticks);
            }
        } else {
            cia2_clock(ticks);
        }
    }
}

void cia_clockt(int ticks)
{
    cia_clock_fast(ticks);
}

/* =========================================================================
 * Cold Helpers in Flash: BCD ADC/SBC, Undocumented/Rare Opcodes, IRQ/NMI
 * ========================================================================= */
static __attribute__((noinline)) void adc_bcd(uint8_t val, uint8_t & a, uint8_t & st)
{
    unsigned temp = (a & 0x0Fu) + (val & 0x0Fu) + (st & FLAG_CARRY);
    if (temp > 9u) temp += 6u;
    if (temp <= 0x0Fu) {
        temp = (temp & 0x0Fu) + (a & 0xF0u) + (val & 0xF0u);
    } else {
        temp = (temp & 0x0Fu) + (a & 0xF0u) + (val & 0xF0u) + 0x10u;
    }
    if (!((a + val + (st & FLAG_CARRY)) & 0xFFu)) st |= FLAG_ZERO;
    else st &= ~FLAG_ZERO;
    st = (st & ~FLAG_SIGN) | (temp & FLAG_SIGN);
    if (((a ^ temp) & 0x80u) && !((a ^ val) & 0x80u)) st |= FLAG_OVERFLOW;
    else st &= ~FLAG_OVERFLOW;
    if ((temp & 0x1F0u) > 0x90u) temp += 0x60u;
    if ((temp & 0xFF0u) > 0xF0u) st |= FLAG_CARRY;
    else st &= ~FLAG_CARRY;
    a = (uint8_t)(temp & 0xFFu);
}

static __attribute__((noinline)) void sbc_bcd(uint8_t val, uint8_t & a, uint8_t & st)
{
    const unsigned temp = (unsigned)a - val - ((st & FLAG_CARRY) ^ FLAG_CARRY);
    unsigned temp2 = (a & 0x0Fu) - (val & 0x0Fu) - ((st & FLAG_CARRY) ^ FLAG_CARRY);
    if (temp2 & 0x10u) {
        temp2 = ((temp2 - 6u) & 0x0Fu) | ((a & 0xF0u) - (val & 0xF0u) - 0x10u);
    } else {
        temp2 = (temp2 & 0x0Fu) | ((a & 0xF0u) - (val & 0xF0u));
    }
    if (temp2 & 0x100u) temp2 -= 0x60u;
    if (temp < 0x100u) st |= FLAG_CARRY;
    else st &= ~FLAG_CARRY;
    const uint8_t lo = (uint8_t)(temp & 0xFFu);
    st = (st & ~(FLAG_SIGN | FLAG_ZERO)) | (lo ? (lo & FLAG_SIGN) : FLAG_ZERO);
    if (((a ^ temp) & 0x80u) && ((a ^ val) & 0x80u)) st |= FLAG_OVERFLOW;
    else st &= ~FLAG_OVERFLOW;
    a = (uint8_t)(temp2 & 0xFFu);
}

static inline uint8_t rare_rd(uint16_t address)
{
    return (address < cpu.rdFastLimit) ? cpu.RAM[address] : read6502_hi(address);
}

static inline void rare_wr(uint16_t address, uint8_t value)
{
    wr6502(address, value, cpu.RAM);
}

static inline void rare_push8(uint8_t v)
{
    cpu.RAM[BASE_STACK + cpu.sp--] = v;
}

static inline uint8_t rare_setnz(uint8_t v)
{
    cpu.cpustatus = (cpu.cpustatus & ~(FLAG_SIGN | FLAG_ZERO)) | (v ? (v & FLAG_SIGN) : FLAG_ZERO);
    return v;
}

static __attribute__((noinline)) void cpu_exec_rare(uint8_t opcode)
{
    /* Patches & JAM */
    if (opcode == 0xD2) {
#if APPLY_PATCHES
        patchKernalTrap();
#else
        printf("CPU JAM @ $%04X\n", (unsigned)((cpu.pc - 1) & 0xFFFFu));
        cpu_reset();
#endif
        cpu.ticks = 2;
        return;
    }
    if (opcode == 0xF2) {
#if APPLY_PATCHES
        patchSAVE();
#else
        printf("CPU JAM @ $%04X\n", (unsigned)((cpu.pc - 1) & 0xFFFFu));
        cpu_reset();
#endif
        cpu.ticks = 2;
        return;
    }
    if ((opcode & 0x0Fu) == 0x02u && opcode != 0x82 && opcode != 0xA2 && opcode != 0xC2 && opcode != 0xE2) {
        cpu.ticks = 2;
        printf("CPU JAM @ $%04X\n", (unsigned)((cpu.pc - 1) & 0xFFFFu));
        cpu_reset();
        return;
    }

    static const uint8_t baseTicks[256] = {
        7,6,2,8,3,3,5,5,3,2,2,2,4,4,6,6,
        2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
        6,6,2,8,3,3,5,5,4,2,2,2,4,4,6,6,
        2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
        6,6,2,8,3,3,5,5,3,2,2,2,3,4,6,6,
        2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
        6,6,2,8,3,3,5,5,4,2,2,2,5,4,6,6,
        2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
        2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4,
        2,6,2,6,4,4,4,4,2,5,2,5,5,5,5,5,
        2,6,2,6,3,3,3,3,2,2,2,2,4,4,4,4,
        2,5,2,5,4,4,4,4,2,4,2,4,4,4,4,4,
        2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6,
        2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7,
        2,6,2,8,3,3,5,5,2,2,2,2,4,4,6,6,
        2,5,2,8,4,4,6,6,2,4,2,7,4,4,7,7
    };
    cpu.ticks = baseTicks[opcode];

    /* Undocumented / extra NOPs */
    switch (opcode) {
        case 0x1A: case 0x3A: case 0x5A: case 0x7A: case 0xDA: case 0xFA:
            return;
        case 0x80: case 0x82: case 0x89: case 0xC2: case 0xE2:
        case 0x04: case 0x44: case 0x64:
        case 0x14: case 0x34: case 0x54: case 0x74: case 0xD4: case 0xF4:
            cpu.pc++;
            return;
        case 0x0C:
            cpu.pc += 2;
            return;
        case 0x1C: case 0x3C: case 0x5C: case 0x7C: case 0xDC: case 0xFC: {
            const uint16_t b = rare_rd(cpu.pc) | ((uint16_t)rare_rd((uint16_t)(cpu.pc + 1)) << 8);
            cpu.pc += 2;
            if (((b + cpu.x) ^ b) & 0xFF00u) cpu.ticks++;
            return;
        }
        case 0x9B: case 0x9C: case 0x9E:
            cpu.pc += 2;
            return;
        case 0x93:
            cpu.pc++;
            return;
        case 0x9F:
            cpu.pc += 2;
            return;
    }

    /* Decode effective address for remaining undocumented ops */
    uint16_t ea = 0;
    const uint8_t lo = opcode & 0x1Fu;
    if (lo == 0x03 || lo == 0x13) {
        if (lo == 0x03) { // indx
            uint8_t p = (uint8_t)(rare_rd(cpu.pc++) + cpu.x);
            ea = cpu.RAM[p] | ((uint16_t)cpu.RAM[(uint8_t)(p + 1)] << 8);
        } else { // indy / indy_t
            uint8_t p = rare_rd(cpu.pc++);
            uint16_t b = cpu.RAM[p] | ((uint16_t)cpu.RAM[(uint8_t)(p + 1)] << 8);
            ea = (uint16_t)(b + cpu.y);
            if (opcode == 0xB3 && ((b ^ ea) & 0xFF00u)) cpu.ticks++;
        }
    } else if (lo == 0x07 || lo == 0x17) {
        uint8_t z = rare_rd(cpu.pc++);
        if (lo == 0x07) {
            ea = z;
        } else if (opcode == 0x97 || opcode == 0xB7) {
            ea = (uint8_t)(z + cpu.y);
        } else {
            ea = (uint8_t)(z + cpu.x);
        }
    } else if (lo == 0x0B || lo == 0x1B) {
        if (lo == 0x0B) {
            ea = cpu.pc++;
        } else {
            uint16_t b = rare_rd(cpu.pc) | ((uint16_t)rare_rd((uint16_t)(cpu.pc + 1)) << 8);
            cpu.pc += 2;
            ea = (uint16_t)(b + cpu.y);
            if (opcode == 0xBB && ((b ^ ea) & 0xFF00u)) cpu.ticks++;
        }
    } else { // 0x0F or 0x1F
        uint16_t b = rare_rd(cpu.pc) | ((uint16_t)rare_rd((uint16_t)(cpu.pc + 1)) << 8);
        cpu.pc += 2;
        if (lo == 0x0F) {
            ea = b;
        } else if (opcode == 0xBF) {
            ea = (uint16_t)(b + cpu.y);
            if ((b ^ ea) & 0xFF00u) cpu.ticks++;
        } else {
            ea = (uint16_t)(b + cpu.x);
        }
    }

    const uint8_t hi = opcode >> 5;
    switch (hi) {
        case 0: { // SLO = ASL + ORA, or ANC ($0B)
            if (opcode == 0x0B) {
                cpu.a = rare_setnz(cpu.a & rare_rd(ea));
                if (cpu.cpustatus & FLAG_SIGN) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                break;
            }
            uint8_t old = rare_rd(ea);
            if ((ea & 0xF000u) == 0xD000u) rare_wr(ea, old);
            uint16_t r = (uint16_t)old << 1;
            if (r & 0xFF00u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
            rare_wr(ea, (uint8_t)r);
            cpu.a = rare_setnz((uint8_t)(cpu.a | r));
            break;
        }
        case 1: { // RLA = ROL + AND (or ANC on 0x2B handled in hi==0/1 imm)
            if (opcode == 0x2B) {
                cpu.a = rare_setnz(cpu.a & rare_rd(ea));
                if (cpu.cpustatus & FLAG_SIGN) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                break;
            }
            uint8_t old = rare_rd(ea);
            if ((ea & 0xF000u) == 0xD000u) rare_wr(ea, old);
            uint16_t r = ((uint16_t)old << 1) | (cpu.cpustatus & FLAG_CARRY);
            if (r & 0xFF00u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
            rare_wr(ea, (uint8_t)r);
            cpu.a = rare_setnz((uint8_t)(cpu.a & r));
            break;
        }
        case 2: { // SRE = LSR + EOR, or ALR on 0x4B
            if (opcode == 0x4B) {
                uint8_t v = cpu.a & rare_rd(ea);
                if (v & 1u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                cpu.a = rare_setnz(v >> 1);
                break;
            }
            uint8_t v = rare_rd(ea);
            if ((ea & 0xF000u) == 0xD000u) rare_wr(ea, v);
            if (v & 1u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
            v >>= 1;
            rare_wr(ea, v);
            cpu.a = rare_setnz(cpu.a ^ v);
            break;
        }
        case 3: { // RRA = ROR + ADC, or ARR on 0x6B
            uint8_t v;
            if (opcode == 0x6B) {
                uint32_t res = cpu.a & rare_rd(ea);
                if (!(cpu.cpustatus & FLAG_DECIMAL)) {
                    res = (res >> 1) | ((cpu.cpustatus & FLAG_CARRY) << 7);
                    cpu.a = rare_setnz((uint8_t)res);
                    if (res & 0x40u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                    if ((res & 0x40u) ^ ((res & 0x20u) << 1)) cpu.cpustatus |= FLAG_OVERFLOW;
                    else cpu.cpustatus &= ~FLAG_OVERFLOW;
                } else {
                    uint32_t t2 = (res >> 1) | ((cpu.cpustatus & FLAG_CARRY) << 7);
                    if (cpu.cpustatus & FLAG_CARRY) cpu.cpustatus |= FLAG_SIGN; else cpu.cpustatus &= ~FLAG_SIGN;
                    if (t2 & 0xFFu) cpu.cpustatus &= ~FLAG_ZERO; else cpu.cpustatus |= FLAG_ZERO;
                    if ((t2 ^ res) & 0x40u) cpu.cpustatus |= FLAG_OVERFLOW; else cpu.cpustatus &= ~FLAG_OVERFLOW;
                    if (((res & 0x0Fu) + (res & 0x01u)) > 0x05u) t2 = (t2 & 0xF0u) | ((t2 + 6u) & 0x0Fu);
                    if (((res & 0xF0u) + (res & 0x10u)) > 0x50u) { t2 = (t2 & 0x0Fu) | ((t2 + 0x60u) & 0xF0u); cpu.cpustatus |= FLAG_CARRY; }
                    else cpu.cpustatus &= ~FLAG_CARRY;
                    cpu.a = (uint8_t)t2;
                }
                break;
            }
            v = rare_rd(ea);
            if ((ea & 0xF000u) == 0xD000u) rare_wr(ea, v);
            uint8_t carry = (cpu.cpustatus & FLAG_CARRY) << 7;
            if (v & 1u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
            v = (v >> 1) | carry;
            rare_wr(ea, v);
            if (cpu.cpustatus & FLAG_DECIMAL) {
                adc_bcd(v, cpu.a, cpu.cpustatus);
            } else {
                uint16_t sum = (uint16_t)cpu.a + v + (cpu.cpustatus & FLAG_CARRY);
                if (!((cpu.a ^ v) & 0x80u) && ((cpu.a ^ sum) & 0x80u)) cpu.cpustatus |= FLAG_OVERFLOW;
                else cpu.cpustatus &= ~FLAG_OVERFLOW;
                if (sum > 0xFFu) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                cpu.a = rare_setnz((uint8_t)sum);
            }
            break;
        }
        case 4: { // SAX, or XAA on 0x8B
            if (opcode == 0x8B) {
                cpu.a = rare_setnz((cpu.a | 0xEEu) & cpu.x & rare_rd(ea));
            } else {
                rare_wr(ea, cpu.a & cpu.x);
            }
            break;
        }
        case 5: { // LAX, LXA (0xAB), LAS (0xBB)
            uint8_t v = rare_rd(ea);
            if (opcode == 0xAB) {
                cpu.a = cpu.x = rare_setnz((cpu.a | 0xEEu) & v);
            } else if (opcode == 0xBB) {
                cpu.sp = cpu.x = cpu.a = rare_setnz(cpu.sp & v);
            } else {
                cpu.a = cpu.x = rare_setnz(v);
            }
            break;
        }
        case 6: { // DCP, AXS (0xCB)
            if (opcode == 0xCB) {
                uint16_t r = (uint16_t)(cpu.a & cpu.x) - rare_rd(ea);
                if (r < 0x100u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                cpu.x = rare_setnz((uint8_t)r);
                break;
            }
            uint8_t old = rare_rd(ea);
            if ((ea & 0xF000u) == 0xD000u) rare_wr(ea, old);
            uint8_t v = (uint8_t)(old - 1u);
            rare_wr(ea, v);
            if (cpu.a >= v) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
            rare_setnz((uint8_t)(cpu.a - v));
            break;
        }
        case 7: { // ISB = INC + SBC, or USBC #imm on 0xEB
            uint8_t v = rare_rd(ea);
            if (opcode != 0xEB) {
                if ((ea & 0xF000u) == 0xD000u) rare_wr(ea, v);
                v = (uint8_t)(v + 1u);
                rare_wr(ea, v);
            }
            if (cpu.cpustatus & FLAG_DECIMAL) {
                sbc_bcd(v, cpu.a, cpu.cpustatus);
            } else {
                uint16_t diff = (uint16_t)cpu.a - v - ((cpu.cpustatus & FLAG_CARRY) ^ FLAG_CARRY);
                if (diff < 0x100u) cpu.cpustatus |= FLAG_CARRY; else cpu.cpustatus &= ~FLAG_CARRY;
                if (((cpu.a ^ diff) & 0x80u) && ((cpu.a ^ v) & 0x80u)) cpu.cpustatus |= FLAG_OVERFLOW;
                else cpu.cpustatus &= ~FLAG_OVERFLOW;
                cpu.a = rare_setnz((uint8_t)diff);
            }
            break;
        }
    }

    if (opcode == 0xFB) {} // keep compiler happy
}

static __attribute__((noinline)) void cpu_do_nmi_cold(uint16_t & pc, uint8_t & sp, uint8_t & st)
{
    uint8_t * const ram = cpu.RAM;
    cpu.nmi = 1;
    cpu.nmiLine = 0;
    ram[BASE_STACK + sp] = (uint8_t)(pc >> 8);
    ram[BASE_STACK + ((sp - 1) & 0xFF)] = (uint8_t)(pc & 0xFF);
    sp = (uint8_t)(sp - 2);
    ram[BASE_STACK + sp--] = (uint8_t)(st & ~FLAG_BREAK);
    st |= FLAG_INTERRUPT;
    pc = read6502_hi(0xFFFAu) | ((uint16_t)read6502_hi(0xFFFBu) << 8);
}

static __attribute__((noinline)) void cpu_do_irq_cold(uint16_t & pc, uint8_t & sp, uint8_t & st)
{
    uint8_t * const ram = cpu.RAM;
    ram[BASE_STACK + sp] = (uint8_t)(pc >> 8);
    ram[BASE_STACK + ((sp - 1) & 0xFF)] = (uint8_t)(pc & 0xFF);
    sp = (uint8_t)(sp - 2);
    ram[BASE_STACK + sp--] = (uint8_t)(st & ~FLAG_BREAK);
    st |= FLAG_INTERRUPT;
    pc = read6502_hi(0xFFFEu) | ((uint16_t)read6502_hi(0xFFFFu) << 8);
}

/* =========================================================================
 * Main IRAM-Resident Computed-Goto 6502 Interpreter Loop
 * ========================================================================= */
#define SET_NZ(v) do { \
    const uint8_t _nv = (uint8_t)(v); \
    st = (st & ~(FLAG_SIGN | FLAG_ZERO)) | (_nv ? (_nv & FLAG_SIGN) : FLAG_ZERO); \
} while (0)

#define RD(addr) rd6502((uint16_t)(addr), ram)
#define WR(addr, val) wr6502((uint16_t)(addr), (uint8_t)(val), ram)

#define PUSH8(val)  do { ram[BASE_STACK + sp--] = (uint8_t)(val); } while (0)
#define PULL8()     (ram[BASE_STACK + (++sp)])
#define PUSH16(v16) do { \
    ram[BASE_STACK + sp] = (uint8_t)((v16) >> 8); \
    ram[BASE_STACK + ((sp - 1) & 0xFF)] = (uint8_t)((v16) & 0xFF); \
    sp = (uint8_t)(sp - 2); \
} while (0)
#define PULL16() ({ \
    uint16_t _v = ram[BASE_STACK + ((sp + 1) & 0xFF)] | ((uint16_t)ram[BASE_STACK + ((sp + 2) & 0xFF)] << 8); \
    sp = (uint8_t)(sp + 2); \
    _v; \
})

#define ADDR_ZP()     (ea = RD(pc++))
#define ADDR_ZPX()    (ea = (uint8_t)(RD(pc++) + x))
#define ADDR_ZPY()    (ea = (uint8_t)(RD(pc++) + y))
#define ADDR_ABS()    do { ea = RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8); pc += 2; } while (0)
#define ADDR_ABSX()   do { ea = (uint16_t)((RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8)) + x); pc += 2; } while (0)
#define ADDR_ABSY()   do { ea = (uint16_t)((RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8)) + y); pc += 2; } while (0)
#define ADDR_ABSX_T() do { uint16_t _b = RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8); pc += 2; ea = (uint16_t)(_b + x); if ((_b ^ ea) & 0xFF00u) ticks++; } while (0)
#define ADDR_ABSY_T() do { uint16_t _b = RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8); pc += 2; ea = (uint16_t)(_b + y); if ((_b ^ ea) & 0xFF00u) ticks++; } while (0)
#define ADDR_INDX()   do { uint8_t _p = (uint8_t)(RD(pc++) + x); ea = ram[_p] | ((uint16_t)ram[(uint8_t)(_p + 1)] << 8); } while (0)
#define ADDR_INDY()   do { uint8_t _p = RD(pc++); ea = (uint16_t)((ram[_p] | ((uint16_t)ram[(uint8_t)(_p + 1)] << 8)) + y); } while (0)
#define ADDR_INDY_T() do { uint8_t _p = RD(pc++); uint16_t _b = ram[_p] | ((uint16_t)ram[(uint8_t)(_p + 1)] << 8); ea = (uint16_t)(_b + y); if ((_b ^ ea) & 0xFF00u) ticks++; } while (0)

#define NEXT_OP() goto next_op;

void cpu_clock(int cycles)
{
    int c = cpu.cyclesPending + cycles;
    if (c <= 0) {
        cpu.cyclesPending = c;
        return;
    }
    cpu.lineCyclesAbs += cycles;

    uint16_t pc = cpu.pc;
    uint8_t a   = cpu.a;
    uint8_t x   = cpu.x;
    uint8_t y   = cpu.y;
    uint8_t sp  = cpu.sp;
    uint8_t st  = cpu.cpustatus;
    uint8_t * const ram = cpu.RAM;

    uint16_t ea = 0;
    uint8_t  val = 0;
    uint8_t  op = 0;
    unsigned ticks = 0;

    static const void * const DRAM_ATTR dispatch[256] = {
        /* 00 */ &&L00, &&L01, &&LR,  &&LR,  &&LR,  &&L05, &&L06, &&LR,  &&L08, &&L09, &&L0A, &&LR,  &&LR,  &&L0D, &&L0E, &&LR,
        /* 10 */ &&L10, &&L11, &&LR,  &&LR,  &&LR,  &&L15, &&L16, &&LR,  &&L18, &&L19, &&LR,  &&LR,  &&LR,  &&L1D, &&L1E, &&LR,
        /* 20 */ &&L20, &&L21, &&LR,  &&LR,  &&L24, &&L25, &&L26, &&LR,  &&L28, &&L29, &&L2A, &&LR,  &&L2C, &&L2D, &&L2E, &&LR,
        /* 30 */ &&L30, &&L31, &&LR,  &&LR,  &&LR,  &&L35, &&L36, &&LR,  &&L38, &&L39, &&LR,  &&LR,  &&LR,  &&L3D, &&L3E, &&LR,
        /* 40 */ &&L40, &&L41, &&LR,  &&LR,  &&LR,  &&L45, &&L46, &&LR,  &&L48, &&L49, &&L4A, &&LR,  &&L4C, &&L4D, &&L4E, &&LR,
        /* 50 */ &&L50, &&L51, &&LR,  &&LR,  &&LR,  &&L55, &&L56, &&LR,  &&L58, &&L59, &&LR,  &&LR,  &&LR,  &&L5D, &&L5E, &&LR,
        /* 60 */ &&L60, &&L61, &&LR,  &&LR,  &&LR,  &&L65, &&L66, &&LR,  &&L68, &&L69, &&L6A, &&LR,  &&L6C, &&L6D, &&L6E, &&LR,
        /* 70 */ &&L70, &&L71, &&LR,  &&LR,  &&LR,  &&L75, &&L76, &&LR,  &&L78, &&L79, &&LR,  &&LR,  &&LR,  &&L7D, &&L7E, &&LR,
        /* 80 */ &&LR,  &&L81, &&LR,  &&LR,  &&L84, &&L85, &&L86, &&LR,  &&L88, &&LR,  &&L8A, &&LR,  &&L8C, &&L8D, &&L8E, &&LR,
        /* 90 */ &&L90, &&L91, &&LR,  &&LR,  &&L94, &&L95, &&L96, &&LR,  &&L98, &&L99, &&L9A, &&LR,  &&LR,  &&L9D, &&LR,  &&LR,
        /* A0 */ &&LA0, &&LA1, &&LA2, &&LR,  &&LA4, &&LA5, &&LA6, &&LR,  &&LA8, &&LA9, &&LAA, &&LR,  &&LAC, &&LAD, &&LAE, &&LR,
        /* B0 */ &&LB0, &&LB1, &&LR,  &&LR,  &&LB4, &&LB5, &&LB6, &&LR,  &&LB8, &&LB9, &&LBA, &&LR,  &&LBC, &&LBD, &&LBE, &&LR,
        /* C0 */ &&LC0, &&LC1, &&LR,  &&LR,  &&LC4, &&LC5, &&LC6, &&LR,  &&LC8, &&LC9, &&LCA, &&LR,  &&LCC, &&LCD, &&LCE, &&LR,
        /* D0 */ &&LD0, &&LD1, &&LR,  &&LR,  &&LR,  &&LD5, &&LD6, &&LR,  &&LD8, &&LD9, &&LR,  &&LR,  &&LR,  &&LDD, &&LDE, &&LR,
        /* E0 */ &&LE0, &&LE1, &&LR,  &&LR,  &&LE4, &&LE5, &&LE6, &&LR,  &&LE8, &&LE9, &&LEA, &&LR,  &&LEC, &&LED, &&LEE, &&LR,
        /* F0 */ &&LF0, &&LF1, &&LR,  &&LR,  &&LR,  &&LF5, &&LF6, &&LR,  &&LF8, &&LF9, &&LR,  &&LR,  &&LR,  &&LFD, &&LFE, &&LR
    };

    /* Initial dispatch for entry into cpu_clock */
    goto dispatch_next;

    /* --- Shared ALU Handlers --- */
do_ora:
    a |= val; SET_NZ(a); NEXT_OP();
do_and:
    a &= val; SET_NZ(a); NEXT_OP();
do_eor:
    a ^= val; SET_NZ(a); NEXT_OP();
do_adc:
    if (__builtin_expect(st & FLAG_DECIMAL, 0)) {
        adc_bcd(val, a, st);
    } else {
        const unsigned sum = (unsigned)a + val + (st & FLAG_CARRY);
        if (!((a ^ val) & 0x80u) && ((a ^ sum) & 0x80u)) st |= FLAG_OVERFLOW;
        else st &= ~FLAG_OVERFLOW;
        if (sum > 0xFFu) st |= FLAG_CARRY;
        else st &= ~FLAG_CARRY;
        a = (uint8_t)(sum & 0xFFu);
        SET_NZ(a);
    }
    NEXT_OP();
do_sbc:
    if (__builtin_expect(st & FLAG_DECIMAL, 0)) {
        sbc_bcd(val, a, st);
    } else {
        const unsigned diff = (unsigned)a - val - ((st & FLAG_CARRY) ^ FLAG_CARRY);
        if (diff < 0x100u) st |= FLAG_CARRY;
        else st &= ~FLAG_CARRY;
        if (((a ^ diff) & 0x80u) && ((a ^ val) & 0x80u)) st |= FLAG_OVERFLOW;
        else st &= ~FLAG_OVERFLOW;
        a = (uint8_t)(diff & 0xFFu);
        SET_NZ(a);
    }
    NEXT_OP();
do_cmp:
    if (a >= val) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    SET_NZ((uint8_t)(a - val));
    NEXT_OP();
do_cpx:
    if (x >= val) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    SET_NZ((uint8_t)(x - val));
    NEXT_OP();
do_cpy:
    if (y >= val) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    SET_NZ((uint8_t)(y - val));
    NEXT_OP();
do_bit:
    st = (st & ~(FLAG_SIGN | FLAG_OVERFLOW)) | (val & (FLAG_SIGN | FLAG_OVERFLOW));
    if (val & a) st &= ~FLAG_ZERO; else st |= FLAG_ZERO;
    NEXT_OP();
do_lda:
    a = val; SET_NZ(a); NEXT_OP();
do_ldx:
    x = val; SET_NZ(x); NEXT_OP();
do_ldy:
    y = val; SET_NZ(y); NEXT_OP();
do_asl: {
    uint8_t old = RD(ea);
    if (__builtin_expect((ea & 0xF000u) == 0xD000u, 0)) WR(ea, old);
    uint16_t r = (uint16_t)old << 1;
    if (r & 0xFF00u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    WR(ea, r);
    SET_NZ(r);
    NEXT_OP();
}
do_lsr: {
    uint8_t v = RD(ea);
    if (__builtin_expect((ea & 0xF000u) == 0xD000u, 0)) WR(ea, v);
    if (v & 1u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    v >>= 1;
    WR(ea, v);
    SET_NZ(v);
    NEXT_OP();
}
do_rol: {
    uint8_t old = RD(ea);
    if (__builtin_expect((ea & 0xF000u) == 0xD000u, 0)) WR(ea, old);
    uint16_t r = ((uint16_t)old << 1) | (st & FLAG_CARRY);
    if (r & 0xFF00u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    WR(ea, r);
    SET_NZ(r);
    NEXT_OP();
}
do_ror: {
    uint8_t v = RD(ea);
    if (__builtin_expect((ea & 0xF000u) == 0xD000u, 0)) WR(ea, v);
    uint8_t carry = (uint8_t)((st & FLAG_CARRY) << 7);
    if (v & 1u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY;
    v = (v >> 1) | carry;
    WR(ea, v);
    SET_NZ(v);
    NEXT_OP();
}
do_inc: {
    uint8_t old = RD(ea);
    if (__builtin_expect((ea & 0xF000u) == 0xD000u, 0)) WR(ea, old);
    uint8_t v = (uint8_t)(old + 1u);
    WR(ea, v);
    SET_NZ(v);
    NEXT_OP();
}
do_dec: {
    uint8_t old = RD(ea);
    if (__builtin_expect((ea & 0xF000u) == 0xD000u, 0)) WR(ea, old);
    uint8_t v = (uint8_t)(old - 1u);
    WR(ea, v);
    SET_NZ(v);
    NEXT_OP();
}
do_branch: {
    const int8_t off = (int8_t)RD(pc++);
    const uint16_t oldpc = pc;
    pc = (uint16_t)(pc + off);
    ticks = ((oldpc ^ pc) & 0xFF00u) ? 4 : 3;
    NEXT_OP();
}
do_branch_skip:
    pc++; ticks = 2; NEXT_OP();

    /* --- 151 Official 6502 Opcodes --- */
L00: /* BRK */
    pc++; PUSH16(pc); PUSH8(st | FLAG_BREAK); st |= FLAG_INTERRUPT;
    pc = read6502_hi(0xFFFEu) | ((uint16_t)read6502_hi(0xFFFFu) << 8);
    ticks = 7; NEXT_OP();
L01: ticks = 6; ADDR_INDX(); val = RD(ea); goto do_ora;
L05: ticks = 3; val = ram[RD(pc++)]; goto do_ora;
L06: ticks = 5; ADDR_ZP(); goto do_asl;
L08: ticks = 3; PUSH8(st | FLAG_BREAK); NEXT_OP();
L09: ticks = 2; val = RD(pc++); goto do_ora;
L0A: ticks = 2; if (a & 0x80u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY; a <<= 1; SET_NZ(a); NEXT_OP();
L0D: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_ora;
L0E: ticks = 6; ADDR_ABS(); goto do_asl;

L10: if (!(st & FLAG_SIGN)) goto do_branch; goto do_branch_skip;
L11: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_ora;
L15: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_ora;
L16: ticks = 6; ADDR_ZPX(); goto do_asl;
L18: ticks = 2; st &= ~FLAG_CARRY; NEXT_OP();
L19: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_ora;
L1D: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_ora;
L1E: ticks = 7; ADDR_ABSX(); goto do_asl;

L20: ticks = 6; ADDR_ABS(); PUSH16(pc - 1); pc = ea; NEXT_OP();
L21: ticks = 6; ADDR_INDX(); val = RD(ea); goto do_and;
L24: ticks = 3; val = ram[RD(pc++)]; goto do_bit;
L25: ticks = 3; val = ram[RD(pc++)]; goto do_and;
L26: ticks = 5; ADDR_ZP(); goto do_rol;
L28: ticks = 4; st = (PULL8() & 0xEFu) | FLAG_CONSTANT; NEXT_OP();
L29: ticks = 2; val = RD(pc++); goto do_and;
L2A: { ticks = 2; uint16_t r = ((uint16_t)a << 1) | (st & FLAG_CARRY); if (r & 0xFF00u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY; a = (uint8_t)r; SET_NZ(a); NEXT_OP(); }
L2C: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_bit;
L2D: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_and;
L2E: ticks = 6; ADDR_ABS(); goto do_rol;

L30: if (st & FLAG_SIGN) goto do_branch; goto do_branch_skip;
L31: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_and;
L35: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_and;
L36: ticks = 6; ADDR_ZPX(); goto do_rol;
L38: ticks = 2; st |= FLAG_CARRY; NEXT_OP();
L39: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_and;
L3D: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_and;
L3E: ticks = 7; ADDR_ABSX(); goto do_rol;

L40: ticks = 6; st = PULL8(); pc = PULL16(); NEXT_OP();
L41: ticks = 6; ADDR_INDX(); val = RD(ea); goto do_eor;
L45: ticks = 3; val = ram[RD(pc++)]; goto do_eor;
L46: ticks = 5; ADDR_ZP(); goto do_lsr;
L48: ticks = 3; PUSH8(a); NEXT_OP();
L49: ticks = 2; val = RD(pc++); goto do_eor;
L4A: ticks = 2; if (a & 1u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY; a >>= 1; SET_NZ(a); NEXT_OP();
L4C: ticks = 3; pc = RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8); NEXT_OP();
L4D: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_eor;
L4E: ticks = 6; ADDR_ABS(); goto do_lsr;

L50: if (!(st & FLAG_OVERFLOW)) goto do_branch; goto do_branch_skip;
L51: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_eor;
L55: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_eor;
L56: ticks = 6; ADDR_ZPX(); goto do_lsr;
L58: ticks = 2; st &= ~FLAG_INTERRUPT; NEXT_OP();
L59: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_eor;
L5D: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_eor;
L5E: ticks = 7; ADDR_ABSX(); goto do_lsr;

L60: ticks = 6; pc = (uint16_t)(PULL16() + 1u); NEXT_OP();
L61: ticks = 6; ADDR_INDX(); val = RD(ea); goto do_adc;
L65: ticks = 3; val = ram[RD(pc++)]; goto do_adc;
L66: ticks = 5; ADDR_ZP(); goto do_ror;
L68: ticks = 4; a = PULL8(); SET_NZ(a); NEXT_OP();
L69: ticks = 2; val = RD(pc++); goto do_adc;
L6A: { ticks = 2; uint8_t c0 = (uint8_t)((st & FLAG_CARRY) << 7); if (a & 1u) st |= FLAG_CARRY; else st &= ~FLAG_CARRY; a = (a >> 1) | c0; SET_NZ(a); NEXT_OP(); }
L6C: { ticks = 5; uint16_t p1 = RD(pc) | ((uint16_t)RD((uint16_t)(pc + 1)) << 8); uint16_t p2 = (p1 & 0xFF00u) | ((p1 + 1u) & 0x00FFu); pc = RD(p1) | ((uint16_t)RD(p2) << 8); NEXT_OP(); }
L6D: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_adc;
L6E: ticks = 6; ADDR_ABS(); goto do_ror;

L70: if (st & FLAG_OVERFLOW) goto do_branch; goto do_branch_skip;
L71: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_adc;
L75: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_adc;
L76: ticks = 6; ADDR_ZPX(); goto do_ror;
L78: ticks = 2; st |= FLAG_INTERRUPT; NEXT_OP();
L79: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_adc;
L7D: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_adc;
L7E: ticks = 7; ADDR_ABSX(); goto do_ror;

L81: ticks = 6; ADDR_INDX(); WR(ea, a); NEXT_OP();
L84: ticks = 3; ADDR_ZP(); WR(ea, y); NEXT_OP();
L85: ticks = 3; ADDR_ZP(); WR(ea, a); NEXT_OP();
L86: ticks = 3; ADDR_ZP(); WR(ea, x); NEXT_OP();
L88: ticks = 2; y--; SET_NZ(y); NEXT_OP();
L8A: ticks = 2; a = x; SET_NZ(a); NEXT_OP();
L8C: ticks = 4; ADDR_ABS(); WR(ea, y); NEXT_OP();
L8D: ticks = 4; ADDR_ABS(); WR(ea, a); NEXT_OP();
L8E: ticks = 4; ADDR_ABS(); WR(ea, x); NEXT_OP();

L90: if (!(st & FLAG_CARRY)) goto do_branch; goto do_branch_skip;
L91: ticks = 6; ADDR_INDY(); WR(ea, a); NEXT_OP();
L94: ticks = 4; ADDR_ZPX(); WR(ea, y); NEXT_OP();
L95: ticks = 4; ADDR_ZPX(); WR(ea, a); NEXT_OP();
L96: ticks = 4; ADDR_ZPY(); WR(ea, x); NEXT_OP();
L98: ticks = 2; a = y; SET_NZ(a); NEXT_OP();
L99: ticks = 5; ADDR_ABSY(); WR(ea, a); NEXT_OP();
L9A: ticks = 2; sp = x; NEXT_OP();
L9D: ticks = 5; ADDR_ABSX(); WR(ea, a); NEXT_OP();

LA0: ticks = 2; val = RD(pc++); goto do_ldy;
LA1: ticks = 6; ADDR_INDX(); val = RD(ea); goto do_lda;
LA2: ticks = 2; val = RD(pc++); goto do_ldx;
LA4: ticks = 3; val = ram[RD(pc++)]; goto do_ldy;
LA5: ticks = 3; val = ram[RD(pc++)]; goto do_lda;
LA6: ticks = 3; val = ram[RD(pc++)]; goto do_ldx;
LA8: ticks = 2; y = a; SET_NZ(y); NEXT_OP();
LA9: ticks = 2; val = RD(pc++); goto do_lda;
LAA: ticks = 2; x = a; SET_NZ(x); NEXT_OP();
LAC: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_ldy;
LAD: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_lda;
LAE: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_ldx;

LB0: if (st & FLAG_CARRY) goto do_branch; goto do_branch_skip;
LB1: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_lda;
LB4: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_ldy;
LB5: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_lda;
LB6: ticks = 4; ADDR_ZPY(); val = ram[ea]; goto do_ldx;
LB8: ticks = 2; st &= ~FLAG_OVERFLOW; NEXT_OP();
LB9: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_lda;
LBA: ticks = 2; x = sp; SET_NZ(x); NEXT_OP();
LBC: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_ldy;
LBD: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_lda;
LBE: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_ldx;

LC0: ticks = 2; val = RD(pc++); goto do_cpy;
LC1: ticks = 6; ADDR_INDX(); val = RD(ea); goto do_cmp;
LC4: ticks = 3; val = ram[RD(pc++)]; goto do_cpy;
LC5: ticks = 3; val = ram[RD(pc++)]; goto do_cmp;
LC6: ticks = 5; ADDR_ZP(); goto do_dec;
LC8: ticks = 2; y++; SET_NZ(y); NEXT_OP();
LC9: ticks = 2; val = RD(pc++); goto do_cmp;
LCA: ticks = 2; x--; SET_NZ(x); NEXT_OP();
LCC: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_cpy;
LCD: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_cmp;
LCE: ticks = 6; ADDR_ABS(); goto do_dec;

LD0: if (!(st & FLAG_ZERO)) goto do_branch; goto do_branch_skip;
LD1: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_cmp;
LD5: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_cmp;
LD6: ticks = 6; ADDR_ZPX(); goto do_dec;
LD8: ticks = 2; st &= ~FLAG_DECIMAL; NEXT_OP();
LD9: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_cmp;
LDD: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_cmp;
LDE: ticks = 7; ADDR_ABSX(); goto do_dec;

LE0: ticks = 2; val = RD(pc++); goto do_cpx;
LE1: ticks = 5; ADDR_INDX(); val = RD(ea); goto do_sbc;
LE4: ticks = 3; val = ram[RD(pc++)]; goto do_cpx;
LE5: ticks = 3; val = ram[RD(pc++)]; goto do_sbc;
LE6: ticks = 5; ADDR_ZP(); goto do_inc;
LE8: ticks = 2; x++; SET_NZ(x); NEXT_OP();
LE9: ticks = 2; val = RD(pc++); goto do_sbc;
LEA: ticks = 2; NEXT_OP();
LEC: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_cpx;
LED: ticks = 4; ADDR_ABS(); val = RD(ea); goto do_sbc;
LEE: ticks = 6; ADDR_ABS(); goto do_inc;

LF0: if (st & FLAG_ZERO) goto do_branch; goto do_branch_skip;
LF1: ticks = 5; ADDR_INDY_T(); val = RD(ea); goto do_sbc;
LF5: ticks = 4; ADDR_ZPX(); val = ram[ea]; goto do_sbc;
LF6: ticks = 6; ADDR_ZPX(); goto do_inc;
LF8: ticks = 2; st |= FLAG_DECIMAL; NEXT_OP();
LF9: ticks = 4; ADDR_ABSY_T(); val = RD(ea); goto do_sbc;
LFD: ticks = 4; ADDR_ABSX_T(); val = RD(ea); goto do_sbc;
LFE: ticks = 7; ADDR_ABSX(); goto do_inc;

LR:
    cpu.pc = pc;
    cpu.a = a;
    cpu.x = x;
    cpu.y = y;
    cpu.sp = sp;
    cpu.cpustatus = st;
    cpu_exec_rare(op);
    pc = cpu.pc;
    a  = cpu.a;
    x  = cpu.x;
    y  = cpu.y;
    sp = cpu.sp;
    st = cpu.cpustatus;
    ticks = cpu.ticks;
    NEXT_OP();

next_op:
    cia_clock_fast(ticks);
    c -= ticks;
    cpu.lineCycles += ticks;
    if (__builtin_expect(c <= 0, 0)) goto done_loop;
dispatch_next:
    if (__builtin_expect(!cpu.nmi && ((cpu.cia2.R[0x0D] & 0x80u) | cpu.nmiLine), 0)) {
        ticks = 7;
        cpu_do_nmi_cold(pc, sp, st);
        goto next_op;
    }
    if (__builtin_expect(!(st & FLAG_INTERRUPT) && ((cpu.vic.R[0x19] | cpu.cia1.R[0x0D]) & 0x80u), 0)) {
        ticks = 7;
        cpu_do_irq_cold(pc, sp, st);
        goto next_op;
    }
    st |= FLAG_CONSTANT;
    op = RD(pc++);
    goto *dispatch[op];

done_loop:
    cpu.pc = pc;
    cpu.a = a;
    cpu.x = x;
    cpu.y = y;
    cpu.sp = sp;
    cpu.cpustatus = st;
    cpu.cyclesPending = c;
}

void cpu_nmi()
{
    cpu.nmiLine = 1;
    printf("nmiLine=1\n");
}

void cpu_clearNmi()
{
    cpu.nmi = 0;
}

void cpu_setExactTiming()
{
    if (!cpu.exactTiming) {
        setAudioOff();
        vic_displaySimpleModeScreen();
    }
    cpu.exactTiming = 1;
    cpu.exactTiming = 0;
}

void cpu_disableExactTiming()
{
    cpu.exactTiming = 0;
    setAudioOn();
}

void cpu_reset()
{
    enableCycleCounter();
    cpu.exactTiming = 0;
    cpu.nmi = 0;
    cpu.nmiLine = 0;
    cpu.cpustatus = FLAG_CONSTANT;
    cpu.cyclesPending = 0;
    cpu.pc = read6502_hi(0xFFFCu) | ((uint16_t)read6502_hi(0xFFFDu) << 8);
    cpu.sp = 0xFD;
}
