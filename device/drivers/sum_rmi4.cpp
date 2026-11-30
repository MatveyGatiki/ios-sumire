/*
 * sum_rmi4.cpp — доступ к тачу Xperia Z5 (Synaptics ClearPad, RMI4 over I2C).
 *
 * Почему отдельный модуль: в базе OnePlus 2 тач — Synaptics S3320 с ФИКСИРОВАННОЙ
 * картой регистров (F01 ctrl 0x0E, F12 data 0x06, однобайтовый адрес,
 * OP2I2C::synaRead/synaWrite). У Z5 — полноценный RMI4: страница + 16-битный
 * адрес, таблица дескрипторов функций (PDT), функция 2D — 0x12.
 *
 * Значения для sumire (из ядра Sony):
 *   адрес на шине 0x2C, контроллер I2C 0xF9928000 (BLSP1 QUP6, i2c_6),
 *   IRQ GPIO 42, reset GPIO 109
 *   (msm8994-kitakami_common.dtsi: synaptics_clearpad@2c)
 *
 * Регистры RMI4: страница выбирается записью в 0xFF, адрес —— 16-битный:
 *   [page][addr]  -> чтение/запись
 *   (clearpad_core.c: SYN_PAGE_SELECT_OFFSET 0xFF, SYN_PAGE_ADDR(page,addr))
 *
 * НЕ СОБРАНО И НЕ ПРОВЕРЕНО: сборка требует macOS, а запуск — разблокированного
 * загрузчика. Код писан по протоколу RMI4 и по константам Sony, поэтому
 * транспорт и PDT здесь точные, а разбор отчёта F12 помечен TODO.
 */
#include <stdint.h>

#define SUM_TOUCH_I2C_ADDR   0x2C
#define SUM_RMI_PAGE_SELECT  0xFF
#define SUM_RMI_F01          0x01   /* device control / status */
#define SUM_RMI_F12          0x12   /* 2D touch */
#define SUM_RMI_PDT_START    0x00E  /* начало таблицы дескрипторов функций */
#define SUM_RMI_PDT_END      0x000

/* Транспорт: одна I2C-транзакция. Реализуется вызывающей стороной поверх
 * существующего OP2I2C::qupWrRd (он уже умеет write-then-read). */
typedef int (*sum_i2c_xfer)(uint8_t addr, const uint8_t *w, uint32_t wlen,
			    uint8_t *r, uint32_t rlen);

struct sum_rmi4 {
	sum_i2c_xfer xfer;
	uint16_t f12_control;   /* адрес control-базы F12 (страница|адрес) */
	uint16_t f12_data;      /* адрес data-базы F12 */
	uint8_t  f12_objects;   /* число объектов (пальцев) из query */
	int      ready;
};

static int sum_rmi_read(struct sum_rmi4 *d, uint16_t addr, uint8_t *buf, uint32_t len)
{
	uint8_t a[2] = { (uint8_t)(addr >> 8), (uint8_t)(addr & 0xff) };
	return d->xfer(SUM_TOUCH_I2C_ADDR, a, 2, buf, len);
}

static int sum_rmi_write(struct sum_rmi4 *d, uint16_t addr, const uint8_t *buf, uint32_t len)
{
	uint8_t w[2 + 16];
	if (len > 16) {
		return -1;
	}
	w[0] = (uint8_t)(addr >> 8);
	w[1] = (uint8_t)(addr & 0xff);
	for (uint32_t i = 0; i < len; i++) {
		w[2 + i] = buf[i];
	}
	return d->xfer(SUM_TOUCH_I2C_ADDR, w, 2 + len, NULL, 0);
}

/* Выбор страницы. На RMI4 страница 0 — «стандартная», PDT и F01/F12 живут там. */
static int sum_rmi_page(struct sum_rmi4 *d, uint8_t page)
{
	uint8_t v = page;
	return sum_rmi_write(d, SUM_RMI_PAGE_SELECT, &v, 1);
}

/*
 * Скан PDT: записи по 6 байт {query, cmd, control, data, bits, function},
 * начиная с адреса 0x00E, пока не встретится function == 0 (конец) или адрес
 * не выйдет за 0x0FF. Страница вычисляется как старший байт адреса.
 */
int sum_rmi4_scan(struct sum_rmi4 *d)
{
	uint16_t addr = SUM_RMI_PDT_START;
	uint8_t e[6];

	if (sum_rmi_page(d, 0) != 0) {
		return -1;
	}
	for (int guard = 0; guard < 64; guard++) {
		if (addr > 0x0FF) {
			break;
		}
		if (sum_rmi_read(d, addr, e, sizeof(e)) != 0) {
			return -1;
		}
		if (e[5] == 0x00) {         /* end of PDT */
			break;
		}
		if (e[5] == SUM_RMI_F12) {
			d->f12_control = (uint16_t)((addr & 0xFF00) | e[2]);
			d->f12_data    = (uint16_t)((addr & 0xFF00) | e[3]);
			/* query[0] у F12: число объектов в младших 4 битах */
			uint8_t q = 0;
			if (sum_rmi_read(d, (uint16_t)((addr & 0xFF00) | e[0]), &q, 1) == 0) {
				d->f12_objects = (uint8_t)(q & 0x0F);
			}
			d->ready = 1;
		}
		addr = (uint16_t)(addr + sizeof(e));
	}
	return d->ready ? 0 : -1;
}

/* Сброс тача по GPIO 109 и ожидание готовности — на стороне платы (GPIO-контроллер). */

/*
 * Чтение отчёта F12.
 *
 * TODO(сверить): точные смещения внутри data-базы зависят от конфигурации
 * функций. В драйвере Sony они заданы ID, а не сырыми байтами:
 *   clearpad_core.c: F12_2D_DATA_SENSED_OBJECTS = 1, F12_2D_DATA_OBJ_ATTENTION = 15
 * То есть data[1] — число распознанных объектов, дальше идут записи объектов.
 * Пока читаем первые 2 + 8*f12_objects байт и отдаём как есть: разбор координат
 * дописывается после сверки с clearpad_core.c и первой проверки на телефоне.
 */
int sum_rmi4_read_report(struct sum_rmi4 *d, uint8_t *buf, uint32_t len)
{
	if (!d->ready || len < 2) {
		return -1;
	}
	return sum_rmi_read(d, d->f12_data, buf, len);
}

/*
 * Определение устройства: страница 0, чтение F01 query/status, чтобы убедиться,
 * что по адресу 0x2C действительно RMI4 (а не пустая шина).
 * F01 data[0] — device status,	data[1] — interrupt status.
 */
int sum_rmi4_probe(struct sum_rmi4 *d, sum_i2c_xfer xfer)
{
	uint8_t st[2] = { 0 };
	uint16_t f01_data = 0x0004;   /* в стандартном RMI4 F01 data на 0x04 */

	d->xfer = xfer;
	d->ready = 0;
	if (sum_rmi_page(d, 0) != 0) {
		return -1;
	}
	if (sum_rmi_read(d, f01_data, st, sizeof(st)) != 0) {
		return -1;
	}
	return sum_rmi4_scan(d);
}
