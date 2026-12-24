// Virtual DMA Services (INT 4Bh) helpers for bus-master DMA from INT 13h.
//
// Disk controllers DMA straight to the address they are given, and INT 13h
// callers pass a real-mode segment:offset. That only equals the physical
// address while paging is off. Under EMM386, QEMM or Windows 386 enhanced
// mode the CPU runs in V86 mode with paging: a buffer in a UMB, the EMS page
// frame or a DOS box is mapped elsewhere, and a DMA to its linear address
// silently overwrites unrelated memory. Memory managers provide VDS for
// exactly this: lock the buffer and get its physical address.
//
// SeaBIOS's own data (stacks, PRD tables, qTDs, bounce buffer) is assumed to
// be identity mapped; that holds because CONFIG_MALLOC_UPPERMEMORY=n keeps it
// in the EBDA below 640 KB, which memory managers never remap.
//
// This file may be distributed under the terms of the GNU LGPLv3 license.
#ifndef __VDS_H
#define __VDS_H

#include "biosvar.h" // GET_FARVAR
#include "bregs.h" // struct bregs
#include "farptr.h" // FLATPTR_TO_SEG
#include "stacks.h" // call16_int
#include "string.h" // memset

#define VDS_BDA_FLAGS     0x7b    // BDA byte; bit 5 set = VDS present
#define VDS_PRESENT       0x20
#define VDS_LOCK          0x8103
#define VDS_UNLOCK        0x8104
#define VDS_NO_AUTOBUFFER 0x0004

struct vds_dds {
    u32 size;
    u32 offset;
    u16 seg;
    u16 buffer_id;
    u32 physaddr;
} PACKED;

// True when running in V86 mode (EMM386/QEMM/Windows). SMSW is not
// trapped in V86 mode, unlike MOV from CR0.
static inline int
in_v86_mode(void)
{
    u16 msw;
    asm volatile("smsw %0" : "=r"(msw));
    return msw & 1;
}

static inline int
vds_call(u16 func, struct vds_dds *dds)
{
    struct bregs br;
    memset(&br, 0, sizeof(br));
    br.ax = func;
    br.dx = func == VDS_LOCK ? VDS_NO_AUTOBUFFER : 0;
    br.es = GET_SEG(SS);
    br.di = (u32)dds;
    call16_int(0x4b, &br);
    return br.flags & F_CF ? -1 : 0;
}

// Lock a region and get its physical address. Returns 0 on success, -1 if
// VDS is absent or the region is not physically contiguous.
static inline int
vds_lock(struct vds_dds *dds, void *buf_fl, u32 bytes)
{
    if (!(GET_FARVAR(SEG_BDA, *(u8*)VDS_BDA_FLAGS) & VDS_PRESENT))
        return -1;
    memset(dds, 0, sizeof(*dds));
    dds->size = bytes;
    // Segment 0 with a 32-bit linear offset also covers HMA buffers.
    dds->seg = 0;
    dds->offset = (u32)buf_fl;
    if (vds_call(VDS_LOCK, dds))
        return -1;
    if (dds->size < bytes) {
        vds_call(VDS_UNLOCK, dds);
        return -1;
    }
    return 0;
}

static inline void
vds_unlock(struct vds_dds *dds)
{
    vds_call(VDS_UNLOCK, dds);
}

// Real-mode far pointer for a flat address below 1 MB + 64 KB. Addresses
// in the HMA (DOS=HIGH buffers) need segment 0xFFFF.
static inline u16
far_seg(void *p)
{
    return (u32)p >= 0x100000 ? 0xffff : FLATPTR_TO_SEG(p);
}

static inline void *
far_off(void *p)
{
    return (void*)((u32)p >= 0x100000 ? (u32)p - 0xffff0 : FLATPTR_TO_OFFSET(p));
}

#endif // vds.h
