# Модули system_dlkm

- `exynos-hvm` собран из [Android common 6.12](https://android.googlesource.com/kernel/common/+/refs/tags/android16-6.12-2025-08_r17/drivers/virt/halla/). Драйвер привязывается к `samsung,exynos-hvm`. Вызов hrtimer адаптирован к API 6.18. Наличие модуля не добавляет гипервизор Halla в Myron.
- `rust_binder` использует Rust Binder из дерева ядра. При загрузке модуль пытается выгрузить встроенный C Binder штатным механизмом `binder_try_unload_builtin`. Порядок загрузки и работу Binder нужно проверить на устройстве.
- `snd-hda-codec-hdmi` использует кодек HDA из дерева ядра. Его зависимости включаются в план вместе с модулем.

Для сборки Rust нужны совместимые rustc, исходники стандартной библиотеки, bindgen и libclang. Проверка описана в [документации ядра](https://docs.kernel.org/6.18/rust/quick-start.html).

В проверочной сборке использованы Android Rust 1.93.1 и bindgen 0.72.1. Перед запуском make добавьте каталоги bin Rust, bindgen и Clang в PATH. Установите RUST_LIB_SRC на каталог rustlib/src/rust/library, LIBCLANG_PATH на каталог с libclang.so. Проверка `make ARCH=arm64 LLVM=1 rustavailable` должна пройти до настройки CONFIG_RUST. При включении Rust меняется настройка CFI, поэтому требуется полная пересборка и повторная подпись модулей.

Для проверочного ext4-образа `system_dlkm` доступен параметр
`build-dlkm-review.py --system-inode-count 160`. Он задаёт число inode
при сохранении исходного размера раздела. Скрипт проверяет запас для
метаданных ext4. В сборке v9 осталось всего 4 свободных блока по 4096 байт.
После изменения состава модулей размер образа необходимо проверить заново.
Образы предназначены для проверки, установка на устройстве не проверена.
