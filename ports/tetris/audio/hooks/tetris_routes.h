/*
 * CMF Phone 1 (tetris, MT6878): ALSA mixer routes for OH 7.0's ALSA adapter hooks.
 * Derived from stock /vendor/etc/audio_device.xml and live /dev/snd/controlC0 DAPM graph.
 */
#ifndef TETRIS_ROUTES_H
#define TETRIS_ROUTES_H

struct TetrisCtl {
    const char *name;
    const char *value;
};

/* Playback_1 (DL0) -> I2SOUT4 -> aw882xx smart PA (bottom speaker).
 * Awinic ADSP RX/COPP hooks are kept disabled so playback runs cleanly directly over
 * MT6878 AFE I2SOUT4 without requiring Android's AudioHAL ADSP parameter daemon. */
static const struct TetrisCtl g_spkRouteOn[] = {
    { "I2SOUT4_CH1 DL0_CH1", "1" },
    { "I2SOUT4_CH2 DL0_CH2", "1" },
    { "aw882xx_rx_switch", "Disable" },
    { "aw882xx_copp_switch", "Disable" },
    { "aw_dev_0_prof", "Music" },
    { "aw_dev_0_switch", "Enable" },
    { "aw_dev_0_volume", "24" },
};

/* Capture_1 (VUL9) <- ADDA_UL <- MT6369 dual analog microphones (AIN0 bottom, AIN2 top). */
static const struct TetrisCtl g_micRouteOn[] = {
    { "UL9_CH1 ADDA_UL_CH1", "1" },
    { "UL9_CH2 ADDA_UL_CH2", "1" },
    { "ADDA_UL_Mux", "MTKAIF" },
    { "MISO0_MUX", "UL1_CH1" },
    { "MISO1_MUX", "UL1_CH2" },
    { "UL_SRC_MUX", "AMIC" },
    { "ADC_L_Mux", "Left Preamplifier" },
    { "PGA_L_Mux", "AIN0" },
    { "ADC_R_Mux", "Right Preamplifier" },
    { "PGA_R_Mux", "AIN2" },
    { "PGA1 Volume", "3" },
    { "PGA2 Volume", "3" },
};

#endif /* TETRIS_ROUTES_H */
