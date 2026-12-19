# Драйверы с активными узлами Myron

Исходники взяты из [ядра Xiaomi SM8850](https://github.com/lolipuru/android_kernel_xiaomi_sm8850/tree/fe777d95f73bad46f5d23302a45ba7f1df084519), коммит `fe777d95f73bad46f5d23302a45ba7f1df084519`.

- `gh_tlmm_vm_mem_access` обслуживает `qcom,tlmm-vm-mem-access`.
- `qcom_cache_allocation` использует интерфейсы MPAM и узлы CANOE.
- `mitee_dlkm` предоставляет интерфейс MiTEE через Gunyah. Код сохранён отдельно от стандартного TEE.
- `snd-usb-audio-qmi` обслуживает `qcom,usb-audio-qmi-dev`. Вызов выделения IOMMU-домена адаптирован к API Linux 6.18.

Существующий драйвер USB audio offload для auxiliary-устройства получил отдельный параметр Kconfig, чтобы исключить конфликт имён модулей. Компиляция и проверка символов не подтверждают работу MiTEE, USB и управления кешем на устройстве. Для этого нужны загрузка и аппаратные проверки.

Дополнительно перенесены зарядка QTI, охлаждение CPU и devfreq, журнал температуры батареи и статистика CPUSS. Для зарядки поле конфигурации power_supply переведено на fwnode. Драйвер thermal vendor hooks пока не включён, поскольку в целевом ядре отсутствует соответствующая точка вызова.
