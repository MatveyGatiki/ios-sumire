/*
 * sumire_board.h — данные платы Sony Xperia Z5 (sumire) для XNU-порта.
 *
 * Источник значений: LineageOS/android_kernel_sony_msm8994, cm-14.1,
 * arch/arm/boot/dts/qcom/dsi-panel-sumire.dtsi (см. ../../docs/panel.md).
 *
 * Включается при -DARM64_BOARD_SUMIRE (флаги в makedefs, патч 0001).
 * Платформенный код MSM8994 при этом остаётся под ARM64_BOARD_CONFIG_MSM8994.
 */
#ifndef _SUMIRE_BOARD_H
#define _SUMIRE_BOARD_H

#if defined(ARM64_BOARD_SUMIRE)

/* --- Панель ------------------------------------------------------------
 * dsi_cmd_mode, 1080x1920, 60 Hz. Тот же режим, что у OnePlus 2, поэтому
 * механизм op2_fb_kick_panel (MDP5 CTL0_FLUSH -> CTL0_START) переносится.
 */
#define SUM_PANEL_WIDTH        1080
#define SUM_PANEL_HEIGHT       1920
#define SUM_PANEL_FPS          60
#define SUM_PANEL_CMD_MODE     1

/* Тайминги DSI (в пикселях/строках) */
#define SUM_H_BACK_PORCH       8
#define SUM_H_PULSE_WIDTH      8
#define SUM_H_FRONT_PORCH      56
#define SUM_V_BACK_PORCH       8
#define SUM_V_PULSE_WIDTH      2
#define SUM_V_FRONT_PORCH      233

/* DSI PHY timing, qcom,mdss-dsi-panel-timings */
static const unsigned char sum_panel_phy_timings[12] = {
	0xE6, 0x38, 0x26, 0x00, 0x68, 0x66, 0x32, 0x3C, 0x2C, 0x03, 0x04, 0x00
};

/* Последовательности панели (первый вариант в dtsi, panel-name = "7") */
static const unsigned char sum_panel_on[]  = { 0x05, 0x01, 0x00, 0x00, 0x0A, 0x00, 0x01, 0x11 };
static const unsigned char sum_panel_off[] = { 0x05, 0x01, 0x00, 0x00, 0x14, 0x00, 0x01, 0x28 };
/* Второй вариант той же панели включает 0x29 (display on) вместо 0x11:
 * static const unsigned char sum_panel_on_alt[] = { 0x05, 0x01, 0x00, 0x00, 0x00, 0x00, 0x01, 0x29 };
 */

/* --- Адреса, подтверждённые деревом Sony -------------------------------- */

/* cont_splash_mem: msm8994.dtsi, reserved region
 *   reg = <0 0x03401000 0 0x2200000>   (34 MiB)
 * Тот же адрес, что использует порт OnePlus 2 (0x03401000) — удачное совпадение:
 * оба телефона на MSM8994 с одинаковой раскладкой Qualcomm.
 */
#define SUM_FB_PHYS            0x03401000ULL
#define SUM_FB_SIZE            0x02200000u

/* Тач: msm8994-kitakami_common.dtsi
 *   synaptics_clearpad@2c на i2c@f9928000 (BLSP1 QUP6, i2c_6)
 *   compatible = "synaptics,clearpad"
 *   irq_gpio = <&msm_gpio 42>, reset_gpio = <&msm_gpio 109>
 */
#define SUM_TOUCH_I2C_BASE     0xF9928000u
#define SUM_TOUCH_I2C_BUS      6
#define SUM_TOUCH_I2C_ADDR     0x2C
#define SUM_TOUCH_IRQ_GPIO     42
#define SUM_TOUCH_RESET_GPIO   109

/* Подсветка/индикатор: у sumire светодиод и вспышка сидят на PWM-каналах
 * PMI8994 (msm8994-kitakami_sumire_common.dtsi):
 *   pmi8994_pwm_1 -> somc,pwm-channel 0, max 460
 *   pmi8994_pwm_2 -> somc,pwm-channel 1, max 511
 *   pmi8994_pwm_3 -> somc,pwm-channel 2, max 154
 * Пригодится и как канал вывода (мигание), и для подсветки.
 */
#define SUM_PWM_MAX_CH0        460
#define SUM_PWM_MAX_CH1        511
#define SUM_PWM_MAX_CH2        154

/* TODO: пины подсветки и питания панели — из msm8994-kitakami_sumire_*.dtsi */
#define SUM_BL_GPIO            0

#endif /* ARM64_BOARD_SUMIRE */
#endif /* _SUMIRE_BOARD_H */
