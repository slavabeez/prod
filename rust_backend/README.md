# HFT Rust Backend

Rust-бэкенд для интеграции с C++ HFT ядром через C API.

## Требования

- **Rust** (последняя стабильная версия)
- **C++ компилятор** (gcc/g++ или MSVC)

## Установка Rust

### Windows

1. Скачайте rustup-init с https://rustup.rs/
2. Запустите installer
3. После установки перезапустите терминал

Или через winget:
```powershell
winget install Rustlang.Rustup
```

### Проверка установки
```bash
rustc --version
cargo --version
```

## Сборка проекта

```bash
cd rust_backend
cargo build --release
```

## Запуск

```bash
cargo run --release
```

Или используйте `run.bat` в корневой папке проекта.

Сервер запустится на `http://127.0.0.1:3030`

## Веб-интерфейс

Откройте `http://127.0.0.1:3030` в браузере для доступа к панели управления:
- 📊 Статистика в реальном времени (сделки, объём, best bid/ask)
- 🔴 Кнопка остановки сервера
- 📡 Список API endpoints

## API Endpoints

### GET /
Веб-интерфейс (панель управления)

### GET /health
Проверка работоспособности:
```bash
curl http://127.0.0.1:3030/health
```

### GET /book
Получить состояние стакана:
```bash
curl http://127.0.0.1:3030/book
```

### POST /order
Отправить ордер:
```bash
curl -X POST http://127.0.0.1:3030/order \
  -H "Content-Type: application/json" \
  -d '{
    "client_id": 1,
    "order_id": 100,
    "qty": 10,
    "price": 50000,
    "side": "buy",
    "order_type": "limit"
  }'
```

### GET /ws
WebSocket для получения событий в реальном времени:
```bash
wscat -c ws://127.0.0.1:3030/ws
```

### POST /shutdown
Остановить сервер:
```bash
curl -X POST http://127.0.0.1:3030/shutdown
```

## Архитектура

```
┌─────────────┐     ┌──────────────┐     ┌─────────────┐
│   Биржа     │────▶│ Rust Backend │────▶│  C++ Ядро   │
│ (WebSocket) │     │  (Axum API)  │     │ (Matching)  │
└─────────────┘     └──────────────┘     └─────────────┘
                           │
                           ▼
                    ┌──────────────┐
                    │  React Фронт │
                    │  (WebSocket) │
                    └──────────────┘
```

## Структура проекта

```
rust_backend/
├── Cargo.toml      # Зависимости Rust
├── build.rs        # Скрипт сборки (bindgen + компиляция C++)
└── src/
    └── main.rs     # Основной код
```

## Интеграция с C++ ядром

`build.rs` автоматически:
1. Компилирует `hft_core.cpp` в объектный файл
2. Генерирует Rust bindings из `hft_core.h` через bindgen
3. Линкует всё в единый исполняемый файл

## Подключение к бирже

Для подключения к Binance WebSocket (раскомментировать в main.rs):

```rust
// В функции main:
let exchange_state = state.clone();
tokio::spawn(async move {
    connect_to_exchange("wss://stream.binance.com:9443/ws", exchange_state).await;
});
```

## Производительность

- C++ ядро обрабатывает ~10M+ ордеров/сек
- Rust добавляет минимальные накладные расходы (<1 мкс)
- WebSocket события доставляются асинхронно через каналы
