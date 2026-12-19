# Перенос vendor и recovery

Первая группа взята из Xiaomi SM8850
[fe777d95f73bad46f5d23302a45ba7f1df084519](https://github.com/lolipuru/android_kernel_xiaomi_sm8850/tree/fe777d95f73bad46f5d23302a45ba7f1df084519).
Для проверочной сборки включается `CONFIG_MYRON_VENDOR_PORTS=m` вместе с
конфигурацией system из предыдущего этапа.

Собраны smp2p_sleepstate, qcom_fdcvs, qcom_dynamic_ramoops, altmode-glink,
core_hang_detect, glink_probe, hung_task_enh, mem-hooks, mem-offline,
microdump_collector, msm_performance, msm_show_epoch, qsee_ipc_irq_bridge,
spmi-pmic-err-debug и ddr_cdev. Объекты и modpost проверены сборкой ядра.

В mem-hooks тип аргумента restricted hook приведён к интерфейсу 6.18.
Локальная переменная mem-offline переименована из-за конфликта с API.
Для GLINK регистрация SMEM уже запускает транспорт в текущем ядре.
Старые `qcom_glink_smem_start` и `glink_native_pm_ops` отсутствуют.
Поведение при suspend/resume требует отдельной проверки на устройстве.

Успешная компиляция не подтверждает работу оборудования. Включение драйверов
в окончательный набор разделов, подпись, проверка зависимостей и загрузка
остаются отдельными этапами.
