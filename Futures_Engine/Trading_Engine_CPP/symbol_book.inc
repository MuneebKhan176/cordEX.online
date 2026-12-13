/* ═══════════════════════════════════════════════════════════════════════
   SYMBOL BOOK — Matching Engine (price-time priority, same shape as the
   spot OrderBook). MARKET fills immediately at the last-traded price;
   LIMIT rests until the last-traded price crosses it. On any fill, hands
   off to AccountManager instead of emitting a plain asset transfer.
   ═══════════════════════════════════════════════════════════════════════ */
struct RestingOrder {
    long long engine_order_id = 0; // engine-internal counter only, never persisted to MySQL
    std::string db_order_id;
    std::string user_id;
    std::string wallet_id;
    std::string symbol;
    Side side = Side::BUY;
    PositionSide position_side = PositionSide::LONG;
    MarginMode margin_mode = MarginMode::ISOLATED;
    PositionMode position_mode = PositionMode::ONE_WAY;
    int leverage = 1;
    bool reduce_only = false;
    double quantity = 0;
    double remaining_quantity = 0;
    double limit_price = 0;
    std::optional<double> take_profit;
    std::optional<double> stop_loss;
};

class SymbolBook {
public:
    explicit SymbolBook(std::string symbol, AccountManager& accounts)
        : symbol_(std::move(symbol)), accounts_(accounts) {}

    static long long allocateEngineOrderId() {
        static std::atomic<long long> counter{1};
        return counter.fetch_add(1);
    }

    // Returns false only for "MARKET order but no reference price yet".
    // On success, appends ORDER_ACK-adjacent EXECUTION/POSITION_UPDATE/
    // MARGIN_UPDATE lines to `out` for whatever filled immediately.
    bool placeOrder(const std::string& request_id, RestingOrder order, OrderType type,
                     std::vector<std::string>& out, std::string& rejectReason) {
        if (type == OrderType::MARKET) {
            if (!has_price_) {
                rejectReason = "No reference price available yet for " + symbol_ + "; try again shortly";
                return false;
            }
            fillOrder(request_id, order, order.quantity, last_price_, out);
            return true;
        }

        // LIMIT — rest it, then try to match immediately in case it's
        // already marketable against the current last price.
        entryIndex_[order.db_order_id] = { order.limit_price, order.side == Side::BUY };
        if (order.side == Side::BUY) buyLimits_[order.limit_price].push_back(order);
        else sellLimits_[order.limit_price].push_back(order);

        if (has_price_) matchLimitsAgainstLastPrice(request_id, out);
        return true;
    }

    bool cancelOrder(const std::string& dbOrderId, std::string& message) {
        auto it = entryIndex_.find(dbOrderId);
        if (it == entryIndex_.end()) {
            message = "Order not found on the book (already filled/cancelled, or unknown to this engine)";
            return false;
        }
        double price = it->second.price;
        bool isBuy = it->second.isBuy;
        // buyLimits_ and sellLimits_ are different std::map instantiations
        // (buy side uses std::greater<double> for highest-price-first), so
        // they can't share a reference via a ternary — branch explicitly,
        // same as the spot engine's cancelOrder.
        if (isBuy) {
            auto lvlIt = buyLimits_.find(price);
            if (lvlIt != buyLimits_.end()) {
                auto& dq = lvlIt->second;
                for (auto dqIt = dq.begin(); dqIt != dq.end(); ++dqIt) {
                    if (dqIt->db_order_id == dbOrderId) { dq.erase(dqIt); break; }
                }
                if (dq.empty()) buyLimits_.erase(lvlIt);
            }
        } else {
            auto lvlIt = sellLimits_.find(price);
            if (lvlIt != sellLimits_.end()) {
                auto& dq = lvlIt->second;
                for (auto dqIt = dq.begin(); dqIt != dq.end(); ++dqIt) {
                    if (dqIt->db_order_id == dbOrderId) { dq.erase(dqIt); break; }
                }
                if (dq.empty()) sellLimits_.erase(lvlIt);
            }
        }
        entryIndex_.erase(it);
        message = "Order cancelled";
        return true;
    }

    void onPriceUpdate(const std::string& request_id, double price, std::vector<std::string>& out) {
        last_price_ = price;
        has_price_ = true;
        matchLimitsAgainstLastPrice(request_id, out);
    }

    struct TopOfBook {
        double last_price = 0; bool has_price = false;
        double best_bid = 0; double best_bid_qty = 0; bool has_bid = false;
        double best_ask = 0; double best_ask_qty = 0; bool has_ask = false;
    };
    TopOfBook topOfBook() const {
        TopOfBook tb;
        tb.last_price = last_price_; tb.has_price = has_price_;
        if (!buyLimits_.empty()) {
            const auto& lvl = *buyLimits_.begin();
            tb.best_bid = lvl.first; tb.has_bid = true;
            for (auto& o : lvl.second) tb.best_bid_qty += o.remaining_quantity;
        }
        if (!sellLimits_.empty()) {
            const auto& lvl = *sellLimits_.begin();
            tb.best_ask = lvl.first; tb.has_ask = true;
            for (auto& o : lvl.second) tb.best_ask_qty += o.remaining_quantity;
        }
        return tb;
    }

private:
    std::string symbol_;
    AccountManager& accounts_;
    double last_price_ = 0;
    bool has_price_ = false;

    std::map<double, std::deque<RestingOrder>, std::greater<double>> buyLimits_;
    std::map<double, std::deque<RestingOrder>> sellLimits_;
    struct EntryLoc { double price; bool isBuy; };
    std::unordered_map<std::string, EntryLoc> entryIndex_;

    void matchLimitsAgainstLastPrice(const std::string& request_id, std::vector<std::string>& out) {
        bool progressed = true;
        while (progressed) {
            progressed = false;
            while (!buyLimits_.empty()) {
                auto it = buyLimits_.begin();
                if (it->first < last_price_) break;
                fillLevelFIFO(request_id, it->second, out);
                if (it->second.empty()) buyLimits_.erase(it);
                progressed = true;
            }
            while (!sellLimits_.empty()) {
                auto it = sellLimits_.begin();
                if (it->first > last_price_) break;
                fillLevelFIFO(request_id, it->second, out);
                if (it->second.empty()) sellLimits_.erase(it);
                progressed = true;
            }
        }
    }

    void fillLevelFIFO(const std::string& request_id, std::deque<RestingOrder>& level, std::vector<std::string>& out) {
        while (!level.empty()) {
            RestingOrder order = level.front();
            level.pop_front();
            entryIndex_.erase(order.db_order_id);
            fillOrder(request_id, order, order.quantity, last_price_, out);
        }
    }

    void fillOrder(const std::string& request_id, const RestingOrder& order, double qty, double price,
                    std::vector<std::string>& out) {
        auto result = accounts_.applyFill(order.user_id, order.wallet_id, order.symbol,
                                           order.position_side, order.margin_mode, order.leverage,
                                           order.reduce_only, order.position_mode, qty, price,
                                           order.take_profit, order.stop_loss);

        double totalFilled = result.total_filled;
        double remaining = qty - totalFilled; // >0 only if reduce-only had nothing left to reduce

        for (auto& leg : result.legs) {
            ExecutionMsg ex;
            ex.request_id = request_id;
            ex.db_order_id = order.db_order_id;
            ex.engine_order_id = order.engine_order_id;
            ex.user_id = order.user_id;
            ex.wallet_id = order.wallet_id;
            ex.symbol = order.symbol;
            ex.side = order.side;
            ex.order_type = order.limit_price > 0 ? OrderType::LIMIT : OrderType::MARKET;
            ex.position_side = leg.position_after.side;
            ex.position_action = leg.action;
            ex.fill_quantity = leg.filled_qty;
            ex.fill_price = leg.fill_price;
            ex.remaining_quantity = remaining;
            ex.status = remaining > 1e-9 ? OrderStatus::PARTIALLY_FILLED : OrderStatus::FILLED;
            ex.realized_pnl = leg.realized_pnl;
            ex.trigger = TriggerType::NONE;
            ex.margin_mode = leg.position_after.margin_mode;
            ex.leverage = leg.position_after.leverage;                 // FIX (bug #1): was left at
                                                                          // the struct default of 1
                                                                          // on every fill.
            ex.initial_margin = leg.position_after.initial_margin;     // FIX (bug #2)
            out.push_back(executionToJson(ex));

            double mp = accounts_.markPriceOr(order.symbol, leg.fill_price);
            double upnl = leg.position_still_open ? AccountManager::unrealizedPnl(leg.position_after, mp) : 0;
            double maint = leg.position_still_open ? AccountManager::maintenanceMargin(leg.position_after, mp) : 0;
            // Mode-aware liquidation price so CROSS fills also get a
            // computed liquidation price instead of null.
            auto liq = leg.position_still_open ? accounts_.computeLiquidationPriceForPosition(leg.position_after) : std::nullopt;
            out.push_back(positionUpdateToJson(request_id, leg.position_after, liq.value_or(0), liq.has_value(),
                                                upnl, mp, maint));
            out.push_back(marginUpdateToJson(request_id, order.user_id, order.wallet_id,
                                              accounts_.recomputeMargin(order.user_id)));
        }

        if (totalFilled <= 1e-12) {
            out.push_back(errorToJson(request_id,
                "Reduce-only order for " + order.symbol + " had no matching open position to reduce"));
        }
    }
};

