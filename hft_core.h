// ============================================================================
// HFT CORE - C API для интеграции с Rust
// ============================================================================
#ifndef HFT_CORE_H
#define HFT_CORE_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// КОНФИГУРАЦИЯ
// ============================================================================
#define HFT_MAX_ORDERS   5000000
#define HFT_MAX_PRICES   1000000
#define HFT_MAX_CLIENTS  100000

// ============================================================================
// POD СТРУКТУРЫ (упакованы для совместимости с Rust)
// ============================================================================
#pragma pack(push, 1)

typedef enum {
    HFT_ORDER_LIMIT = 0,
    HFT_ORDER_MARKET = 1
} HftOrderType;

typedef enum {
    HFT_SIDE_BUY = 0,
    HFT_SIDE_SELL = 1
} HftOrderSide;

typedef enum {
    HFT_EVENT_ORDER_NEW = 0,
    HFT_EVENT_ORDER_MATCH = 1,
    HFT_EVENT_ORDER_CANCEL = 2
} HftEventType;

// Запрос на ордер (24 байта)
typedef struct {
    uint32_t client_id;
    uint32_t order_id;
    uint32_t qty;
    uint32_t price;
    HftOrderSide side;
    HftOrderType type;
    uint8_t _pad[2];
} HftOrderRequest;

// Информация о матче
typedef struct {
    uint32_t qty;
    uint32_t price;
    uint32_t maker_client_id;
    uint32_t taker_client_id;
    bool has_match;
} HftMatchInfo;

// Результат обработки ордера
typedef struct {
    uint32_t remaining_qty;
    bool added_to_book;
    uint32_t book_order_id;
    HftMatchInfo match;
} HftOrderResult;

// Состояние стакана
typedef struct {
    uint32_t best_bid;
    uint32_t best_ask;
    uint64_t total_matches;
    uint64_t total_volume;
} HftBookState;

// Событие для колбэка
typedef struct {
    HftEventType event_type;
    uint32_t order_id;
    uint32_t client_id;
    uint32_t qty;
    uint32_t price;
    uint32_t match_maker_cid;
    uint32_t match_taker_cid;
} HftEvent;

#pragma pack(pop)

// ============================================================================
// ТИП КОЛБЭКА ДЛЯ СОБЫТИЙ
// ============================================================================
// Вызывается при каждом матче
// user_data - передается из engine_set_event_callback
typedef void (*HftEventCallback)(const HftEvent* event, void* user_data);

// ============================================================================
// ОСНОВНЫЕ ФУНКЦИИ
// ============================================================================

// Создать экземпляр MatchingEngine
// Возвращает: opaque указатель на движок, или NULL при ошибке
void* hft_engine_create(void);

// Уничтожить экземпляр движка
void hft_engine_destroy(void* engine);

// Обработать ордер
// engine: указатель на движок, созданный через hft_engine_create
// req: запрос на ордер
// Возвращает: результат обработки
HftOrderResult hft_engine_process_order(void* engine, const HftOrderRequest* req);

// Получить текущее состояние стакана
void hft_engine_get_book_state(void* engine, HftBookState* out_state);

// Установить колбэк для событий (матчи, исполнения)
// callback: функция обратного вызова, вызывается при каждом матче
// user_data: произвольные данные, передаваемые в колбэк
void hft_engine_set_event_callback(void* engine, HftEventCallback callback, void* user_data);

// ============================================================================
// ВСПОМОГАТЕЛЬНЫЕ ФУНКЦИИ
// ============================================================================

// Получить количество матчей
uint64_t hft_engine_get_matches(void* engine);

// Получить общий объём
uint64_t hft_engine_get_volume(void* engine);

#ifdef __cplusplus
}
#endif

#endif // HFT_CORE_H
