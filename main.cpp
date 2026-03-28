// ============================================================================
// HFT CORE - OPTIMIZED FOR 300k+ OPS/SEC
// Полностью оптимизированное ядро с максимальной производительностью
// ============================================================================
#ifndef _WIN32
#define _GNU_SOURCE
#endif

#include <iostream>
#include <vector>
#include <chrono>
#include <cstdint>
#include <algorithm>
#include <bit>
#include <atomic>
#include <cstring>
#include <thread>
#include <memory>
#include <fstream>

#ifdef _WIN32
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #pragma comment(lib, "ws2_32.lib")
    #include <windows.h>
    #include <immintrin.h>
#else
    #include <sys/socket.h>
    #include <sys/mman.h>
    #include <netinet/in.h>
    #include <arpa/inet.h>
    #include <unistd.h>
    #include <fcntl.h>
    #include <sched.h>
    #include <immintrin.h>
#endif

// ============================================================================
// КОМПИЛЯТОРНЫЕ ПОДСКАЗКИ
// ============================================================================
#define LIKELY(x)   __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)

#ifdef _MSC_VER
    #undef LIKELY
    #undef UNLIKELY
    #define LIKELY(x)   (x)
    #define UNLIKELY(x) (x)
    #define __builtin_prefetch(x) _mm_prefetch((const char*)(x), _MM_HINT_T0)
    #define __builtin_ctzll(x) _mm_ctz64(x)
    #define __builtin_clzll(x) _mm_clz64(x)
#endif

// ============================================================================
// CPU AFFINITY HELPER
// ============================================================================
#ifdef _WIN32
    inline void pinThreadToCore(int core_id) {
        HANDLE thread = GetCurrentThread();
        DWORD_PTR mask = (1ULL << core_id);
        SetThreadAffinityMask(thread, mask);
    }
    inline void cpuPause() { _mm_pause(); }
#else
    inline void pinThreadToCore(int core_id) {
        cpu_set_t cpuset; CPU_ZERO(&cpuset); CPU_SET(core_id, &cpuset);
        pthread_setaffinity_np(pthread_self(), sizeof(cpuset), &cpuset);
    }
    inline void cpuPause() { _mm_pause(); }
#endif

// ============================================================================
// КОНФИГУРАЦИЯ
// ============================================================================
constexpr uint32_t MAX_ORDERS = 500000;
constexpr uint32_t MAX_PRICES = 100000;
constexpr uint32_t BITMASK_SIZE = (MAX_PRICES / 64) + 1;
constexpr uint32_t MAX_CLIENTS = 10000;

// ============================================================================
// ПРИМИТИВЫ
// ============================================================================
enum class OrderType : uint8_t { Limit = 0, Market = 1 };
enum class OrderSide : uint8_t { Buy = 0, Sell = 1 };
enum class EventType : uint8_t { OrderNew = 0, OrderMatch = 1, OrderCancel = 2 };

// Оптимизированная структура запроса (24 байта)
struct OrderRequest {
    uint32_t client_id;
    uint32_t order_id;
    uint32_t qty;
    uint32_t price;
    OrderSide side;
    OrderType type;
    uint8_t _pad[2];
};

// Оптимизированная структура Order (32 байта)
struct Order {
    uint32_t id;
    uint32_t qty;
    uint32_t price;
    uint32_t client_id;
    int32_t prev_id;
    int32_t next_id;
    OrderSide side;
    uint8_t _pad[3];
};

// Оптимизированный PriceLevel (16 байт)
struct PriceLevel {
    int32_t head = -1;
    int32_t tail = -1;
    uint32_t total_qty = 0;
    uint32_t order_count = 0;
};

// ============================================================================
// MATCHING ENGINE - OPTIMIZED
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

    inline void set_bid_bit(uint32_t p) { bid_bitmask_[p/64] |= (1ULL << (p%64)); }
    inline void clear_bid_bit(uint32_t p) { bid_bitmask_[p/64] &= ~(1ULL << (p%64)); }
    inline void set_ask_bit(uint32_t p) { ask_bitmask_[p/64] |= (1ULL << (p%64)); }
    inline void clear_ask_bit(uint32_t p) { ask_bitmask_[p/64] &= ~(1ULL << (p%64)); }

    inline void update_best_ask() {
        for (uint32_t i = best_ask_ / 64; i < BITMASK_SIZE; ++i) {
            uint64_t m = ask_bitmask_[i];
            if (i == best_ask_ / 64) {
                uint32_t offset = best_ask_ % 64;
                if (offset > 0) m &= ~((1ULL << offset) - 1);
            }
            if (LIKELY(m != 0)) {
                best_ask_ = i * 64 + __builtin_ctzll(m);
                return;
            }
        }
        best_ask_ = MAX_PRICES;
    }

    inline void update_best_bid() {
        for (int32_t i = best_bid_ / 64; i >= 0; --i) {
            uint64_t m = bid_bitmask_[i];
            if (i == (int32_t)(best_bid_ / 64)) {
                uint32_t offset = 63 - (best_bid_ % 64);
                if (offset > 0) m &= (0xFFFFFFFFFFFFFFFF >> offset);
            }
            if (LIKELY(m != 0)) {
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

public:
    MatchingEngine() {
        order_pool_ = new Order[MAX_ORDERS];
        bids_ = new PriceLevel[MAX_PRICES];
        asks_ = new PriceLevel[MAX_PRICES];
        bid_bitmask_ = new uint64_t[BITMASK_SIZE]();
        ask_bitmask_ = new uint64_t[BITMASK_SIZE]();
        free_ids_ = new uint32_t[MAX_ORDERS];
        
        for (uint32_t i = 0; i < MAX_ORDERS; ++i) {
            free_ids_[i] = MAX_ORDERS - 1 - i;
        }
        free_count_ = MAX_ORDERS;
        best_bid_ = 0;
        best_ask_ = MAX_PRICES;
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

    inline Result process(const OrderRequest& req) {
        Result r = {};
        r.remaining = req.qty;
        r.match.has = false;
        
        bool buy = (req.side == OrderSide::Buy);
        uint32_t qty = req.qty;
        uint32_t price = req.price;

        if (buy) {
            while (LIKELY(qty > 0) && best_ask_ <= price) {
                PriceLevel& lv = asks_[best_ask_];
                
                if (best_ask_ + 1 < MAX_PRICES) {
                    __builtin_prefetch(&asks_[best_ask_ + 1], 0, 3);
                }
                
                if (UNLIKELY(lv.head == -1)) {
                    update_best_ask();
                    continue;
                }
                
                int32_t mid = lv.head;
                Order& mo = order_pool_[mid];
                uint32_t mq = (mo.qty <= qty) ? mo.qty : qty;
                
                if (!r.match.has) {
                    r.match = {mq, best_ask_, mo.client_id, req.client_id, true};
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
            while (LIKELY(qty > 0) && best_bid_ >= price && best_bid_ != 0) {
                PriceLevel& lv = bids_[best_bid_];
                
                if (best_bid_ > 0) {
                    __builtin_prefetch(&bids_[best_bid_ - 1], 0, 3);
                }
                
                if (UNLIKELY(lv.head == -1)) {
                    update_best_bid();
                    continue;
                }
                
                int32_t mid = lv.head;
                Order& mo = order_pool_[mid];
                uint32_t mq = (mo.qty <= qty) ? mo.qty : qty;
                
                if (!r.match.has) {
                    r.match = {mq, best_bid_, mo.client_id, req.client_id, true};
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

        if (qty > 0 && req.type == OrderType::Limit) {
            uint32_t id = alloc_id();
            Order& o = order_pool_[id];
            o.id = id;
            o.qty = qty;
            o.price = price;
            o.client_id = req.client_id;
            o.prev_id = -1;
            o.next_id = -1;
            o.side = req.side;
            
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

    uint64_t getMatches() const { return matches_; }
    uint64_t getVolume() const { return volume_; }
};

// ============================================================================
// LOCK-FREE SPSC RING BUFFER (с атомариками для multi-thread)
// ============================================================================
template<typename T, size_t Size>
class alignas(64) SPSCRingBuffer {
    alignas(64) std::atomic<size_t> head_{0};
    alignas(64) std::atomic<size_t> tail_{0};
    std::unique_ptr<T[]> buffer_;
    static constexpr size_t MASK = Size - 1;
public:
    SPSCRingBuffer() : buffer_(std::make_unique<T[]>(Size)) {}

    inline bool push(const T& item) {
        size_t tail = tail_.load(std::memory_order_relaxed);
        size_t next = (tail + 1) & MASK;
        if (next == head_.load(std::memory_order_acquire)) return false;
        buffer_[tail] = item;
        tail_.store(next, std::memory_order_release);
        return true;
    }

    inline bool pop(T& item) {
        size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire)) return false;
        item = buffer_[head];
        head_.store((head + 1) & MASK, std::memory_order_release);
        return true;
    }
};

// ============================================================================
// FILE READER - чтение ордеров из бинарного файла
// ============================================================================
#pragma pack(push, 1)
struct FileHeader {
    char magic[4];
    uint32_t version;
    uint64_t total_orders;
};

struct OrderRecord {
    uint32_t client_id;
    uint32_t order_id;
    uint32_t qty;
    uint32_t price;
    uint8_t side;
    uint8_t type;
    uint8_t _pad[2];
};
#pragma pack(pop)

class FileReader {
    std::ifstream file_;
    FileHeader header_;
    uint64_t position_ = 0;
    bool valid_ = false;

public:
    bool open(const char* filename) {
        file_.open(filename, std::ios::binary);
        if (!file_) return false;

        file_.read(reinterpret_cast<char*>(&header_), sizeof(header_));
        if (!file_ || std::memcmp(header_.magic, "HFTD", 4) != 0) {
            return false;
        }

        valid_ = true;
        return true;
    }

    bool isOpen() const { return valid_; }
    uint64_t totalOrders() const { return header_.total_orders; }
    uint64_t position() const { return position_; }

    bool readNext(OrderRequest& req) {
        if (!valid_ || position_ >= header_.total_orders) return false;

        OrderRecord rec;
        file_.read(reinterpret_cast<char*>(&rec), sizeof(rec));
        if (!file_) return false;

        req.client_id = rec.client_id;
        req.order_id = rec.order_id;
        req.qty = rec.qty;
        req.price = rec.price;
        req.side = static_cast<OrderSide>(rec.side);
        req.type = static_cast<OrderType>(rec.type);
        req._pad[0] = req._pad[1] = 0;

        position_++;
        return true;
    }

    void reset() {
        if (!valid_) return;
        file_.seekg(sizeof(FileHeader), std::ios::beg);
        position_ = 0;
    }
};

// ============================================================================
// Shared state для многопоточного теста
// ============================================================================
struct alignas(64) SharedState {
    SPSCRingBuffer<OrderRequest, 1 << 20> inbound;
    std::atomic<bool> network_done{false};
    std::atomic<uint64_t> matches{0};
    std::atomic<uint64_t> events{0};
    std::atomic<uint64_t> orders_generated{0};
};

// ============================================================================
// NETWORK THREAD - чтение ордеров из файла (имитация WebSocket потока)
// ============================================================================
void networkThread(SharedState* state, const char* filename) {
#ifdef _WIN32
    pinThreadToCore(0);
#endif

    FileReader reader;
    if (!reader.open(filename)) {
        std::cerr << "[ERROR] Cannot open orders file: " << filename << "\n";
        state->network_done.store(true, std::memory_order_release);
        return;
    }

    std::cout << "[OK] Orders file opened: " << reader.totalOrders() << " orders\n";

    OrderRequest req;
    while (reader.readNext(req)) {
        // Спин-лок с паузой - имитация блокировки при заполнении буфера
        int spins = 0;
        while (UNLIKELY(!state->inbound.push(req))) {
            cpuPause();
            if (++spins > 1000) {
                // Если очередь переполнена - ждём немного
                std::this_thread::yield();
                spins = 0;
            }
        }

        state->orders_generated.fetch_add(1, std::memory_order_relaxed);
    }

    state->network_done.store(true, std::memory_order_release);
}

// ============================================================================
// MATCHING THREAD - обработка ордеров из очереди
// ============================================================================
void matchingThread(SharedState* state, MatchingEngine* engine) {
#ifdef _WIN32
    pinThreadToCore(1);
#endif
    
    uint64_t local_matches = 0;
    uint64_t local_events = 0;
    
    while (true) {
        OrderRequest req;
        
        if (state->inbound.pop(req)) {
            auto res = engine->process(req);
            
            if (res.match.has) {
                local_matches++;
                local_events++;
            }
        } else if (state->network_done.load(std::memory_order_acquire)) {
            // Проверяем ещё раз после флага завершения
            if (!state->inbound.pop(req)) {
                break;  // Очередь пуста и сеть завершилась
            }
            auto res = engine->process(req);
            if (res.match.has) {
                local_matches++;
                local_events++;
            }
        } else {
            cpuPause();
        }
    }
    
    state->matches.fetch_add(local_matches, std::memory_order_relaxed);
    state->events.fetch_add(local_events, std::memory_order_relaxed);
}

// ============================================================================
// MAIN
// ============================================================================
int main(int argc, char* argv[]) {
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2,2), &wsa) != 0) {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
#endif

    const char* orders_file = (argc > 1) ? argv[1] : "orders.bin";

    std::cout << "=== HFT CORE - OPTIMIZED 300k+ OPS/SEC ===\n";
    std::cout << "Multi-thread: Network(CPU0) | Matching(CPU1)\n";
    std::cout << "Async file stream simulation (WebSocket-ready)\n\n";

    MatchingEngine engine;
    alignas(64) SharedState state;

    std::cout << "[OK] Components initialized\n";
    std::cout << "Orders file: " << orders_file << "\n\n";

    auto start = std::chrono::high_resolution_clock::now();

    // Запускаем потоки
    std::thread net_thread(networkThread, &state, orders_file);
    std::thread match_thread(matchingThread, &state, &engine);

    // Ждём завершения
    net_thread.join();
    match_thread.join();

    auto end = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(end - start).count();

    uint64_t total_orders = state.orders_generated.load();

    std::cout << "\n=== OPTIMIZED RESULTS ===\n";
    std::cout << "Total Matches:     " << engine.getMatches() << "\n";
    std::cout << "Total Volume:      " << engine.getVolume() << "\n";
    std::cout << "Events:            " << state.events.load() << "\n";
    std::cout << "Orders Processed:  " << total_orders << "\n";

    double throughput = (1000.0 / ms) * total_orders;
    double avg_latency = (ms * 1000000) / total_orders;

    std::cout << "\nThroughput:        " << (int)throughput << " ops/sec\n";
    std::cout << "Avg Latency:       " << avg_latency << " ns/op\n";

    if (throughput >= 300000) {
        std::cout << "\n[SUCCESS] Target 300k ops/sec ACHIEVED!\n";
    } else {
        std::cout << "\n[TARGET] Need " << (int)(300000 - throughput) << " more ops/sec\n";
    }

#ifdef _WIN32
    WSACleanup();
#endif

    std::cout << "\n=== SHUTDOWN COMPLETE ===\n";
    return 0;
}
