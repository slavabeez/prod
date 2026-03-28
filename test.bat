@echo off
chcp 65001 >nul
echo.
echo ============================================
echo   HFT Backend - Тестирование API
echo ============================================
echo.

set BASE_URL=http://127.0.0.1:3030

echo [1] Проверка health...
curl -s %BASE_URL%/health
echo.
echo.

echo [2] Получение состояния стакана...
curl -s %BASE_URL%/book
echo.
echo.

echo [3] Отправка ордера на покупку (limit)...
curl -s -X POST %BASE_URL%/order ^
  -H "Content-Type: application/json" ^
  -d "{\"client_id\":1,\"order_id\":100,\"qty\":10,\"price\":50000,\"side\":\"buy\",\"order_type\":\"limit\"}"
echo.
echo.

echo [4] Отправка ордера на продажу (для матча)...
curl -s -X POST %BASE_URL%/order ^
  -H "Content-Type: application/json" ^
  -d "{\"client_id\":2,\"order_id\":200,\"qty\":5,\"price\":50000,\"side\":\"sell\",\"order_type\":\"limit\"}"
echo.
echo.

echo [5] Обновлённое состояние стакана...
curl -s %BASE_URL%/book
echo.
echo.

echo ============================================
echo   Тестирование завершено
echo ============================================
echo.
pause
