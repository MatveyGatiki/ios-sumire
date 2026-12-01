# Карта памяти Z5 (из /proc/iomem в TWRP)

Снято 2026-12-01 в TWRP 3.2.3-0 (root). Это настоящая карта, а не догадки: она заменила
предположения в ADT.

```
adb.exe : * daemon not running; starting now at tcp:5037
строка:5 знак:1
+ & $adb shell "cat /proc/iomem" 2>&1 | Out-File -FilePath "$ws\.work\s ...
+ ~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
    + CategoryInfo          : NotSpecified: (* daemon not ru...now at tcp:5037:String) [], RemoteException
    + FullyQualifiedErrorId : NativeCommandError
 
* daemon started successfully
00000000-061fffff : System RAM
  00080000-01262b73 : Kernel code
  01615000-01978307 : Kernel data
06200000-0623ffff : ramdump_memdesc
06240000-0627ffff : rdtags_mem
06280000-062c0fff : last_kmsg
062c1000-062c5fff : amsslog
06300000-069fffff : System RAM
10200000-1fdfffff : System RAM
1fe00000-1fe0ffff : persistent_ram
1fe10000-1fe1ffff : persistent_ram
1fe20000-1fe2ffff : persistent_ram
1fe30000-1fe3ffff : persistent_ram
1fe40000-1fe4ffff : persistent_ram
1fe50000-1fe5ffff : persistent_ram
1fe60000-1fe6ffff : persistent_ram
1fe70000-1ff6ffff : persistent_ram
1ff70000-1ff7ffff : persistent_ram
1ff80000-1fffffff : persistent_ram
20000000-5fffffff : System RAM
80000000-dfffffff : System RAM
f9017000-f9017fff : msm-watchdog
f9109000-f910dfff : /soc/cci@f9100000/pmu@a000
f920c100-f92fbfff : f9200000.dwc3
f9824900-f9824a9f : mmc0
f98a4900-f98a4a1b : mmc1
f9923000-f9923fff : spi_qsd
f9924000-f9924fff : f9924000.i2c
f9926000-f9926fff : f9926000.i2c
f9928000-f9928fff : f9928000.i2c
f9967000-f9967fff : f9967000.i2c
f9b38000-f9b387ff : qmp_phy_base
f9b3e000-f9b3e3fe : qmp_ahb2phy_base
fc190020-fc190023 : /soc/qcom,npa-dump@0xfc190020
fc401680-fc401683 : restart_reg
fc4281d0-fc4291cf : vmpm
fc4a8000-fc4a9fff : tsens_physical
fc4ab000-fc4ab003 : /soc/restart@fc4ab000
fc4bc000-fc4bcfff : tsens_eeprom_physical
fc597000-fc597da7 : phy_mem
fc820000-fc82001f : rmb_base
fc880000-fc8800ff : qdsp6_base
fd860000-fd860fff : fd_vbif
fd878000-fd8787ff : fd_core
fd87c000-fd87c7ff : fd_misc
fda00020-fda0002f : csi_clk_mux
fda00030-fda00033 : csiphy_clk_mux
fda00038-fda0003b : csiphy_clk_mux
fda00040-fda00043 : csiphy_clk_mux
fda04000-fda040ff : fda04000.qcom,cpp
fda08000-fda083ff : fda08000.qcom,csid
fda08400-fda087ff : fda08400.qcom,csid
fda08800-fda08bff : fda08800.qcom,csid
fda08c00-fda08cff : fda08c00.qcom,csid
fda0a000-fda0a4ff : fda0a000.qcom,ispif
fda0ac00-fda0adff : fda0ac00.qcom,csiphy
fda0b000-fda0b1ff : fda0b000.qcom,csiphy
fda0b400-fda0b5ff : fda0b400.qcom,csiphy
fda0c000-fda0cfff : fda0c000.qcom,cci
fdb00000-fdb3ffff : kgsl-3d0
fec00000-fedfffff : fdd00000.qcom,ocmem

```

## Что из этого следует для ADT

- Непрерывные области System RAM: `0x00000000-0x061FFFFF`, `0x06300000-0x069FFFFF`,
  `0x10200000-0x1FDFFFFF`, `0x20000000-0x5FFFFFFF` (1 ГиБ), `0x80000000-0xDFFFFFFF` (1.5 ГиБ).
- Самый крупный непрерывный блок — **`0x80000000` размером 1.5 ГиБ**: он выбран как
  `dram-base`/`dram-size` в `device/adt/mkadt_sumire.py`.
- `0x1FE00000-0x1FFFFFFF` — ramoops (`persistent_ram`), 2 МиБ. Именно туда пишет шим.
- `msm-watchdog` = `0xf9017000` — совпадает с адресом, который использует шим.
- `restart@fc4ab000` — PS_HOLD, по нему шим выключает телефон.
- `mmc0` = `0xf9824900` — тот же контроллер, что у OnePlus 2.

## Состояние отладочного канала

`/sys/fs/pstore` в TWRP существует и пуст: ядро регистрирует ramoops
(`dmesg`: `ramoops: attached 0x200000@0x1fe00000`), но наших записей не видит.
Значит формат записи шима не совпадает с тем, что ждёт это ядро, либо шим не доходит
до записи. Нужен либо корректный persistent_ram-заголовок, либо запись лога в сырой
раздел eMMC.