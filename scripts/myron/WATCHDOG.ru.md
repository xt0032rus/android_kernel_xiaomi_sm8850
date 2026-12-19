# Watchdog Myron

Экспериментальный перенос qcom_wdt_core и qcom_soc_wdt основан на
drivers/soc/qcom из Android MSM 5.15
(https://android.googlesource.com/kernel/msm/+/refs/heads/android-msm-p11-5.15-tm-wear-kr3-dr-p11/).
Параметры bark, pet, IPI и wakeup читаются из DT. Проверяется, что pet
меньше bark. Удаление освобождает регистрацию minidump и уведомления.

Старый вызов qcom_scm_sec_wdog_deactivate отсутствует в текущем SCM API.
Запись в disable возвращает EOPNOTSUPP, пока защищённый интерфейс не
подтверждён. Параметры аппаратного таймера и политика suspend требуют
проверки на устройстве. Ошибка может привести к аппаратному сбросу.
Проверочные образы непригодны для прошивки.
