#pragma once

// Shared domain models, wire messages, conversions, and packet parsing.
#include "json_utils.hpp"

#include <chrono>
#include <cmath>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

enum class Side { BUY, SELL };
enum class OrderType { MARKET, LIMIT, OCO };
enum class OrderStatus { OPEN, PARTIALLY_FILLED, FILLED, CANCELLED, REJECTED };

inline std::optional<Side> parseSide(const std::string& s) {
    if (s == "BUY") return Side::BUY;
    if (s == "SELL") return Side::SELL;
    return std::nullopt;
}
inline std::string sideToStr(Side s) { return s == Side::BUY ? "BUY" : "SELL"; }

inline std::optional<OrderType> parseOrderType(const std::string& s) {
    if (s == "MARKET") return OrderType::MARKET;
    if (s == "LIMIT") return OrderType::LIMIT;
    if (s == "OCO") return OrderType::OCO;
    return std::nullopt;
}
inline std::string orderTypeToStr(OrderType t) {
    switch (t) {
        case OrderType::MARKET: return "MARKET";
        case OrderType::LIMIT: return "LIMIT";
        case OrderType::OCO: return "OCO";
    }
    return "MARKET";
}

inline std::string statusToStr(OrderStatus s) {
    switch (s) {
        case OrderStatus::OPEN: return "OPEN";
        case OrderStatus::PARTIALLY_FILLED: return "PARTIALLY_FILLED";
        case OrderStatus::FILLED: return "FILLED";
        case OrderStatus::CANCELLED: return "CANCELLED";
        case OrderStatus::REJECTED: return "REJECTED";
    }
    return "OPEN";
}

inline long long nowMillis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

/* ═══════════════════════════════════════════════════════════════════════
   SUPPORTED TRADING PAIRS
   ═══════════════════════════════════════════════════════════════════════ */
inline const std::vector<std::string> SUPPORTED_SYMBOLS = {
    "BTCUSDT", "ETHUSDT", "BNBUSDT", "SOLUSDT", "XRPUSDT", "DOGEUSDT", "ADAUSDT"
};

inline bool isSupportedSymbol(const std::string& s) {
    for (const auto& sym : SUPPORTED_SYMBOLS) if (sym == s) return true;
    return false;
}

/* ═══════════════════════════════════════════════════════════════════════
   ORDER MODEL
   ═══════════════════════════════════════════════════════════════════════ */
struct SpotOrder {
    long long engine_order_id = 0;   // assigned by this engine, process-lifetime unique — NOT part of the id migration
    std::string db_order_id;         // Node's spot_orders.order_id — e.g. "SPO-458-TYB-921" — the real correlation key
    std::string user_id;             // Node's users.id — e.g. "UID-284-QXM-731"
    std::string wallet_id;           // Node's spot_wallet.wallet_id — e.g. "SP-901-WAZ-118"
    std::string symbol;
    Side side = Side::BUY;
    OrderType order_type = OrderType::MARKET;

    double quantity = 0;
    double remaining_quantity = 0;

    bool has_limit_price = false;
    double limit_price = 0;      // LIMIT: the limit price. OCO leg: this leg's trigger price.

    OrderStatus status = OrderStatus::OPEN;
    long long sequence = 0;          // insertion order, for FIFO tie-breaking / logging

    // Set only on the two synthetic legs an OCO order is split into
    // internally (both share db_order_id, but each gets its own
    // engine_order_id). A plain MARKET/LIMIT order never sets these.
    bool is_oco_leg = false;
    bool is_upper_leg = false;            // true = the take-profit-style (limit_price) leg, false = the stop-style leg
    long long oco_sibling_engine_id = 0;  // the other leg — cancelled automatically when this one fires
};

/* ═══════════════════════════════════════════════════════════════════════
   OUTBOUND MESSAGE STRUCTS
   ═══════════════════════════════════════════════════════════════════════ */
struct ExecutionMsg {
    std::string request_id;
    std::string db_order_id;
    long long engine_order_id = 0;   // internal engine id — NOT part of the id migration
    std::string user_id;
    std::string wallet_id;
    std::string symbol;
    std::string side;
    std::string order_type;
    double fill_quantity = 0;
    double fill_price = 0;
    double remaining_quantity = 0;
    OrderStatus status = OrderStatus::FILLED;
    bool is_oco_leg = false;
    bool is_upper_leg = false; // meaningful only when is_oco_leg is true
};

inline std::string executionToJson(const ExecutionMsg& e) {
    std::ostringstream out;
    out << "{";
    out << "\"type\":\"EXECUTION\",";
    out << "\"request_id\":\"" << tinyjson::esc(e.request_id) << "\",";
    out << "\"order_id\":\"" << tinyjson::esc(e.db_order_id) << "\",";
    out << "\"engine_order_id\":" << e.engine_order_id << ",";
    out << "\"user_id\":\"" << tinyjson::esc(e.user_id) << "\",";
    out << "\"wallet_id\":\"" << tinyjson::esc(e.wallet_id) << "\",";
    out << "\"symbol\":\"" << tinyjson::esc(e.symbol) << "\",";
    out << "\"side\":\"" << e.side << "\",";
    out << "\"order_type\":\"" << e.order_type << "\",";
    out << "\"fill_quantity\":" << tinyjson::num(e.fill_quantity, 10) << ",";
    out << "\"fill_price\":" << tinyjson::num(e.fill_price, 8) << ",";
    out << "\"remaining_quantity\":" << tinyjson::num(e.remaining_quantity, 10) << ",";
    out << "\"status\":\"" << statusToStr(e.status) << "\",";
    out << "\"is_oco_leg\":" << (e.is_oco_leg ? "true" : "false");
    if (e.is_oco_leg) {
        out << ",\"oco_leg\":\"" << (e.is_upper_leg ? "LIMIT" : "STOP") << "\"";
    }
    out << ",\"timestamp\":" << nowMillis();
    out << "}";
    return out.str();
}

inline std::string orderAckToJson(const std::string& request_id, const std::string& db_order_id,
                            long long engine_order_id, bool accepted,
                            const std::string& message, const std::vector<std::string>& errors) {
    std::ostringstream out;
    out << "{";
    out << "\"type\":\"ORDER_ACK\",";
    out << "\"request_id\":\"" << tinyjson::esc(request_id) << "\",";
    out << "\"order_id\":\"" << tinyjson::esc(db_order_id) << "\",";
    out << "\"engine_order_id\":" << engine_order_id << ",";
    out << "\"accepted\":" << (accepted ? "true" : "false") << ",";
    out << "\"message\":\"" << tinyjson::esc(message) << "\",";
    out << "\"errors\":[";
    for (size_t i = 0; i < errors.size(); i++) {
        out << "\"" << tinyjson::esc(errors[i]) << "\"";
        if (i + 1 < errors.size()) out << ",";
    }
    out << "]}";
    return out.str();
}

inline std::string cancelAckToJson(const std::string& request_id, const std::string& db_order_id,
                             bool cancelled, const std::string& message) {
    std::ostringstream out;
    out << "{";
    out << "\"type\":\"CANCEL_ACK\",";
    out << "\"request_id\":\"" << tinyjson::esc(request_id) << "\",";
    out << "\"order_id\":\"" << tinyjson::esc(db_order_id) << "\",";
    out << "\"cancelled\":" << (cancelled ? "true" : "false") << ",";
    out << "\"message\":\"" << tinyjson::esc(message) << "\"";
    out << "}";
    return out.str();
}

inline std::string errorToJson(const std::string& request_id, const std::string& message) {
    std::ostringstream out;
    out << "{\"type\":\"ERROR\",\"request_id\":\"" << tinyjson::esc(request_id)
        << "\",\"message\":\"" << tinyjson::esc(message) << "\"}";
    return out.str();
}

/* Inbound wire packet model and parser. */
struct InboundPacket {
    std::string request_id;
    std::string action;
    std::string order_id;    // Node's spot_orders.order_id — e.g. "SPO-458-TYB-921"
    std::string user_id;     // Node's users.id — e.g. "UID-284-QXM-731"
    std::string wallet_id;   // Node's spot_wallet.wallet_id — e.g. "SP-901-WAZ-118"
    std::string symbol;
    std::string side;
    std::string order_type;
    double quantity = 0;
    std::optional<double> limit_price;
    std::optional<double> stop_price;
    std::optional<double> price;
};

inline InboundPacket parseInbound(const std::string& json) {
    InboundPacket p;
    if (auto v = tinyjson::getString(json, "request_id")) p.request_id = *v;
    if (auto v = tinyjson::getString(json, "action")) p.action = *v;
    if (auto v = tinyjson::getString(json, "order_id")) p.order_id = *v;
    if (auto v = tinyjson::getString(json, "user_id")) p.user_id = *v;
    if (auto v = tinyjson::getString(json, "wallet_id")) p.wallet_id = *v;
    if (auto v = tinyjson::getString(json, "symbol")) p.symbol = *v;
    if (auto v = tinyjson::getString(json, "side")) p.side = *v;
    if (auto v = tinyjson::getString(json, "order_type")) p.order_type = *v;
    if (auto v = tinyjson::getNumber(json, "quantity")) p.quantity = *v;
    p.limit_price = tinyjson::getNumber(json, "limit_price");
    p.stop_price = tinyjson::getNumber(json, "stop_price");
    p.price = tinyjson::getNumber(json, "price");
    return p;
}

