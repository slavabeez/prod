@echo off
chcp 65001 >nul
echo.
echo ============================================
echo   HFT Backend - Запуск
echo ============================================
echo.

REM Добавляем Rust в PATH
set "PATH=%USERPROFILE%\.cargo\bin;%PATH%"

REM Проверяем наличие Rust
where cargo >nul 2>&1
if %errorlevel% neq 0 (
    echo [ERROR] Rust не найден! Установите с https://rustup.rs/
    pause
    exit /b 1
)

REM Переходим в папку с бэкендом
cd /d "%~dp0rust_backend"

echo [INFO] Запуск HFT бэкенда...
echo [INFO] Сервер будет доступен на http://127.0.0.1:3030
echo.
echo Доступные endpoints:
echo   GET  /health - проверка работоспособности
echo   GET  /book   - состояние стакана
echo   POST /order  - отправить ордер
echo   GET  /ws     - WebSocket для событий
echo.
echo ============================================
echo.

REM Запускаем сервер
cargo run --release
