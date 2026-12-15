@echo off
setlocal EnableExtensions
chcp 65001 >nul

set "NO_PAUSE=0"
if /i "%~1"=="--no-pause" set "NO_PAUSE=1"

REM 基于脚本所在目录 (ESP32S3_Eye_protection_instrument\tools\windows\) 计算相对路径
for %%I in ("%~dp0..\..") do set "ESP_ROOT=%%~fI"
for %%I in ("%~dp0..\..\build") do set "SRC_DIR=%%~fI"
for %%I in ("%~dp0..\..\..\output\YT06_Flash_Win64_ESP32_CA51") do set "PKG_DIR=%%~fI"
set "DST_DIR=%PKG_DIR%\firmware"

echo ==================================================
echo   同步 ESP32-S3 烧录固件到 YT06 烧录包
echo ==================================================
echo 源目录 : %SRC_DIR%
echo 目标目录: %DST_DIR%
echo.

if not exist "%SRC_DIR%\" (
    echo [错误] 找不到 ESP32 编译目录: %SRC_DIR%
    echo 请先在 ESP32 工程根目录执行 idf.py build。
    set "EXIT_CODE=1"
    goto :finish
)

if not exist "%DST_DIR%\" (
    echo [错误] 找不到烧录包固件目录: %DST_DIR%
    set "EXIT_CODE=1"
    goto :finish
)

REM 先完整检查源文件，避免部分覆盖
set "MISSING=0"
for %%F in (
    "template-app.bin"
    "bootloader\bootloader.bin"
    "partition_table\partition-table.bin"
    "flash_args"
) do (
    if not exist "%SRC_DIR%\%%~F" (
        echo [缺失] %SRC_DIR%\%%~F
        set "MISSING=1"
    )
)

if "%MISSING%"=="1" (
    echo.
    echo [错误] 编译产物不完整，已中止替换。请先完成 idf.py build。
    set "EXIT_CODE=1"
    goto :finish
)

if not exist "%DST_DIR%\bootloader\" mkdir "%DST_DIR%\bootloader"
if not exist "%DST_DIR%\partition_table\" mkdir "%DST_DIR%\partition_table"

echo 正在复制固件文件...
copy /y "%SRC_DIR%\template-app.bin" "%DST_DIR%\template-app.bin" >nul || goto :copy_fail
echo   [OK] template-app.bin
copy /y "%SRC_DIR%\bootloader\bootloader.bin" "%DST_DIR%\bootloader\bootloader.bin" >nul || goto :copy_fail
echo   [OK] bootloader\bootloader.bin
copy /y "%SRC_DIR%\partition_table\partition-table.bin" "%DST_DIR%\partition_table\partition-table.bin" >nul || goto :copy_fail
echo   [OK] partition_table\partition-table.bin
copy /y "%SRC_DIR%\flash_args" "%DST_DIR%\flash_args" >nul || goto :copy_fail
echo   [OK] flash_args

echo.
if exist "%PKG_DIR%\runtime\python.exe" if exist "%PKG_DIR%\tools\flash.py" (
    echo 正在运行烧录包离线自检...
    "%PKG_DIR%\runtime\python.exe" "%PKG_DIR%\tools\flash.py" --self-test
    if errorlevel 1 (
        echo [错误] 烧录包离线自检失败！
        set "EXIT_CODE=1"
        goto :finish
    )
)

echo.
echo [完成] ESP32 固件已成功同步到 YT06 烧录包。
set "EXIT_CODE=0"
goto :finish

:copy_fail
echo [错误] 文件复制失败，请检查目标文件是否被占用。
set "EXIT_CODE=1"

:finish
echo.
if "%NO_PAUSE%"=="0" pause
exit /b %EXIT_CODE%
