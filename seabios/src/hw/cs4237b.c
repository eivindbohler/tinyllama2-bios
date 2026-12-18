// ISA Plug and Play setup of the TinyLlama's on-board Crystal CS4237B.
//
// The CS4237B is an ISA PnP device: after power-on all of its logical
// devices are inactive until software isolates the card and programs
// resources. Until now that was left to the UNISOUND TSR in AUTOEXEC.BAT,
// so Windows 3.11 drivers and games started before it found no sound card.
//
// The card's own resource data (CS4237B/CS4237B.ASM) also lists resources
// that do not exist on this board: only DRQ1/DACK1 and IRQ 5/7/11/12/15 are
// wired (IRQ 9 is not, and is used by USB). The BIOS therefore programs a
// fixed, known-good set, with the IRQs chosen in BIOS setup:
//
//   LDN 0  WSS 534, OPL 388, SB 220, IRQ (setup), DMA 1 (playback+capture)
//   LDN 1  Game port 200
//   LDN 2  Control 120
//   LDN 3  MPU-401 330, IRQ (setup, or none)
//
// => SET BLASTER=A220 I<irq> D1 P330 T4
//
// This file may be distributed under the terms of the GNU LGPLv3 license.

#include "output.h" // dprintf
#include "string.h" // memset
#include "util.h" // udelay
#include "x86.h" // outb

#define PNP_ADDRESS     0x279
#define PNP_WRITE_DATA  0xa79
#define PNP_READ_PORT   0x20b   // any free port in 0x203-0x3ff, bits 1:0 = 3

#define PNP_REG_SET_RD_DATA   0x00
#define PNP_REG_ISOLATION     0x01
#define PNP_REG_CONFIG_CTRL   0x02
#define PNP_REG_WAKE          0x03
#define PNP_REG_CSN           0x06
#define PNP_REG_LDN           0x07
#define PNP_REG_ACTIVATE      0x30
#define PNP_REG_IO_RANGE_CHK  0x31
#define PNP_REG_IO_BASE(n)    (0x60 + 2 * (n))
#define PNP_REG_IRQ           0x70
#define PNP_REG_IRQ_TYPE      0x71
#define PNP_REG_DMA(n)        (0x74 + (n))

#define PNP_CTRL_RESET_CSN    0x04
#define PNP_CTRL_WAIT_FOR_KEY 0x02
#define PNP_IRQ_EDGE_HIGH     0x02
#define PNP_DMA_NONE          4

#define CS_WSS_BASE   0x534
#define CS_OPL_BASE   0x388
#define CS_SB_BASE    0x220
#define CS_GAME_BASE  0x200
#define CS_CTRL_BASE  0x120
#define CS_MPU_BASE   0x330
#define CS_DMA        1

// PnP serial identifier of the card: vendor CSC, product 7537.
static const u8 cs4237b_vendor_id[4] = { 0x0e, 0x63, 0x75, 0x37 };

static void
pnp_write(u8 reg, u8 val)
{
    outb(reg, PNP_ADDRESS);
    outb(val, PNP_WRITE_DATA);
}

static void
pnp_send_key(void)
{
    u8 code = 0x6a;
    int i;
    outb(0, PNP_ADDRESS);
    outb(0, PNP_ADDRESS);
    for (i = 0; i < 32; i++) {
        outb(code, PNP_ADDRESS);
        code = (code >> 1) | (((code ^ (code >> 1)) & 1) << 7);
    }
}

// Run one round of serial isolation. Returns 0 and fills id[9] when a card
// identified itself with a valid checksum.
static int
pnp_isolate_one(u8 id[9])
{
    u8 checksum = 0x6a;
    int i;

    memset(id, 0, 9);
    outb(PNP_REG_ISOLATION, PNP_ADDRESS);
    udelay(1000);
    for (i = 0; i < 72; i++) {
        u8 a = inb(PNP_READ_PORT);
        u8 b = inb(PNP_READ_PORT);
        int bit = (a == 0x55 && b == 0xaa);
        udelay(250);
        if (i < 64)
            checksum = ((((checksum ^ (checksum >> 1)) & 1) ^ bit) << 7)
                       | (checksum >> 1);
        if (bit)
            id[i / 8] |= 1 << (i % 8);
    }
    if (!id[0] && !id[1] && !id[2] && !id[3])
        return -1;
    if (id[8] != checksum)
        return -1;
    return 0;
}

static void
pnp_config_ldn(u8 ldn, const u16 *io, int nio, u8 irq, u8 dma0, u8 dma1)
{
    int i;
    pnp_write(PNP_REG_LDN, ldn);
    pnp_write(PNP_REG_ACTIVATE, 0);
    for (i = 0; i < nio; i++) {
        pnp_write(PNP_REG_IO_BASE(i), io[i] >> 8);
        pnp_write(PNP_REG_IO_BASE(i) + 1, io[i] & 0xff);
    }
    pnp_write(PNP_REG_IRQ, irq);
    pnp_write(PNP_REG_IRQ_TYPE, PNP_IRQ_EDGE_HIGH);
    pnp_write(PNP_REG_DMA(0), dma0);
    pnp_write(PNP_REG_DMA(1), dma1);
    pnp_write(PNP_REG_IO_RANGE_CHK, 0);
    pnp_write(PNP_REG_ACTIVATE, 1);
}

static int
sb_dsp_reset(void)
{
    int i;
    outb(1, CS_SB_BASE + 0x6);
    udelay(10);
    outb(0, CS_SB_BASE + 0x6);
    for (i = 0; i < 1000; i++) {
        if ((inb(CS_SB_BASE + 0xe) & 0x80) && inb(CS_SB_BASE + 0xa) == 0xaa)
            return 0;
        udelay(10);
    }
    return -1;
}

static void
sb_mixer_write(u8 reg, u8 val)
{
    outb(reg, CS_SB_BASE + 0x4);
    outb(val, CS_SB_BASE + 0x5);
}

// Isolate and activate the CS4237B. irq: SB/WSS IRQ (5, 7, 11 or 15);
// mpu_irq: MPU-401 IRQ (11, 15) or 0 for none. Returns 0 on success.
int
cs4237b_setup(u8 irq, u8 mpu_irq)
{
    u8 id[9];
    int i;

    if (mpu_irq == irq)
        mpu_irq = 0;

    // Reset all card select numbers, then isolate.
    pnp_send_key();
    pnp_write(PNP_REG_CONFIG_CTRL, PNP_CTRL_RESET_CSN);
    msleep(2);
    pnp_send_key();
    pnp_write(PNP_REG_WAKE, 0);
    pnp_write(PNP_REG_SET_RD_DATA, PNP_READ_PORT >> 2);
    udelay(1000);

    if (pnp_isolate_one(id)) {
        dprintf(1, "CS4237B: no ISA PnP card found\n");
        pnp_write(PNP_REG_CONFIG_CTRL, PNP_CTRL_WAIT_FOR_KEY);
        return -1;
    }
    dprintf(1, "ISA PnP card %02x%02x%02x%02x serial %02x%02x%02x%02x\n"
            , id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7]);
    pnp_write(PNP_REG_CSN, 1);
    if (memcmp(id, cs4237b_vendor_id, sizeof(cs4237b_vendor_id)) != 0) {
        dprintf(1, "CS4237B: unexpected card, leaving it alone\n");
        pnp_write(PNP_REG_CONFIG_CTRL, PNP_CTRL_WAIT_FOR_KEY);
        return -1;
    }

    // Wake[CSN 1] puts the card into the configuration state.
    pnp_write(PNP_REG_WAKE, 1);

    // Order of I/O descriptors in LDN 0: WSS, synth (OPL), SB.
    static const u16 wss_io[3] = { CS_WSS_BASE, CS_OPL_BASE, CS_SB_BASE };
    static const u16 game_io[1] = { CS_GAME_BASE };
    static const u16 ctrl_io[1] = { CS_CTRL_BASE };
    static const u16 mpu_io[1] = { CS_MPU_BASE };
    pnp_config_ldn(0, wss_io, 3, irq, CS_DMA, CS_DMA);
    pnp_config_ldn(1, game_io, 1, 0, PNP_DMA_NONE, PNP_DMA_NONE);
    pnp_config_ldn(2, ctrl_io, 1, 0, PNP_DMA_NONE, PNP_DMA_NONE);
    pnp_config_ldn(3, mpu_io, 1, mpu_irq, PNP_DMA_NONE, PNP_DMA_NONE);

    pnp_write(PNP_REG_CONFIG_CTRL, PNP_CTRL_WAIT_FOR_KEY);

    // Wait for the codec to finish its initialisation (INIT bit clear).
    for (i = 0; i < 100 && (inb(CS_WSS_BASE) & 0x80); i++)
        msleep(1);

    if (sb_dsp_reset()) {
        dprintf(1, "CS4237B: SB DSP did not answer after activation\n");
        return -1;
    }

    // Sane mixer defaults (Sound Blaster Pro mixer emulation): output on,
    // and line-in, mic and CD muted - unmuted, unconnected inputs are a
    // common source of hiss and feedback howl at power-on.
    sb_mixer_write(0x00, 0x00); // mixer reset
    sb_mixer_write(0x22, 0xcc); // master
    sb_mixer_write(0x04, 0xcc); // voice / wave
    sb_mixer_write(0x26, 0xcc); // FM
    sb_mixer_write(0x28, 0x00); // CD
    sb_mixer_write(0x2e, 0x00); // line in
    sb_mixer_write(0x0a, 0x00); // mic

    dprintf(1, "CS4237B: SB 220 IRQ %d DMA 1, WSS 534, OPL 388, MPU 330 IRQ %d\n"
            , irq, mpu_irq);
    return 0;
}
