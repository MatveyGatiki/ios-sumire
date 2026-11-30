/*
 * sum_battery.h — значения батареи Xperia Z5 (sumire) из ядра Sony.
 *
 * Источник: arch/arm/boot/dts/qcom/batterydata-kitakami-sumire-lg.dtsi и
 * -send.dtsi (LineageOS/android_kernel_sony_msm8994, cm-14.1). Два файла —
 * два варианта аккумулятора (LG и Send), значения почти совпадают.
 *
 * Полная таблица qcom,fg-profile-data (кривая разряда) в репозиторий не
 * копируется: она большая и принадлежит vendor-ядру. Для порта нужны пороги
 * и константы ниже; профиль подключается из дерева Sony при сборке.
 */
#ifndef _SUM_BATTERY_H
#define _SUM_BATTERY_H

#if defined(ARM64_BOARD_SUMIRE)

/* Пороги заряда */
#define SUM_BATT_MAX_UV          4350000   /* qcom,max-voltage-uv */
#define SUM_BATT_CUTOFF_UV       3400000   /* qcom,v-cutoff-uv  */
#define SUM_BATT_CHG_TERM_UA     100000    /* qcom,chg-term-ua  */

/* Компенсация сопротивления (вариант LG) */
#define SUM_BATT_RSLOW_C1        2515730
#define SUM_BATT_RSLOW_C2        2555531
#define SUM_BATT_RS_TO_RSLOW     1236178
#define SUM_BATT_RSLOW_THR       0x99

/* Вариант Send (другой аккумулятор в той же модели) */
#define SUM_BATT_SEND_RSLOW_C1   2527374
#define SUM_BATT_SEND_RSLOW_C2   2713627
#define SUM_BATT_SEND_RS_TO_RSLOW 1327194

/*
 * TODO: точная ёмкость (мА·ч) в dtsi не указана — паспортные 2900 мА·ч.
 * Проверить по /sys/class/power_supply/*/charge_full на живом Android
 * (нужен root) либо по qcom,fg-profile-data при подключении профиля.
 */

#endif /* ARM64_BOARD_SUMIRE */
#endif /* _SUM_BATTERY_H */
