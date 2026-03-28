// ============================================================================
// ГЕНЕРАТОР ТЕСТОВЫХ ДАННЫХ ДЛЯ HFT CORE
// Создаёт бинарный файл с историческими ордерами
// ============================================================================
#include <iostream>
#include <fstream>
#include <random>
#include <cstdint>
#include <chrono>
#include <cstring>

// Формат бинарного файла:
// [Header: 16 байт]
//   - magic: 4 байта ("HFTD")
//   - version: 4 байта (1)
//   - total_orders: 8 байт
// [Orders: N * 24 байта]
//   - client_id: 4 байта
//   - order_id: 4 байта
//   - qty: 4 байта
//   - price: 4 байта
//   - side: 1 байт (0=Buy, 1=Sell)
//   - type: 1 байт (0=Limit, 1=Market)
//   - _pad: 2 байта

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

int main(int argc, char* argv[]) {
    const char* filename = (argc > 1) ? argv[1] : "orders.bin";
    int num_orders = (argc > 2) ? std::atoi(argv[2]) : 300000;
    
    std::cout << "=== HFT ORDER DATA GENERATOR ===\n";
    std::cout << "Output file: " << filename << "\n";
    std::cout << "Orders to generate: " << num_orders << "\n\n";
    
    std::mt19937_64 rng(42); // Фиксированный seed для воспроизводимости
    std::uniform_int_distribution<uint32_t> client_dist(1, 10000);
    std::uniform_int_distribution<uint32_t> qty_dist(1, 1000);
    std::uniform_int_distribution<uint32_t> price_dist(49000, 51000);
    std::uniform_int_distribution<int> side_dist(0, 1);
    std::uniform_int_distribution<int> type_dist(0, 0); // 100% limit orders для теста
    
    std::ofstream out(filename, std::ios::binary);
    if (!out) {
        std::cerr << "Error: Cannot create file " << filename << "\n";
        return 1;
    }
    
    // Записываем заголовок
    FileHeader header;
    std::memcpy(header.magic, "HFTD", 4);
    header.version = 1;
    header.total_orders = static_cast<uint64_t>(num_orders);
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    
    // Генерируем и записываем ордера
    auto start = std::chrono::high_resolution_clock::now();
    
    uint32_t buy_count = 0;
    uint32_t sell_count = 0;
    
    for (int i = 0; i < num_orders; ++i) {
        OrderRecord rec;
        rec.client_id = client_dist(rng);
        rec.order_id = static_cast<uint32_t>(i);
        rec.qty = qty_dist(rng);
        rec.price = price_dist(rng);
        rec.side = static_cast<uint8_t>(side_dist(rng));
        rec.type = static_cast<uint8_t>(type_dist(rng));
        rec._pad[0] = rec._pad[1] = 0;
        
        out.write(reinterpret_cast<const char*>(&rec), sizeof(rec));
        
        if (rec.side == 0) buy_count++;
        else sell_count++;
    }
    
    auto end = std::chrono::high_resolution_clock::now();
    double ms = std::chrono::duration<double, std::milli>(end - start).count();
    
    out.close();
    
    std::cout << "[OK] File generated successfully\n";
    std::cout << "File size: " << (sizeof(header) + num_orders * sizeof(OrderRecord)) << " bytes\n";
    std::cout << "Buy orders:  " << buy_count << "\n";
    std::cout << "Sell orders: " << sell_count << "\n";
    std::cout << "Generation time: " << ms << " ms\n";
    std::cout << "Throughput: " << static_cast<int>((num_orders * 1000.0) / ms) << " orders/sec\n";
    
    return 0;
}
