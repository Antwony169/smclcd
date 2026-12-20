/*
 * AT89C513xA.h - Analysis stub of SDCC's chip header, for cppcheck only (the
 * real one uses SDCC's SFR/SBIT syntax, which cppcheck does not understand).
 * Declares each register and port bit the firmware uses as a volatile object,
 * so cppcheck and its MISRA addon can check every access. Never compiled.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef AT89C513XA_ANALYSIS_STUB_H
#define AT89C513XA_ANALYSIS_STUB_H

#include <stdbool.h>
#include <stdint.h>

/* Special function registers */
extern volatile uint8_t P0;
extern volatile uint8_t P1;
extern volatile uint8_t TMOD;
extern volatile uint8_t TCON;
extern volatile uint8_t TH0;
extern volatile uint8_t TL0;
extern volatile uint8_t TH1;
extern volatile uint8_t TL1;
extern volatile uint8_t T2CON;
extern volatile uint8_t RCAP2H;
extern volatile uint8_t RCAP2L;
extern volatile uint8_t TH2;
extern volatile uint8_t TL2;
extern volatile uint8_t PLLCON;
extern volatile uint8_t PLLDIV;
extern volatile uint8_t USBCON;
extern volatile uint8_t USBADDR;
extern volatile uint8_t USBINT;
extern volatile uint8_t UEPNUM;
extern volatile uint8_t UEPCONX;
extern volatile uint8_t UEPSTAX;
extern volatile uint8_t UEPRST;
extern volatile uint8_t UEPDATX;
extern volatile uint8_t UBYCTLX;
extern volatile uint8_t WDTPRG;
extern volatile uint8_t WDTRST;
extern volatile uint8_t FCON;
extern volatile uint8_t AUXR1;

/* Bit-addressable port and control bits */
extern volatile bool P2_0;
extern volatile bool P3_0;
extern volatile bool P3_1;
extern volatile bool P3_5;
extern volatile bool P3_6;
extern volatile bool P3_7;
extern volatile bool EA;
extern volatile bool ET0;
extern volatile bool TR0;
extern volatile bool ET1;
extern volatile bool TR1;
extern volatile bool TF1;
extern volatile bool PT1L;
extern volatile bool ET2;
extern volatile bool TR2;
extern volatile bool TF2;

/* SDCC's compiler.h: one machine cycle */
#define NOP() ((void)0)

#endif /* AT89C513XA_ANALYSIS_STUB_H */
