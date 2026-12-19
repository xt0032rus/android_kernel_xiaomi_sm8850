# VA minidump

Исходник и заголовок получены из Android MSM, ветка
`android-msm-p11-5.15-tm-wear-kr3-dr-p11`.

- [qcom_va_minidump.c](https://android.googlesource.com/kernel/msm/+/refs/heads/android-msm-p11-5.15-tm-wear-kr3-dr-p11/drivers/soc/qcom/qcom_va_minidump.c)
  SHA-256 исходника `f34479ac841193acc1194a580be80a2c4da9b82aa91f3359c5a45d25757ac4d0`.
- [elf.h](https://android.googlesource.com/kernel/msm/+/refs/heads/android-msm-p11-5.15-tm-wear-kr3-dr-p11/drivers/soc/qcom/elf.h)
  SHA-256 исходника `ce41f11a07148a2cb862bd3809b5107be97ce2b57c168d64947eff3a5fa15fe5`.

Буфер DMA сохраняется до отключения устройства. Драйвер требует
физического адреса в выделенном пуле и отклоняет устройство с IOMMU.
Регистрация обработчиков защищена mutex и RCU. Записи ELF ограничены
размером буфера. Вызов добавления региона разрешён из обработчика паники.
Работа с прошивкой и совместимость формата дампа требуют проверки на устройстве.
