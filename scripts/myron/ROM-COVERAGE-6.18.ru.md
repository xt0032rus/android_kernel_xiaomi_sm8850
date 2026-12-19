# Покрытие списков ROM для Linux 6.18

В `rom-load-plan-6.18.json` сохранены списки ROM, кандидаты модулей,
встроенные драйверы и зависимости из `modinfo`. Поле `baseline.missing`
содержит имена записей со статусом missing в плане system-compact-v8.

| Исходные пробелы | Кандидаты | Осталось без кандидата |
|---|---:|---:|
| vendor | 107 | 0 |
| recovery | 80 | 0 |

После раскрытия зависимостей в vendor получено 386 кандидатов и 20
встроенных драйверов, в recovery — 339 и 67 соответственно. Проверка
каждой из четырёх групп не обнаружила дублирующихся экспортов, расхождений
CRC или неразрешённых импортов. Это проверка метаданных выбранной сборки.

План остаётся `flashable=false`. Работа драйверов на устройстве не
проверена. В частности, MHI satellite требует подходящего контроллера
и offload-каналов, а конфигурация PCI-контроллера для ADSP в этой сборке
не подтверждена. Проверки загрузки, восстановления, радио, сна и периферии
остаются открытыми. Расположение recovery в образах требует согласования.
Подписи, AVB, размеры разделов и итоговый ZIP этим планом не проверяются.

## Воспроизведение

Используйте одно ядро, его конфигурацию и Module.symvers для всех сборок.
Внешние источники готовятся скриптом `prepare-vendor-external.sh` из
зафиксированного дерева SM8850. Скрипты принимают пути к локальным деревьям.
Для дополнительных драйверов предназначены `rebuild-vendor-external.sh`,
`rebuild-myron-peripherals.sh`, `rebuild-standalone.sh` и
`rebuild-wlan-variants.sh`. Основной WLAN Peach собирается из подготовленного
`wlan/qcacld-3.0` с `CONFIG_ARCH_CANOE=y`.

После сборки задайте корни `kernel` для каталога вывода ядра, `external`
для дерева build-external с каталогами qcom и nxp, `work` для каталога,
содержащего `standalone-final` и `wlan-variants`. Разрешение плана проверяет
имена, release и зависимости модулей. Выходной файл должен отсутствовать.

```bash
python3 scripts/myron/check-rom-coverage.py scripts/myron/rom-load-plan-6.18.json
python3 scripts/myron/resolve-rom-load-plan.py \
  --plan scripts/myron/rom-load-plan-6.18.json --kernel-out "$KERNEL_OUT" \
  --root "kernel=$KERNEL_OUT" --root "external=$EXTERNAL_ROOT" \
  --root "work=$WORK_ROOT" --output "$RESOLVED_PLAN"
```

`refresh-rom-load-plan.py` пересчитывает граф по текущему Kbuild и
метаданным модулей. Для входа используйте разрешённый план. Старые файлы
.ko вне modules.order не считаются результатом текущей сборки.
После обновления повторите проверку покрытия и CRC для каждой группы.
