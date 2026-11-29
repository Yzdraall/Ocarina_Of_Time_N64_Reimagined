#pragma once

/*
 * M4 display-list command (C and C++). Free LUS opcode 0x4B (0x41 and 0x4B+ are unused by lus_gbi.h).
 *
 * gSPM4PreHud: boundary between the 3D world and the 2D overlay (HUD, KaleidoScope, text, fades). The renderer
 * ends the HDR scene here (MSAA resolve, bloom, tonemap) and draws everything after it into the 8-bit game
 * framebuffer untouched. Emitted once per frame by Play_Draw at the start of OVERLAY; frames without it (title,
 * file select) get an exact passthrough at the end of the frame.
 */
#define M4_G_PREHUD 0x4B

#define gSPM4PreHud(pkt)                                  \
    {                                                     \
        Gfx* _g4 = (Gfx*)(pkt);                           \
        _g4->words.w0 = (unsigned int)M4_G_PREHUD << 24;  \
        _g4->words.w1 = 0;                                \
    }
