// ============================================================================
// HFT CORE - C API реализация
// ============================================================================
#include "hft_core.h"
#include <cstring>
#include <new>

// ============================================================================
// Совместимость с компиляторами (GCC/Clang vs MSVC)
// ============================================================================
#ifdef _MSC_VER
    #include <intrin.h>
    #pragma intrinsic(_BitScanForward64)
    #pragma intrinsic(_BitScanReverse64)

    static inline uint32_t __builtin_ctzll(uint64_t x) {
        unsigned long index;
        _BitScanForward64(&index, x);
        return index;
    }

    static inline uint32_t __builtin_clzll(uint64_t x) {
        unsigned long index;
        _BitScanReverse64(&index, x);
        return 63 - index;
    }
    
    // Заглушка для prefetch (MSVC не имеет прямого аналога)
    #define __builtin_prefetch(addr, rw, locality) (void)(addr)
#endif

// ============================================================================
// Внутренние структуры (совместимы с main.cpp)
// ============================================================================
enum class OrderTypeInternal : uint8_t { Limit = 0, Market = 1 };
enum class OrderSideInternal : uint8_t { Buy = 0, Sell = 1 };

struct Order {
    uint32_t id;
    uint32_t qty;
    uint32_t price;
    uint32_t client_id;
    int32_t prev_id;
    int32_t next_id;
    OrderSideInternal side;
    uint8_t _pad[3];
};

struct PriceLevel {
    int32_t head = -1;
    int32_t tail = -1;
    uint32_t total_qty = 0;
    uint32_t order_count = 0;
};

// ============================================================================
// MATCHING ENGINE (копия из main.cpp для C API)
// ============================================================================
class MatchingEngine {
    Order* order_pool_;
    PriceLevel* bids_;
    PriceLevel* asks_;
    uint64_t* bid_bitmask_;
    uint64_t* ask_bitmask_;
    uint32_t* free_ids_;
    uint32_t free_count_;
    uint32_t best_bid_;
    uint32_t best_ask_;
    uint64_t matches_;
    uint64_t volume_;
    HftEventCallback callback_;
    void* callback_user_data_;

    inline void set_bid_bit(uint32_t p) { bid_bitmask_[p/64] |= (1ULL << (p%64)); }
    inline void clear_bid_bit(uint32_t p) { bid_bitmask_[p/64] &= ~(1ULL << (p%64)); }
    inline void set_ask_bit(uint32_t p) { ask_bitmask_[p/64] |= (1ULL << (p%64)); }
    inline void clear_ask_bit(uint32_t p) { ask_bitmask_[p/64] &= ~(1ULL << (p%64)); }

    inline void update_best_ask() {
        for (uint32_t i = best_ask_ / 64; i < HFT_MAX_PRICES / 64 + 1; ++i) {
            uint64_t m = ask_bitmask_[i];
            if (i == best_ask_ / 64) {
                uint32_t offset = best_ask_ % 64;
                if (offset > 0) m &= ~((1ULL << offset) - 1);
            }
            if (m != 0) {
                best_ask_ = i * 64 + __builtin_ctzll(m);
                return;
            }
        }
        best_ask_ = HFT_MAX_PRICES;
    }

    inline void update_best_bid() {
        for (int32_t i = best_bid_ / 64; i >= 0; --i) {
            uint64_t m = bid_bitmask_[i];
            if (i == (int32_t)(best_bid_ / 64)) {
                uint32_t offset = 63 - (best_bid_ % 64);
                if (offset > 0) m &= (0xFFFFFFFFFFFFFFFF >> offset);
            }
            if (m != 0) {
                best_bid_ = i * 64 + (63 - __builtin_clzll(m));
                return;
            }
        }
        best_bid_ = 0;
    }

    inline uint32_t alloc_id() {
        return free_ids_[--free_count_];
    }

    inline void free_id(uint32_t id) {
        free_ids_[free_count_++] = id;
    }

    inline void remove(uint32_t id, uint32_t price, bool buy) {
        Order& o = order_pool_[id];
        PriceLevel& lv = buy ? bids_[price] : asks_[price];

        if (o.prev_id != -1) {
            order_pool_[o.prev_id].next_id = o.next_id;
        } else {
            lv.head = o.next_id;
        }

        if (o.next_id != -1) {
            order_pool_[o.next_id].prev_id = o.prev_id;
        } else {
            lv.tail = o.prev_id;
        }

        lv.total_qty -= o.qty;
        lv.order_count--;

        if (lv.head == -1) {
            if (buy) {
                clear_bid_bit(price);
                if (price == best_bid_) update_best_bid();
            } else {
                clear_ask_bit(price);
                if (price == best_ask_) update_best_ask();
            }
        }
    }

    inline void emit_match(uint32_t qty, uint32_t price, uint32_t maker_cid, uint32_t taker_cid) {
        if (callback_) {
            HftEvent event;
            event.event_type = HFT_EVENT_ORDER_MATCH;
            event.order_id = 0;
            event.client_id = taker_cid;
            event.qty = qty;
            event.price = price;
            event.match_maker_cid = maker_cid;
            event.match_taker_cid = taker_cid;
            callback_(&event, callback_user_data_);
        }
    }

public:
    MatchingEngine() 
        : callback_(nullptr)
        , callback_user_data_(nullptr) 
    {
        order_pool_ = new Order[HFT_MAX_ORDERS];
        bids_ = new PriceLevel[HFT_MAX_PRICES];
        asks_ = new PriceLevel[HFT_MAX_PRICES];
        bid_bitmask_ = new uint64_t[(HFT_MAX_PRICES / 64) + 1]();
        ask_bitmask_ = new uint64_t[(HFT_MAX_PRICES / 64) + 1]();
        free_ids_ = new uint32_t[HFT_MAX_ORDERS];

        for (uint32_t i = 0; i < HFT_MAX_ORDERS; ++i) {
            free_ids_[i] = HFT_MAX_ORDERS - 1 - i;
        }
        free_count_ = HFT_MAX_ORDERS;
        best_bid_ = 0;
        best_ask_ = HFT_MAX_PRICES;
        matches_ = 0;
        volume_ = 0;
    }

    ~MatchingEngine() {
        delete[] order_pool_;
        delete[] bids_;
        delete[] asks_;
        delete[] bid_bitmask_;
        delete[] ask_bitmask_;
        delete[] free_ids_;
    }

    struct MatchInfo {
        uint32_t qty;
        uint32_t price;
        uint32_t maker_cid;
        uint32_t taker_cid;
        bool has;
    };

    struct Result {
        uint32_t remaining;
        bool added;
        uint32_t book_id;
        MatchInfo match;
    };

    inline Result process(const HftOrderRequest& req) {
        Result r = {};
        r.remaining = req.qty;
        r.match.has = false;

        bool buy = (req.side == HFT_SIDE_BUY);
        uint32_t qty = req.qty;
        uint32_t price = req.price;

        if (buy) {
            while (qty > 0 && best_ask_ <= price) {
                PriceLevel& lv = asks_[best_ask_];

                if (best_ask_ + 1 < HFT_MAX_PRICES) {
                    __builtin_prefetch(&asks_[best_ask_ + 1], 0, 3);
                }

                if (lv.head == -1) {
                    update_best_ask();
                    continue;
                }

                int32_t mid = lv.head;
                Order& mo = order_pool_[mid];
                uint32_t mq = (mo.qty <= qty) ? mo.qty : qty;

                if (!r.match.has) {
                    r.match = {mq, best_ask_, mo.client_id, req.client_id, true};
                    emit_match(mq, best_ask_, mo.client_id, req.client_id);
                }

                matches_++;
                volume_ += mq;

                qty -= mq;
                r.remaining = qty;

                if (mo.qty <= qty) {
                    remove(mid, best_ask_, false);
                    free_id(mid);
                } else {
                    mo.qty -= qty;
                    qty = 0;
                }
            }
        } else {
            while (qty > 0 && best_bid_ >= price && best_bid_ != 0) {
                PriceLevel& lv = bids_[best_bid_];

                if (best_bid_ > 0) {
                    __builtin_prefetch(&bids_[best_bid_ - 1], 0, 3);
                }

                if (lv.head == -1) {
                    update_best_bid();
                    continue;
                }

                int32_t mid = lv.head;
                Order& mo = order_pool_[mid];
                uint32_t mq = (mo.qty <= qty) ? mo.qty : qty;

                if (!r.match.has) {
                    r.match = {mq, best_bid_, mo.client_id, req.client_id, true};
                    emit_match(mq, best_bid_, mo.client_id, req.client_id);
                }

                matches_++;
                volume_ += mq;

                qty -= mq;
                r.remaining = qty;

                if (mo.qty <= qty) {
                    remove(mid, best_bid_, true);
                    free_id(mid);
                } else {
                    mo.qty -= qty;
                    qty = 0;
                }
            }
        }

        if (qty > 0 && req.type == HFT_ORDER_LIMIT) {
            uint32_t id = alloc_id();
            Order& o = order_pool_[id];
            o.id = id;
            o.qty = qty;
            o.price = price;
            o.client_id = req.client_id;
            o.prev_id = -1;
            o.next_id = -1;
            o.side = static_cast<OrderSideInternal>(req.side);

            PriceLevel& lv = buy ? bids_[price] : asks_[price];

            if (lv.tail == -1) {
                lv.head = lv.tail = id;
                lv.total_qty = qty;
                lv.order_count = 1;

                if (buy) {
                    set_bid_bit(price);
                    if (price > best_bid_) best_bid_ = price;
                } else {
                    set_ask_bit(price);
                    if (price < best_ask_) best_ask_ = price;
                }
            } else {
                o.prev_id = lv.tail;
                order_pool_[lv.tail].next_id = id;
                lv.tail = id;
                lv.total_qty += qty;
                lv.order_count++;
            }

            r.added = true;
            r.book_id = id;
        }

        return r;
    }

    void setCallback(HftEventCallback cb, void* user_data) {
        callback_ = cb;
        callback_user_data_ = user_data;
    }

    uint64_t getMatches() const { return matches_; }
    uint64_t getVolume() const { return volume_; }
    uint32_t getBestBid() const { return best_bid_; }
    uint32_t getBestAsk() const { return best_ask_; }
};

// ============================================================================
// C API ФУНКЦИИ
// ============================================================================

void* hft_engine_create(void) {
    try {
        return new MatchingEngine();
    } catch (...) {
        return nullptr;
    }
}

void hft_engine_destroy(void* engine) {
    if (engine) {
        delete static_cast<MatchingEngine*>(engine);
    }
}

HftOrderResult hft_engine_process_order(void* engine, const HftOrderRequest* req) {
    if (!engine || !req) {
        return HftOrderResult{};
    }

    MatchingEngine* eng = static_cast<MatchingEngine*>(engine);
    MatchingEngine::Result res = eng->process(*req);

    HftOrderResult c_res;
    c_res.remaining_qty = res.remaining;
    c_res.added_to_book = res.added;
    c_res.book_order_id = res.book_id;
    c_res.match.qty = res.match.qty;
    c_res.match.price = res.match.price;
    c_res.match.maker_client_id = res.match.maker_cid;
    c_res.match.taker_client_id = res.match.taker_cid;
    c_res.match.has_match = res.match.has;

    return c_res;
}

void hft_engine_get_book_state(void* engine, HftBookState* out_state) {
    if (!engine || !out_state) {
        return;
    }

    MatchingEngine* eng = static_cast<MatchingEngine*>(engine);
    out_state->best_bid = eng->getBestBid();
    out_state->best_ask = eng->getBestAsk();
    out_state->total_matches = eng->getMatches();
    out_state->total_volume = eng->getVolume();
}

void hft_engine_set_event_callback(void* engine, HftEventCallback callback, void* user_data) {
    if (!engine) {
        return;
    }

    MatchingEngine* eng = static_cast<MatchingEngine*>(engine);
    eng->setCallback(callback, user_data);
}

uint64_t hft_engine_get_matches(void* engine) {
    if (!engine) {
        return 0;
    }
    return static_cast<MatchingEngine*>(engine)->getMatches();
}

uint64_t hft_engine_get_volume(void* engine) {
    if (!engine) {
        return 0;
    }
    return static_cast<MatchingEngine*>(engine)->getVolume();
}
