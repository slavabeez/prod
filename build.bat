@echo off
chcp 65001 >nul
echo.
echo ============================================
echo   HFT Backend - Сборка (Release)
echo ============================================
echo.

REM Проверяем наличие Rust
where cargo >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] Rust не найден! Установите с https://rustup.rs/
    pause
    exit /b 1
)

REM Переходим в папку с бэкендом
cd /d "%~dp0rust_backend"

echo [INFO] Сборка релизной версии...
echo.

cargo build --release

echo.
echo ============================================
echo   Сборка завершена!
echo   Бинарник: rust_backend\target\release\hft-backend.exe
echo ============================================
echo.
pause
