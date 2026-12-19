# GENI HS UART

Экспериментальная опция SERIAL_QCOM_GENI_LEGACY_HS добавляет привязку
qcom,msm-geni-serial-hs к встроенному qcom_geni_serial. Для старого
compatible используются FIFO и имя тактового сигнала se-clk. Устройство
создаётся как ttyHS. Обычная привязка qcom,geni-uart сохраняет режим DMA.

Основание для выбора FIFO — [исходник Qualcomm](https://android.googlesource.com/kernel/msm/+/e25629217e8250b56fd2fa4338e4d93e117e50ca/drivers/tty/serial/msm_geni_serial.c)
с `FIFO_MODE`. Полная совместимость со штатным модулем 6.12 не подтверждена.
SHA-256 исходника `86b3779191485cebceb31d49441b18e0ea08bfd7a283c6bafd67e8b0f3223e64`.
В частности, свойства qcom,wakeup-byte, qcom,auto-suspend-disable и
qcom,suspend-ignore-children не реализованы. Однопроводный UART не
поддерживается. Проверить работу обоих портов, тактирование, передачу,
пробуждение и сон необходимо на устройстве.

В восьми DTB Myron проверены включённые HS-узлы, имена часов и
межсоединений. Скрипт map-geni-legacy-hs.py сверяет конфигурацию,
встроенный драйвер и его alias, DTB и отсутствие экспортов штатного
модуля. Он исключает msm_geni_serial из списка загрузки только в
проверочном плане. Сценарии ROM с явной загрузкой модуля требуют проверки.
