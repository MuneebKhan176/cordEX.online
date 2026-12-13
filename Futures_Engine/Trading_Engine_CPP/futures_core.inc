/* ═══════════════════════════════════════════════════════════════════════
   MINI JSON HELPERS (same approach as trade_engine.cpp, + getBool)
   ═══════════════════════════════════════════════════════════════════════ */
namespace tinyjson {

std::optional<std::string> extractRaw(const std::string& json, const std::string& key) {
    std::string pattern = "\"" + key + "\"";
    size_t keyPos = json.find(pattern);
    if (keyPos == std::string::npos) return std::nullopt;

    size_t colon = json.find(':', keyPos + pattern.size());
    if (colon == std::string::npos) return std::nullopt;

    size_t i = colon + 1;
    while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) i++;
    if (i >= json.size()) return std::nullopt;

    if (json[i] == '"') {
        size_t start = i + 1;
        size_t end = json.find('"', start);
        if (end == std::string::npos) return std::nullopt;
        return json.substr(start, end - start);
    }

    size_t start = i;
    size_t end = start;
    while (end < json.size() && json[end] != ',' && json[end] != '}' &&
           !std::isspace(static_cast<unsigned char>(json[end]))) {
        end++;
    }
    return json.substr(start, end - start);
}

std::optional<std::string> getString(const std::string& json, const std::string& key) {
    return extractRaw(json, key);
}

std::optional<double> getNumber(const std::string& json, const std::string& key) {
    auto raw = extractRaw(json, key);
    if (!raw || *raw == "null" || raw->empty()) return std::nullopt;
    try {
        return std::stod(*raw);
    } catch (...) {
        return std::nullopt;
    }
}

std::optional<long long> getInt(const std::string& json, const std::string& key) {
    auto v = getNumber(json, key);
    if (!v) return std::nullopt;
    return static_cast<long long>(*v);
}

std::optional<bool> getBool(const std::string& json, const std::string& key) {
    auto raw = extractRaw(json, key);
    if (!raw) return std::nullopt;
    if (*raw == "true") return true;
    if (*raw == "false") return false;
    return std::nullopt;
}

std::string esc(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string num(double v, int precision = 8) {
    std::ostringstream out;
    out << std::fixed << std::setprecision(precision) << v;
    return out.str();
}

} // namespace tinyjson

/* ═══════════════════════════════════════════════════════════════════════
   ENUMS & CONVERSIONS
   ═══════════════════════════════════════════════════════════════════════ */
enum class Side { BUY, SELL };
enum class OrderType { MARKET, LIMIT };
enum class PositionSide { LONG, SHORT };
enum class MarginMode { ISOLATED, CROSS };
enum class PositionMode { ONE_WAY, HEDGE };
enum class OrderStatus { OPEN, PARTIALLY_FILLED, FILLED, CANCELLED, REJECTED };
enum class PositionStatus { OPEN, CLOSED };
enum class TriggerType { NONE, TAKE_PROFIT, STOP_LOSS, LIQUIDATION };
enum class PositionAction { OPEN, INCREASE, DECREASE, CLOSE, REVERSE };

std::optional<Side> parseSide(const std::string& s) {
    if (s == "BUY") return Side::BUY;
    if (s == "SELL") return Side::SELL;
    return std::nullopt;
}
std::string sideToStr(Side s) { return s == Side::BUY ? "BUY" : "SELL"; }

std::optional<OrderType> parseOrderType(const std::string& s) {
    if (s == "MARKET") return OrderType::MARKET;
    if (s == "LIMIT") return OrderType::LIMIT;
    return std::nullopt;
}
std::string orderTypeToStr(OrderType t) { return t == OrderType::MARKET ? "MARKET" : "LIMIT"; }

std::optional<PositionSide> parsePositionSide(const std::string& s) {
    if (s == "LONG") return PositionSide::LONG;
    if (s == "SHORT") return PositionSide::SHORT;
    return std::nullopt;
}
std::string positionSideToStr(PositionSide s) { return s == PositionSide::LONG ? "LONG" : "SHORT"; }

std::optional<MarginMode> parseMarginMode(const std::string& s) {
    if (s == "ISOLATED") return MarginMode::ISOLATED;
    if (s == "CROSS") return MarginMode::CROSS;
    return std::nullopt;
}
std::string marginModeToStr(MarginMode m) { return m == MarginMode::ISOLATED ? "ISOLATED" : "CROSS"; }

std::optional<PositionMode> parsePositionMode(const std::string& s) {
    if (s == "ONE_WAY") return PositionMode::ONE_WAY;
    if (s == "HEDGE") return PositionMode::HEDGE;
    return std::nullopt;
}
std::string positionModeToStr(PositionMode m) { return m == PositionMode::ONE_WAY ? "ONE_WAY" : "HEDGE"; }

std::string statusToStr(OrderStatus s) {
    switch (s) {
        case OrderStatus::OPEN: return "OPEN";
        case OrderStatus::PARTIALLY_FILLED: return "PARTIALLY_FILLED";
        case OrderStatus::FILLED: return "FILLED";
        case OrderStatus::CANCELLED: return "CANCELLED";
        case OrderStatus::REJECTED: return "REJECTED";
    }
    return "OPEN";
}

std::string positionActionToStr(PositionAction a) {
    switch (a) {
        case PositionAction::OPEN: return "OPEN";
        case PositionAction::INCREASE: return "INCREASE";
        case PositionAction::DECREASE: return "DECREASE";
        case PositionAction::CLOSE: return "CLOSE";
        case PositionAction::REVERSE: return "REVERSE";
    }
    return "OPEN";
}

std::string triggerToStr(TriggerType t) {
    switch (t) {
        case TriggerType::NONE: return "NONE";
        case TriggerType::TAKE_PROFIT: return "TAKE_PROFIT";
        case TriggerType::STOP_LOSS: return "STOP_LOSS";
        case TriggerType::LIQUIDATION: return "LIQUIDATION";
    }
    return "NONE";
}

long long nowMillis() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

/* ═══════════════════════════════════════════════════════════════════════
   SUPPORTED SYMBOLS & RISK CONSTANTS
   ═══════════════════════════════════════════════════════════════════════ */
static const std::vector<std::string> SUPPORTED_SYMBOLS = {
    "BTCUSDT", "ETHUSDT", "BNBUSDT", "SOLUSDT", "XRPUSDT", "USDCUSDT"
};

bool isSupportedSymbol(const std::string& s) {
    for (const auto& sym : SUPPORTED_SYMBOLS) if (sym == s) return true;
    return false;
}

static const int MIN_LEVERAGE = 1;
static const int MAX_LEVERAGE = 125;
static const double TAKER_FEE_RATE = 0.0004; // 4 bps, flat — see file header

// Simplified tiered maintenance-margin schedule, keyed by position
// notional (quantity * mark_price). Real exchanges publish a much longer
// table per symbol; this is a stand-in with the same shape so it's a
// one-function change to plug in the real one later.
double maintenanceMarginRate(double notional) {
    if (notional <= 50000.0)   return 0.004;  // 0.40%
    if (notional <= 250000.0)  return 0.005;  // 0.50%
    if (notional <= 1000000.0) return 0.010;  // 1.00%
    return 0.020;                              // 2.00%
}

/* ═══════════════════════════════════════════════════════════════════════
   POSITION MODEL

   NOTE: user_id / wallet_id are now std::string (e.g. "UID-726-WXJ-085",
   "FT-...") — MySQL's ids were switched from AUTO_INCREMENT ints to
   app-generated prefixed strings, and the engine has to match. Anywhere
   these were previously `long long`, they're `std::string` now.
   ═══════════════════════════════════════════════════════════════════════ */
struct Position {
    std::string position_key;   // "<user_id>:<symbol>:<LONG|SHORT>"
    std::string user_id;
    std::string wallet_id;
    std::string symbol;
    PositionSide side = PositionSide::LONG;
    MarginMode margin_mode = MarginMode::ISOLATED;

    double quantity = 0;
    double entry_price = 0;
    int leverage = 1;

    double initial_margin = 0;  // sum of (added_qty * price / leverage) over the position's life so far

    bool has_take_profit = false;
    double take_profit = 0;
    bool has_stop_loss = false;
    double stop_loss = 0;

    PositionStatus status = PositionStatus::OPEN;
};

// Engine-side mirror of a user's futures wallet. RAM-only — see file
// header on SYNC_WALLET for how Node re-hydrates this after a restart.
struct WalletMirror {
    std::string user_id;
    std::string wallet_id;
    double wallet_balance = 0;
    PositionMode position_mode = PositionMode::ONE_WAY;
    bool known = false; // false until seeded by a PLACE_ORDER hint or SYNC_WALLET
};

struct MarginSnapshot {
    double wallet_balance = 0;
    double used_margin = 0;
    double available_margin = 0;
};

/* ═══════════════════════════════════════════════════════════════════════
   OUTBOUND MESSAGE BUILDERS
   ═══════════════════════════════════════════════════════════════════════ */
std::string orderAckToJson(const std::string& request_id, const std::string& db_order_id,
                            long long engine_order_id, bool accepted,
                            const std::string& message, const std::vector<std::string>& errors) {
    std::ostringstream out;
    out << "{\"type\":\"ORDER_ACK\",\"request_id\":\"" << tinyjson::esc(request_id) << "\","
        << "\"order_id\":\"" << tinyjson::esc(db_order_id) << "\",\"engine_order_id\":" << engine_order_id << ","
        << "\"accepted\":" << (accepted ? "true" : "false") << ","
        << "\"message\":\"" << tinyjson::esc(message) << "\",\"errors\":[";
    for (size_t i = 0; i < errors.size(); i++) {
        out << "\"" << tinyjson::esc(errors[i]) << "\"";
        if (i + 1 < errors.size()) out << ",";
    }
    out << "]}";
    return out.str();
}

std::string cancelAckToJson(const std::string& request_id, const std::string& db_order_id,
                             bool cancelled, const std::string& message) {
    std::ostringstream out;
    out << "{\"type\":\"CANCEL_ACK\",\"request_id\":\"" << tinyjson::esc(request_id) << "\","
        << "\"order_id\":\"" << tinyjson::esc(db_order_id) << "\",\"cancelled\":" << (cancelled ? "true" : "false") << ","
        << "\"message\":\"" << tinyjson::esc(message) << "\"}";
    return out.str();
}

std::string errorToJson(const std::string& request_id, const std::string& message) {
    std::ostringstream out;
    out << "{\"type\":\"ERROR\",\"request_id\":\"" << tinyjson::esc(request_id)
        << "\",\"message\":\"" << tinyjson::esc(message) << "\"}";
    return out.str();
}

struct ExecutionMsg {
    std::string request_id;
    std::string db_order_id;
    long long engine_order_id = 0;
    std::string user_id;
    std::string wallet_id;
    std::string symbol;
    Side side = Side::BUY;
    OrderType order_type = OrderType::MARKET;
    PositionSide position_side = PositionSide::LONG;
    PositionAction position_action = PositionAction::OPEN;
    double fill_quantity = 0;
    double fill_price = 0;
    double remaining_quantity = 0;
    OrderStatus status = OrderStatus::FILLED;
    double realized_pnl = 0;
    TriggerType trigger = TriggerType::NONE;
    int leverage = 1;
    MarginMode margin_mode = MarginMode::ISOLATED;   // wire needs the mode actually applied to
                                                        // this fill, not just whatever the
                                                        // position started as.
    double initial_margin = 0;   // FIX (bug #2): so Node can persist positions.initial_margin
                                    // instead of it staying permanently NULL.
};

std::string executionToJson(const ExecutionMsg& e) {
    std::ostringstream out;
    out << "{\"type\":\"EXECUTION\",\"request_id\":\"" << tinyjson::esc(e.request_id) << "\","
        << "\"order_id\":\"" << tinyjson::esc(e.db_order_id) << "\",\"engine_order_id\":" << e.engine_order_id << ","
        << "\"user_id\":\"" << tinyjson::esc(e.user_id) << "\",\"wallet_id\":\"" << tinyjson::esc(e.wallet_id) << "\","
        << "\"symbol\":\"" << tinyjson::esc(e.symbol) << "\","
        << "\"side\":\"" << sideToStr(e.side) << "\","
        << "\"order_type\":\"" << orderTypeToStr(e.order_type) << "\","
        << "\"position_side\":\"" << positionSideToStr(e.position_side) << "\","
        << "\"position_action\":\"" << positionActionToStr(e.position_action) << "\","
        << "\"fill_quantity\":" << tinyjson::num(e.fill_quantity, 10) << ","
        << "\"fill_price\":" << tinyjson::num(e.fill_price, 8) << ","
        << "\"remaining_quantity\":" << tinyjson::num(e.remaining_quantity, 10) << ","
        << "\"status\":\"" << statusToStr(e.status) << "\","
        << "\"realized_pnl\":" << tinyjson::num(e.realized_pnl, 2) << ","
        << "\"trigger\":\"" << triggerToStr(e.trigger) << "\","
        << "\"leverage\":" << e.leverage << ","
        << "\"margin_mode\":\"" << marginModeToStr(e.margin_mode) << "\","
        << "\"initial_margin\":" << tinyjson::num(e.initial_margin, 2) << ","   // FIX (bug #2)
        << "\"timestamp\":" << nowMillis() << "}";
    return out.str();
}

std::string positionUpdateToJson(const std::string& request_id, const Position& p,
                                  double liquidation_price, bool has_liq_price,
                                  double unrealized_pnl, double mark_price,
                                  double maintenance_margin) {
    std::ostringstream out;
    out << "{\"type\":\"POSITION_UPDATE\",\"request_id\":\"" << tinyjson::esc(request_id) << "\","
        << "\"position_key\":\"" << tinyjson::esc(p.position_key) << "\","
        << "\"user_id\":\"" << tinyjson::esc(p.user_id) << "\",\"wallet_id\":\"" << tinyjson::esc(p.wallet_id) << "\","
        << "\"symbol\":\"" << tinyjson::esc(p.symbol) << "\","
        << "\"position_side\":\"" << positionSideToStr(p.side) << "\","
        << "\"margin_mode\":\"" << marginModeToStr(p.margin_mode) << "\","
        << "\"quantity\":" << tinyjson::num(p.quantity, 10) << ","
        << "\"entry_price\":" << tinyjson::num(p.entry_price, 8) << ","
        << "\"leverage\":" << p.leverage << ","
        << "\"initial_margin\":" << tinyjson::num(p.initial_margin, 2) << ","
        << "\"maintenance_margin\":" << tinyjson::num(maintenance_margin, 2) << ",";
    if (has_liq_price) out << "\"liquidation_price\":" << tinyjson::num(liquidation_price, 8) << ",";
    else out << "\"liquidation_price\":null,";
    out << "\"unrealized_pnl\":" << tinyjson::num(unrealized_pnl, 2) << ","
        << "\"mark_price\":" << tinyjson::num(mark_price, 8) << ","
        << "\"status\":\"" << (p.status == PositionStatus::OPEN ? "OPEN" : "CLOSED") << "\",";
    if (p.has_take_profit) out << "\"take_profit\":" << tinyjson::num(p.take_profit, 8) << ",";
    else out << "\"take_profit\":null,";
    if (p.has_stop_loss) out << "\"stop_loss\":" << tinyjson::num(p.stop_loss, 8) << ",";
    else out << "\"stop_loss\":null,";
    out << "\"timestamp\":" << nowMillis() << "}";
    return out.str();
}

std::string marginUpdateToJson(const std::string& request_id, const std::string& user_id, const std::string& wallet_id,
                                const MarginSnapshot& m) {
    std::ostringstream out;
    out << "{\"type\":\"MARGIN_UPDATE\",\"request_id\":\"" << tinyjson::esc(request_id) << "\","
        << "\"user_id\":\"" << tinyjson::esc(user_id) << "\",\"wallet_id\":\"" << tinyjson::esc(wallet_id) << "\","
        << "\"wallet_balance\":" << tinyjson::num(m.wallet_balance, 2) << ","
        << "\"used_margin\":" << tinyjson::num(m.used_margin, 2) << ","
        << "\"available_margin\":" << tinyjson::num(m.available_margin, 2) << ","
        << "\"timestamp\":" << nowMillis() << "}";
    return out.str();
}

std::string liquidationToJson(const std::string& request_id, const Position& p,
                               double liquidated_qty, double remaining_qty,
                               double liquidation_price, double mark_price,
                               double realized_pnl, bool is_partial) {
    std::ostringstream out;
    out << "{\"type\":\"LIQUIDATION\",\"request_id\":\"" << tinyjson::esc(request_id) << "\","
        << "\"position_key\":\"" << tinyjson::esc(p.position_key) << "\","
        << "\"user_id\":\"" << tinyjson::esc(p.user_id) << "\",\"wallet_id\":\"" << tinyjson::esc(p.wallet_id) << "\","
        << "\"symbol\":\"" << tinyjson::esc(p.symbol) << "\","
        << "\"position_side\":\"" << positionSideToStr(p.side) << "\","
        << "\"margin_mode\":\"" << marginModeToStr(p.margin_mode) << "\","
        << "\"initial_margin\":" << tinyjson::num(p.initial_margin, 2) << ","   // FIX (bug #2):
                                                                                    // p is already
                                                                                    // leg->position_after,
                                                                                    // which carries the
                                                                                    // correct post-
                                                                                    // liquidation value.
        << "\"liquidated_quantity\":" << tinyjson::num(liquidated_qty, 10) << ","
        << "\"remaining_quantity\":" << tinyjson::num(remaining_qty, 10) << ","
        << "\"liquidation_price\":" << tinyjson::num(liquidation_price, 8) << ","
        << "\"mark_price\":" << tinyjson::num(mark_price, 8) << ","
        << "\"realized_pnl\":" << tinyjson::num(realized_pnl, 2) << ","
        << "\"is_partial\":" << (is_partial ? "true" : "false") << ","
        << "\"timestamp\":" << nowMillis() << "}";
    return out.str();
}

std::string fundingAppliedToJson(const std::string& request_id, const Position& p,
                                  double funding_rate, double funding_fee, double mark_price) {
    std::ostringstream out;
    out << "{\"type\":\"FUNDING_APPLIED\",\"request_id\":\"" << tinyjson::esc(request_id) << "\","
        << "\"position_key\":\"" << tinyjson::esc(p.position_key) << "\","
        << "\"user_id\":\"" << tinyjson::esc(p.user_id) << "\",\"wallet_id\":\"" << tinyjson::esc(p.wallet_id) << "\","
        << "\"symbol\":\"" << tinyjson::esc(p.symbol) << "\","
        << "\"position_side\":\"" << positionSideToStr(p.side) << "\","
        << "\"funding_rate\":" << tinyjson::num(funding_rate, 8) << ","
        << "\"funding_fee\":" << tinyjson::num(funding_fee, 2) << ","
        << "\"mark_price\":" << tinyjson::num(mark_price, 8) << ","
        << "\"timestamp\":" << nowMillis() << "}";
    return out.str();
}

