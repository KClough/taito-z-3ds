/* Skipping whole periods of the games' waiting loops: the CPU's state after the skip is what running them would
 * give (the loop's PC, nothing written), only the host's time is saved. Called with no interrupt about to be taken.
 * Returns the cycles still to run. BSD-3-Clause, see LICENSE. */
#include "tz.h"
#include "m68k.h"
unsigned int m68k_read_memory_16(unsigned int address);
unsigned int m68k_read_memory_8(unsigned int address);
int tz_idle_skip(int cpu, int cycles)
{
    unsigned pc = m68k_get_reg(NULL, M68K_REG_PC);
    switch (g_tz->game) {
    case TZ_CHASEHQ:
        if (cpu == 0 && pc == 0x252) return cycles % 10;                                   /* bra * */
        if (cpu == 1 && !m68k_read_memory_16(0x100804)) {                                     /* tst.w $100804 (16) / beq (10) */
            if (pc == 0x4d8) return cycles % 26;
            if (pc == 0x4de && (m68k_get_reg(NULL, M68K_REG_SR) & 4)) return cycles <= 10 ? cycles : 10 + (cycles - 10) % 26;
        }
        break;
    case TZ_SCI:
        if (cpu == 0 && (pc == 0xffe || pc == 0x1002)) {                                       /* tst.b -$69be(a5) (12) / beq (10) */
            if (m68k_read_memory_8((m68k_get_reg(NULL, M68K_REG_A5) - 0x69be) & 0xffffff)) break;
            if (pc == 0xffe) return cycles % 22;
            if (m68k_get_reg(NULL, M68K_REG_SR) & 4) return cycles <= 10 ? cycles : 10 + (cycles - 10) % 22;
        }
        if (cpu == 1 && !m68k_read_memory_16(0x200804)) {                                     /* tst.w $200804 (16) / beq (10) */
            if (pc == 0x4d6) return cycles % 26;
            if (pc == 0x4dc && (m68k_get_reg(NULL, M68K_REG_SR) & 4)) return cycles <= 10 ? cycles : 10 + (cycles - 10) % 26;
        }
        break;
    }
    return cycles;
}
