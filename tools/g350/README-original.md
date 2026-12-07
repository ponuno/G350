# gtav-recomp на ROCKNIX для BattleXP G350

Первый этап порта под RK3326, Cortex-A35 и Mali-G31. Патч рассчитан на коммит upstream `2a76184f563e4b604a88bea8eeed1334e77f3220` из доступной локальной копии. Опубликованный v0.5.0 новее. Для переноса патча на него начните с `git apply --check`.

## Сборка

1. В корне исходников `gtav-recomp` примените `git apply gtav-recomp-linux-aarch64.patch`. Подготовьте совместимые версии ReXGlue SDK, Plume и XenosRecomp с патчами из того же коммита, как описано в upstream `docs/RELEASE_CLEANROOM.md`.
2. Соберите SDK и `gtav_fast` на Linux-хосте с Clang 20, используя AArch64 sysroot для установленного на G350 выпуска ROCKNIX. У runtime, SDL и зависимостей должно быть одно целевое ABI. Собирайте с `-march=armv8-a -mtune=cortex-a35`. Проверьте конфигурацию SDL с Wayland. На x86-64 хосте DXC может собрать встроенные шейдеры во время сборки. На AArch64 хосте можно передать уже собранные заголовки через `GTAV_PREBUILT_NATIVE_SHADERS`.

   ```sh
   cmake -S gtav -B build-g350 -G Ninja \
     -DCMAKE_TOOLCHAIN_FILE="$ROCKNIX_TOOLCHAIN" \
     -DCMAKE_BUILD_TYPE=Release \
     -DCMAKE_CXX_FLAGS="-march=armv8-a -mtune=cortex-a35" \
     -DGTAV_GAME_DLL=ON -DGTAV_FORCE_BC_DECODE=ON \
     -Drexglue_DIR="$REX_SDK_PREFIX/lib/cmake/rexglue" \
     -DSDL3_DIR="$REX_SDK_PREFIX/lib/cmake/SDL3"
   cmake --build build-g350
   ```

   `ROCKNIX_TOOLCHAIN` указывает на CMake-файл кросс-сборки с AArch64-компилятором и sysroot ROCKNIX. `REX_SDK_PREFIX` указывает на установленный в этот префикс AArch64 SDK. Если используется Clang, укажите в toolchain целевой triple `aarch64-linux-gnu` и GNU-совместимый линкер для ELF.
3. Подготовьте `data/` из своих двух дисков Xbox 360 и TU27 через установщик upstream. Сделайте копию каталога с выводом ReXGlue codegen, поскольку скрипт сборки заменяет в нём несколько заголовков. Используйте интерфейс именно из `build-g350/game_interface`.

   ```sh
   python3 tools/game_dll/build_game_dll.py \
     "$LLVM_BIN" "$GENERATED_COPY" build-g350/game_interface "$RUNTIME" \
     --linux-aarch64 --simde "$REX_SDK_SRC/thirdparty/simde" -j 4
   ```

4. Положите в `$RUNTIME` собранный `gtav_fast` и целевые `librexruntime.so`, `librexgpu-xenos.so` и остальные зависимости сборки. Убедитесь с помощью `readelf -h`, что `gtav_fast` и `gtav_game.so` имеют архитектуру AArch64. Положите локально сгенерированные SPIR-V в `data/spirv`. В `data/user` должны быть установленные данные Disc 1.

## Проверка на G350

Выполните из графической сессии ROCKNIX или экспортируйте её `XDG_RUNTIME_DIR` и `WAYLAND_DISPLAY` в SSH.

```sh
sh g350.sh probe > g350-vulkan.txt 2>&1
sh g350.sh run /storage/roms/ports/gtav-g350/runtime /storage/roms/ports/gtav-g350/data
```

При нескольких ICD можно указать `GTAV_VULKAN_ICD=/путь/к/файлу.json` для обеих команд. Проверьте по отчёту, что выбран аппаратный Mali и есть Wayland WSI. При необходимости задайте `GTAV_VULKAN_DEVICE` по индексу из отчёта. Лог запуска будет в `data/logs/gtav.log`.

В прошлых замерах на G350 с ROCKNIX работал аппаратный Vulkan через ARM Mali g29p1 и Sway. Драйвер сообщал `textureCompressionBC=false`. Свич сборки задействует существующий декодер BC1–BC5 проекта, включая компактные R8/RG8 для BC4/BC5. BC1–BC3 распаковываются в RGBA8 и дают нагрузку на общий 1 ГБ RAM. Начальный профиль ставит масштаб 0,5 и бюджеты текстур и буферов 96 и 32 МиБ. Эти бюджеты применяются к соответствующим кэшам. Фактическое потребление процесса и GPU нужно замерить после первого кадра. Цель первой проверки — изображение на экране и замеры памяти.

## Статус проверки

Патч применился к указанному коммиту. Clang и LLD собрали линковочные заглушки AArch64 и x86-64, а сборщик `gtav_game.so` собрал AArch64 ELF на синтетических входах. Полный нативный runtime, библиотека из игровых данных и запуск на G350 в этой сессии ещё не проверены.
