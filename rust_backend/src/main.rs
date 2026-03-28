//! HFT Backend - интеграция Rust с C++ ядром через C API
//!
//! Архитектура:
//! - C++ ядро (matching engine) экспортирует C API
//! - Rust через bindgen генерирует обёртки и вызывает функции ядра
//! - Axum HTTP/WebSocket сервер для фронта
//! - WebSocket клиент для подключения к бирже

mod bindings {
    #![allow(non_upper_case_globals)]
    #![allow(non_camel_case_types)]
    #![allow(non_snake_case)]
    #![allow(dead_code)]
    include!(concat!(env!("OUT_DIR"), "/bindings.rs"));
}

use bindings::*;
use axum::{
    extract::{State, ws::WebSocketUpgrade},
    response::{IntoResponse, Html},
    routing::{get, post},
    Json, Router,
};
use axum::extract::ws::Message as WsMessage;
use axum::http::StatusCode;
use serde::{Deserialize, Serialize};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use tokio::sync::{mpsc, RwLock};
use tokio_tungstenite::connect_async;
use futures_util::{SinkExt, StreamExt};

// ============================================================================
// Типы для API
// ============================================================================

/// Запрос ордера от клиента
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct OrderRequest {
    pub client_id: u32,
    pub order_id: u32,
    pub qty: u32,
    pub price: u32,
    pub side: String,  // "buy" или "sell"
    pub order_type: String,  // "limit" или "market"
}

/// Ответ на запрос ордера
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct OrderResponse {
    pub accepted: bool,
    pub remaining_qty: u32,
    pub added_to_book: bool,
    pub book_order_id: u32,
    pub match_info: Option<MatchInfo>,
}

/// Информация о матче (сделке)
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct MatchInfo {
    pub qty: u32,
    pub price: u32,
    pub maker_client_id: u32,
    pub taker_client_id: u32,
}

/// Состояние стакана
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct BookState {
    pub best_bid: u32,
    pub best_ask: u32,
    pub total_matches: u64,
    pub total_volume: u64,
}

/// Событие для WebSocket клиента
#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(tag = "type")]
pub enum WsEvent {
    #[serde(rename = "match")]
    Match {
        qty: u32,
        price: u32,
        maker_client_id: u32,
        taker_client_id: u32,
    },
    #[serde(rename = "order")]
    Order {
        client_id: u32,
        order_id: u32,
        qty: u32,
        price: u32,
        side: String,
    },
    #[serde(rename = "book_update")]
    BookUpdate {
        best_bid: u32,
        best_ask: u32,
        total_matches: u64,
    },
}

// ============================================================================
// Обёртка над C++ движком
// ============================================================================

/// RAII обёртка над C++ MatchingEngine
pub struct MatchingEngine {
    ptr: *mut std::ffi::c_void,
}

unsafe impl Send for MatchingEngine {}
unsafe impl Sync for MatchingEngine {}

impl MatchingEngine {
    pub fn new() -> Option<Self> {
        let ptr = unsafe { hft_engine_create() };
        if ptr.is_null() {
            return None;
        }
        Some(MatchingEngine { ptr })
    }

    pub fn process_order(&self, req: &HftOrderRequest) -> HftOrderResult {
        unsafe { hft_engine_process_order(self.ptr, req) }
    }

    pub fn get_book_state(&self) -> HftBookState {
        let mut state = HftBookState::default();
        unsafe { hft_engine_get_book_state(self.ptr, &mut state) };
        state
    }

    pub fn set_event_callback(&self, callback: HftEventCallback, user_data: *mut std::ffi::c_void) {
        unsafe { hft_engine_set_event_callback(self.ptr, callback, user_data) };
    }

    pub fn get_matches(&self) -> u64 {
        unsafe { hft_engine_get_matches(self.ptr) }
    }

    pub fn get_volume(&self) -> u64 {
        unsafe { hft_engine_get_volume(self.ptr) }
    }
}

impl Drop for MatchingEngine {
    fn drop(&mut self) {
        unsafe { hft_engine_destroy(self.ptr) };
    }
}

// ============================================================================
// Приложение
// ============================================================================

pub struct AppState {
    pub engine: MatchingEngine,
    pub ws_senders: RwLock<Vec<mpsc::UnboundedSender<WsEvent>>>,
    pub shutdown_flag: Arc<AtomicBool>,
}

/// Callback для событий из C++ ядра
extern "C" fn event_callback(event: *const HftEvent, user_data: *mut std::ffi::c_void) {
    if event.is_null() || user_data.is_null() {
        return;
    }

    let event_ref = unsafe { &*event };
    let state = unsafe { &*(user_data as *const AppState) };

    // Отправляем событие всем WebSocket клиентам
    let event = match event_ref.event_type {
        bindings::HftEventType::HFT_EVENT_ORDER_MATCH => WsEvent::Match {
            qty: event_ref.qty,
            price: event_ref.price,
            maker_client_id: event_ref.match_maker_cid,
            taker_client_id: event_ref.match_taker_cid,
        },
        bindings::HftEventType::HFT_EVENT_ORDER_NEW => WsEvent::Order {
            client_id: event_ref.client_id,
            order_id: event_ref.order_id,
            qty: event_ref.qty,
            price: event_ref.price,
            side: "unknown".to_string(),
        },
        bindings::HftEventType::HFT_EVENT_ORDER_CANCEL => return,
    };

    // Отправляем в каналы (не блокируя)
    let senders = state.ws_senders.try_read();
    if let Ok(senders_guard) = senders {
        for sender in senders_guard.iter() {
            let _ = sender.send(event.clone());
        }
    }
}

// ============================================================================
// HTTP обработчики
// ============================================================================

/// Главная страница с UI
async fn index() -> Html<&'static str> {
    Html(r#"<!DOCTYPE html>
<html lang="ru">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>HFT Backend - Управление</title>
    <style>
        * { margin: 0; padding: 0; box-sizing: border-box; }
        body {
            font-family: 'Segoe UI', Tahoma, Geneva, Verdana, sans-serif;
            background: linear-gradient(135deg, #1a1a2e 0%, #16213e 100%);
            min-height: 100vh;
            display: flex;
            justify-content: center;
            align-items: center;
            color: #fff;
        }
        .container {
            background: rgba(255,255,255,0.1);
            backdrop-filter: blur(10px);
            border-radius: 20px;
            padding: 40px;
            text-align: center;
            box-shadow: 0 8px 32px rgba(0,0,0,0.3);
            border: 1px solid rgba(255,255,255,0.1);
        }
        h1 { margin-bottom: 10px; font-size: 2.5em; }
        .status { 
            color: #4ade80; 
            margin-bottom: 30px;
            font-size: 1.2em;
        }
        .stop-btn {
            background: linear-gradient(135deg, #ef4444, #dc2626);
            color: white;
            border: none;
            padding: 20px 50px;
            font-size: 1.3em;
            border-radius: 15px;
            cursor: pointer;
            transition: all 0.3s ease;
            box-shadow: 0 4px 15px rgba(239,68,68,0.4);
        }
        .stop-btn:hover {
            transform: translateY(-3px);
            box-shadow: 0 6px 25px rgba(239,68,68,0.6);
        }
        .stop-btn:active { transform: translateY(0); }
        .stats {
            margin-top: 30px;
            display: grid;
            grid-template-columns: repeat(2, 1fr);
            gap: 15px;
        }
        .stat-box {
            background: rgba(255,255,255,0.1);
            padding: 15px;
            border-radius: 10px;
        }
        .stat-value { font-size: 1.8em; font-weight: bold; color: #60a5fa; }
        .stat-label { font-size: 0.9em; opacity: 0.7; }
        .endpoints {
            margin-top: 30px;
            text-align: left;
            background: rgba(0,0,0,0.2);
            padding: 20px;
            border-radius: 10px;
            font-family: 'Consolas', monospace;
            font-size: 0.9em;
        }
        .endpoints h3 { margin-bottom: 10px; color: #60a5fa; }
        .endpoint { margin: 5px 0; }
        .method { display: inline-block; padding: 3px 8px; border-radius: 4px; margin-right: 10px; font-weight: bold; }
        .get { background: #3b82f6; }
        .post { background: #22c55e; }
    </style>
</head>
<body>
    <div class="container">
        <h1>🚀 HFT Backend</h1>
        <p class="status">● Сервер работает</p>
        
        <button class="stop-btn" onclick="stopServer()">
            ⏹ Остановить сервер
        </button>
        
        <div class="stats" id="stats">
            <div class="stat-box">
                <div class="stat-value" id="matches">0</div>
                <div class="stat-label">Сделок</div>
            </div>
            <div class="stat-box">
                <div class="stat-value" id="volume">0</div>
                <div class="stat-label">Объём</div>
            </div>
            <div class="stat-box">
                <div class="stat-value" id="bestBid">0</div>
                <div class="stat-label">Best Bid</div>
            </div>
            <div class="stat-box">
                <div class="stat-value" id="bestAsk">0</div>
                <div class="stat-label">Best Ask</div>
            </div>
        </div>
        
        <div class="endpoints">
            <h3>📡 API Endpoints:</h3>
            <div class="endpoint"><span class="method get">GET</span>/health</div>
            <div class="endpoint"><span class="method get">GET</span>/book</div>
            <div class="endpoint"><span class="method post">POST</span>/order</div>
            <div class="endpoint"><span class="method get">GET</span>/ws</div>
        </div>
    </div>
    
    <script>
        async function stopServer() {
            if (confirm('Вы уверены, что хотите остановить сервер?')) {
                try {
                    const response = await fetch('/shutdown', { method: 'POST' });
                    if (response.ok) {
                        document.querySelector('.status').innerHTML = '○ Сервер остановлен';
                        document.querySelector('.status').style.color = '#ef4444';
                        document.querySelector('.stop-btn').disabled = true;
                        document.querySelector('.stop-btn').style.opacity = '0.5';
                        setTimeout(() => window.close(), 2000);
                    }
                } catch (e) {
                    alert('Ошибка: ' + e.message);
                }
            }
        }
        
        async function updateStats() {
            try {
                const response = await fetch('/book');
                const data = await response.json();
                document.getElementById('matches').textContent = data.total_matches;
                document.getElementById('volume').textContent = data.total_volume;
                document.getElementById('bestBid').textContent = data.best_bid;
                document.getElementById('bestAsk').textContent = data.best_ask;
            } catch (e) {}
        }
        updateStats();
        setInterval(updateStats, 2000);
    </script>
</body>
</html>"#)
}

/// Обработчик остановки сервера
async fn shutdown(State(state): State<Arc<AppState>>) -> impl IntoResponse {
    state.shutdown_flag.store(true, Ordering::SeqCst);
    log::warn!("Получена команда остановки сервера");
    (StatusCode::OK, "Сервер будет остановлен")
}

async fn health() -> impl IntoResponse {
    "OK"
}

async fn get_book_state(State(state): State<Arc<AppState>>) -> impl IntoResponse {
    let book = state.engine.get_book_state();
    Json(BookState {
        best_bid: book.best_bid,
        best_ask: book.best_ask,
        total_matches: book.total_matches,
        total_volume: book.total_volume,
    })
}

async fn submit_order(
    State(state): State<Arc<AppState>>,
    Json(req): Json<OrderRequest>,
) -> impl IntoResponse {
    // Конвертируем в C API формат
    let side = if req.side.to_lowercase() == "buy" {
        HftOrderSide::HFT_SIDE_BUY
    } else {
        HftOrderSide::HFT_SIDE_SELL
    };

    let order_type = if req.order_type.to_lowercase() == "limit" {
        HftOrderType::HFT_ORDER_LIMIT
    } else {
        HftOrderType::HFT_ORDER_MARKET
    };

    let c_req = HftOrderRequest {
        client_id: req.client_id,
        order_id: req.order_id,
        qty: req.qty,
        price: req.price,
        side,
        type_: order_type,
        _pad: [0; 2],
    };

    // Обрабатываем ордер в C++ ядре
    let result = state.engine.process_order(&c_req);

    // Формируем ответ
    let match_info = if result.match_.has_match {
        Some(MatchInfo {
            qty: result.match_.qty,
            price: result.match_.price,
            maker_client_id: result.match_.maker_client_id,
            taker_client_id: result.match_.taker_client_id,
        })
    } else {
        None
    };

    let accepted = result.remaining_qty == 0 || result.added_to_book;

    Json(OrderResponse {
        accepted,
        remaining_qty: result.remaining_qty,
        added_to_book: result.added_to_book,
        book_order_id: result.book_order_id,
        match_info,
    })
}

async fn ws_handler(
    ws: WebSocketUpgrade,
    State(state): State<Arc<AppState>>,
) -> impl IntoResponse {
    ws.on_upgrade(move |socket| handle_socket(socket, state))
}

async fn handle_socket(
    socket: axum::extract::ws::WebSocket,
    state: Arc<AppState>,
) {
    let (mut sender, mut receiver) = socket.split();
    let (tx, mut rx) = mpsc::unbounded_channel::<WsEvent>();

    // Регистрируем sender
    {
        let mut senders = state.ws_senders.write().await;
        senders.push(tx);
    }

    // Задача для отправки событий клиенту
    let send_task = tokio::spawn(async move {
        while let Some(event) = rx.recv().await {
            if let Ok(json) = serde_json::to_string(&event) {
                if sender.send(WsMessage::Text(json)).await.is_err() {
                    break;
                }
            }
        }
    });

    // Получаем сообщения от клиента (пока просто игнорируем)
    while let Some(Ok(_msg)) = receiver.next().await {
        // Можно добавить обработку команд от клиента
    }

    send_task.abort();
}

// ============================================================================
// WebSocket клиент для биржи
// ============================================================================

#[allow(dead_code)]
async fn connect_to_exchange(url: &str, state: Arc<AppState>) {
    log::info!("Подключение к бирже: {}", url);

    match connect_async(url).await {
        Ok((ws_stream, _)) => {
            log::info!("Успешное подключение к бирже");
            let (mut write, mut read) = ws_stream.split();

            // Подписка на рыночные данные (пример для Binance)
            let subscribe_msg = serde_json::json!({
                "method": "SUBSCRIBE",
                "params": ["btcusdt@trade"],
                "id": 1
            });

            if let Ok(msg) = serde_json::to_string(&subscribe_msg) {
                let _ = write.send(tungstenite::Message::Text(msg.into())).await;
            }

            // Чтение сообщений от биржи
            while let Some(Ok(msg)) = read.next().await {
                match msg {
                    tungstenite::Message::Text(text) => {
                        // Парсим сообщение от биржи и создаём ордер
                        if let Ok(data) = serde_json::from_str::<serde_json::Value>(&text) {
                            if let Some(price) = data["p"].as_str().and_then(|s| s.parse::<u32>().ok()) {
                                if let Some(qty) = data["q"].as_str().and_then(|s| s.parse::<u32>().ok()) {
                                    let side = if data["m"].as_bool() == Some(true) {
                                        HftOrderSide::HFT_SIDE_SELL
                                    } else {
                                        HftOrderSide::HFT_SIDE_BUY
                                    };

                                    let c_req = HftOrderRequest {
                                        client_id: 1,
                                        order_id: data["t"].as_u64().unwrap_or(0) as u32,
                                        qty,
                                        price,
                                        side,
                                        type_: HftOrderType::HFT_ORDER_MARKET,
                                        _pad: [0; 2],
                                    };

                                    let _ = state.engine.process_order(&c_req);
                                }
                            }
                        }
                    }
                    tungstenite::Message::Close(_) => break,
                    _ => {}
                }
            }
        }
        Err(e) => {
            log::error!("Ошибка подключения к бирже: {}", e);
        }
    }
}

// ============================================================================
// Main
// ============================================================================

#[tokio::main]
async fn main() {
    env_logger::Builder::from_env(env_logger::Env::default().default_filter_or("info")).init();

    log::info!("Запуск HFT Backend...");

    // Создаём движок
    let engine = MatchingEngine::new().expect("Не удалось создать MatchingEngine");

    // Флаг для остановки сервера
    let shutdown_flag = Arc::new(AtomicBool::new(false));

    // Создаём состояние приложения
    let state = Arc::new(AppState {
        engine,
        ws_senders: RwLock::new(Vec::new()),
        shutdown_flag: shutdown_flag.clone(),
    });

    // Устанавливаем callback для событий
    let state_ptr = Arc::as_ptr(&state) as *mut std::ffi::c_void;
    state.engine.set_event_callback(Some(event_callback), state_ptr);

    // Строим роутер
    let app = Router::new()
        .route("/", get(index))
        .route("/health", get(health))
        .route("/book", get(get_book_state))
        .route("/order", post(submit_order))
        .route("/ws", axum::routing::get(ws_handler))
        .route("/shutdown", post(shutdown))
        .with_state(state.clone());

    // Запускаем HTTP сервер
    let addr = "127.0.0.1:3030";
    log::info!("HTTP сервер запущен на {}", addr);
    log::info!("Откройте http://127.0.0.1:3030 в браузере");

    let listener = match tokio::net::TcpListener::bind(addr).await {
        Ok(l) => l,
        Err(e) => {
            log::error!("Не удалось запустить сервер на {}: {}", addr, e);
            log::error!("Возможно порт уже занят. Попробуйте остановить другие процессы.");
            return;
        }
    };

    // Запускаем подключение к бирже (опционально)
    // let exchange_state = state.clone();
    // tokio::spawn(async move {
    //     connect_to_exchange("wss://stream.binance.com:9443/ws", exchange_state).await;
    // });

    // Создаём сервер
    let server = axum::serve(listener, app);
    
    // Запускаем сервер с проверкой флага остановки
    tokio::select! {
        result = server => {
            if let Err(e) = result {
                log::error!("Ошибка сервера: {}", e);
            }
        }
        _ = async {
            loop {
                tokio::time::sleep(tokio::time::Duration::from_millis(100)).await;
                if shutdown_flag.load(Ordering::SeqCst) {
                    break;
                }
            }
        } => {
            log::info!("Остановка сервера...");
        }
    }
}
