#pragma once

// In-memory per-symbol order book. Matching and OCO behavior are unchanged.
#include "engine_types.hpp"

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class OrderBook {
public:
    explicit OrderBook(std::string symbol) : symbol_(std::move(symbol)) {}

    void onPriceUpdate(double price, std::vector<ExecutionMsg>& execs) {
        last_price_ = price;
        has_price_ = true;
        bool progressed = true;
        while (progressed) {
            size_t before = execs.size();
            matchLimits(execs);
            matchOco(execs);
            progressed = execs.size() > before;
        }
    }

    bool placeOrder(SpotOrder order, std::vector<ExecutionMsg>& execs, std::string& rejectReason) {
        if (order.order_type == OrderType::MARKET) {
            if (!has_price_) {
                rejectReason = "No reference price available yet for " + symbol_ + "; try again shortly";
                return false;
            }
            fillOrderCompletely(order, last_price_, execs);
            return true;
        }

        order.status = OrderStatus::OPEN;
        if (order.side == Side::BUY) {
            buyLimits_[order.limit_price].push_back(order);
        } else {
            sellLimits_[order.limit_price].push_back(order);
        }
        entryIndex_[order.db_order_id] = { order.limit_price, order.side == Side::BUY };

        if (has_price_) {
            bool progressed = true;
            while (progressed) {
                size_t before = execs.size();
                matchLimits(execs);
                matchOco(execs);
                progressed = execs.size() > before;
            }
        }
        return true;
    }

    void placeOco(const std::string& dbOrderId, const std::string& userId, const std::string& walletId,
                  const std::string& symbol, double quantity, double limitPrice, double stopPrice,
                  std::vector<ExecutionMsg>& execs) {
        long long upperId = allocateEngineOrderId();
        long long lowerId = allocateEngineOrderId();

        SpotOrder upper = makeOcoLeg(dbOrderId, userId, walletId, symbol, quantity, limitPrice, upperId, lowerId, true);
        SpotOrder lower = makeOcoLeg(dbOrderId, userId, walletId, symbol, quantity, stopPrice, lowerId, upperId, false);

        ocoUpperTriggers_[limitPrice].push_back(upper);
        ocoLowerTriggers_[stopPrice].push_back(lower);
        ocoLegIndex_[upperId] = { limitPrice, true };
        ocoLegIndex_[lowerId] = { stopPrice, false };
        ocoOrderIndex_[dbOrderId] = { limitPrice, stopPrice, upperId, lowerId };

        if (has_price_) {
            bool progressed = true;
            while (progressed) {
                size_t before = execs.size();
                matchLimits(execs);
                matchOco(execs);
                progressed = execs.size() > before;
            }
        }
    }

    bool cancelOrder(const std::string& dbOrderId, std::string& message) {
        auto it = entryIndex_.find(dbOrderId);
        if (it != entryIndex_.end()) {
            double price = it->second.price;
            bool isBuy = it->second.isBuy;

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

        auto ocoIt = ocoOrderIndex_.find(dbOrderId);
        if (ocoIt != ocoOrderIndex_.end()) {
            cancelOcoLegById(ocoIt->second.upperEngineId);
            cancelOcoLegById(ocoIt->second.lowerEngineId);
            ocoOrderIndex_.erase(ocoIt);
            message = "OCO order cancelled";
            return true;
        }

        message = "Order not found on the book (already filled/cancelled, or unknown to this engine)";
        return false;
    }

    struct TopOfBook {
        double last_price = 0;
        bool has_price = false;
        double best_bid = 0;
        double best_bid_qty = 0;
        bool has_bid = false;
        double best_ask = 0;
        double best_ask_qty = 0;
        bool has_ask = false;
    };

    TopOfBook topOfBook() const {
        TopOfBook tb;
        tb.last_price = last_price_;
        tb.has_price = has_price_;
        if (!buyLimits_.empty()) {
            const auto& lvl = *buyLimits_.begin();
            tb.best_bid = lvl.first;
            tb.has_bid = true;
            for (const auto& o : lvl.second) tb.best_bid_qty += o.remaining_quantity;
        }
        if (!sellLimits_.empty()) {
            const auto& lvl = *sellLimits_.begin();
            tb.best_ask = lvl.first;
            tb.has_ask = true;
            for (const auto& o : lvl.second) tb.best_ask_qty += o.remaining_quantity;
        }
        return tb;
    }

    const std::string& symbol() const { return symbol_; }

private:
    std::string symbol_;
    double last_price_ = 0;
    bool has_price_ = false;

    std::map<double, std::deque<SpotOrder>, std::greater<double>> buyLimits_;
    std::map<double, std::deque<SpotOrder>> sellLimits_;

    std::map<double, std::deque<SpotOrder>> ocoUpperTriggers_;
    std::map<double, std::deque<SpotOrder>, std::greater<double>> ocoLowerTriggers_;

    struct EntryLoc { double price; bool isBuy; };
    std::unordered_map<std::string, EntryLoc> entryIndex_;   // keyed by db_order_id (e.g. "SPO-458-TYB-921")

    struct OcoLegLoc { double price; bool isUpper; };
    std::unordered_map<long long, OcoLegLoc> ocoLegIndex_;   // keyed by engine_order_id — unaffected by id migration

    struct OcoOrderLoc { double upperPrice; double lowerPrice; long long upperEngineId; long long lowerEngineId; };
    std::unordered_map<std::string, OcoOrderLoc> ocoOrderIndex_;   // keyed by db_order_id

    void fillOrderCompletely(SpotOrder order, double price, std::vector<ExecutionMsg>& execs) {
        order.status = OrderStatus::FILLED;
        order.remaining_quantity = 0;
        execs.push_back(toExecutionMsg(order, order.quantity, price));
    }

    void matchLimits(std::vector<ExecutionMsg>& execs) {
        if (!has_price_) return;

        while (!buyLimits_.empty()) {
            auto it = buyLimits_.begin();
            if (it->first < last_price_) break;
            fillLevelFIFO(it->second, execs);
            if (it->second.empty()) buyLimits_.erase(it);
        }
        while (!sellLimits_.empty()) {
            auto it = sellLimits_.begin();
            if (it->first > last_price_) break;
            fillLevelFIFO(it->second, execs);
            if (it->second.empty()) sellLimits_.erase(it);
        }
    }

    void fillLevelFIFO(std::deque<SpotOrder>& level, std::vector<ExecutionMsg>& execs) {
        while (!level.empty()) {
            SpotOrder order = level.front();
            level.pop_front();
            entryIndex_.erase(order.db_order_id);
            fillOrderCompletely(order, last_price_, execs);
        }
    }

    void matchOco(std::vector<ExecutionMsg>& execs) {
        if (!has_price_) return;

        while (!ocoUpperTriggers_.empty()) {
            auto it = ocoUpperTriggers_.begin();
            if (it->first > last_price_) break;
            fireOcoLevel(it->second, execs);
            if (it->second.empty()) ocoUpperTriggers_.erase(it);
        }
        while (!ocoLowerTriggers_.empty()) {
            auto it = ocoLowerTriggers_.begin();
            if (it->first < last_price_) break;
            fireOcoLevel(it->second, execs);
            if (it->second.empty()) ocoLowerTriggers_.erase(it);
        }
    }

    void fireOcoLevel(std::deque<SpotOrder>& level, std::vector<ExecutionMsg>& execs) {
        while (!level.empty()) {
            SpotOrder order = level.front();
            level.pop_front();
            ocoLegIndex_.erase(order.engine_order_id);
            ocoOrderIndex_.erase(order.db_order_id);

            if (order.oco_sibling_engine_id != 0) {
                cancelOcoLegById(order.oco_sibling_engine_id);
            }

            order.status = OrderStatus::FILLED;
            order.remaining_quantity = 0;
            execs.push_back(toExecutionMsg(order, order.quantity, last_price_));
        }
    }

    bool cancelOcoLegById(long long engineOrderId) {
        auto it = ocoLegIndex_.find(engineOrderId);
        if (it == ocoLegIndex_.end()) return false;
        double price = it->second.price;
        bool isUpper = it->second.isUpper;

        if (isUpper) {
            auto lvlIt = ocoUpperTriggers_.find(price);
            if (lvlIt != ocoUpperTriggers_.end()) {
                auto& dq = lvlIt->second;
                for (auto dqIt = dq.begin(); dqIt != dq.end(); ++dqIt) {
                    if (dqIt->engine_order_id == engineOrderId) { dq.erase(dqIt); break; }
                }
                if (dq.empty()) ocoUpperTriggers_.erase(lvlIt);
            }
        } else {
            auto lvlIt = ocoLowerTriggers_.find(price);
            if (lvlIt != ocoLowerTriggers_.end()) {
                auto& dq = lvlIt->second;
                for (auto dqIt = dq.begin(); dqIt != dq.end(); ++dqIt) {
                    if (dqIt->engine_order_id == engineOrderId) { dq.erase(dqIt); break; }
                }
                if (dq.empty()) ocoLowerTriggers_.erase(lvlIt);
            }
        }
        ocoLegIndex_.erase(it);
        return true;
    }

    SpotOrder makeOcoLeg(const std::string& dbOrderId, const std::string& userId, const std::string& walletId,
                          const std::string& symbol, double quantity, double legPrice, long long engineOrderId,
                          long long siblingEngineId, bool isUpper) const {
        SpotOrder leg;
        leg.engine_order_id = engineOrderId;
        leg.db_order_id = dbOrderId;
        leg.user_id = userId;
        leg.wallet_id = walletId;
        leg.symbol = symbol;
        leg.side = Side::SELL;
        leg.order_type = OrderType::OCO;
        leg.quantity = quantity;
        leg.remaining_quantity = quantity;
        leg.limit_price = legPrice;
        leg.has_limit_price = true;
        leg.status = OrderStatus::OPEN;
        leg.is_oco_leg = true;
        leg.is_upper_leg = isUpper;
        leg.oco_sibling_engine_id = siblingEngineId;
        return leg;
    }

    ExecutionMsg toExecutionMsg(const SpotOrder& order, double fillQty, double fillPrice) const {
        ExecutionMsg msg;
        msg.db_order_id = order.db_order_id;
        msg.engine_order_id = order.engine_order_id;
        msg.user_id = order.user_id;
        msg.wallet_id = order.wallet_id;
        msg.symbol = order.symbol;
        msg.side = sideToStr(order.side);
        msg.order_type = orderTypeToStr(order.order_type);
        msg.fill_quantity = fillQty;
        msg.fill_price = fillPrice;
        msg.remaining_quantity = order.remaining_quantity;
        msg.status = order.status;
        msg.is_oco_leg = order.is_oco_leg;
        msg.is_upper_leg = order.is_upper_leg;
        return msg;
    }

    static long long nextEngineOrderId() {
        static std::atomic<long long> counter{1};
        return counter.fetch_add(1);
    }

public:
    static long long allocateEngineOrderId() { return nextEngineOrderId(); }
};

