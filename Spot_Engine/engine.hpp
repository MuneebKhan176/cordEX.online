#pragma once

// Packet validation and dispatch over the existing order-book behavior.
#include "order_book.hpp"

#include <cmath>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

class Engine {
public:
    std::vector<std::string> handlePacket(const InboundPacket& in) {
        std::vector<std::string> out;

        if (in.action == "PLACE_ORDER") {
            handlePlaceOrder(in, out);
        } else if (in.action == "CANCEL_ORDER") {
            handleCancelOrder(in, out);
        } else if (in.action == "PRICE_UPDATE") {
            handlePriceUpdate(in, out);
        } else {
            out.push_back(errorToJson(in.request_id, "Unknown action: '" + in.action + "'"));
        }
        return out;
    }

private:
    std::unordered_map<std::string, OrderBook> books_;

    OrderBook& bookFor(const std::string& symbol) {
        auto it = books_.find(symbol);
        if (it == books_.end()) {
            it = books_.emplace(symbol, OrderBook(symbol)).first;
        }
        return it->second;
    }

    void appendBookUpdate(const std::string& symbol, std::vector<std::string>& out) {
        auto& book = bookFor(symbol);
        auto tb = book.topOfBook();
        std::ostringstream o;
        o << "{";
        o << "\"type\":\"ORDER_BOOK_UPDATE\",";
        o << "\"symbol\":\"" << tinyjson::esc(symbol) << "\",";
        if (tb.has_price) o << "\"last_price\":" << tinyjson::num(tb.last_price, 8) << ","; else o << "\"last_price\":null,";
        if (tb.has_bid) {
            o << "\"best_bid\":" << tinyjson::num(tb.best_bid, 8) << ",";
            o << "\"best_bid_qty\":" << tinyjson::num(tb.best_bid_qty, 10) << ",";
        } else {
            o << "\"best_bid\":null,\"best_bid_qty\":0,";
        }
        if (tb.has_ask) {
            o << "\"best_ask\":" << tinyjson::num(tb.best_ask, 8) << ",";
            o << "\"best_ask_qty\":" << tinyjson::num(tb.best_ask_qty, 10) << ",";
        } else {
            o << "\"best_ask\":null,\"best_ask_qty\":0,";
        }
        o << "\"timestamp\":" << nowMillis();
        o << "}";
        out.push_back(o.str());
    }

    std::vector<std::string> validatePlaceOrder(const InboundPacket& in) {
        std::vector<std::string> errors;

        if (in.order_id.empty()) errors.push_back("Missing or invalid order_id");
        if (in.user_id.empty()) errors.push_back("Missing or invalid user_id");
        if (in.wallet_id.empty()) errors.push_back("Missing or invalid wallet_id");
        if (in.symbol.empty() || !isSupportedSymbol(in.symbol)) errors.push_back("Symbol is missing or not a known trading pair");
        if (in.side != "BUY" && in.side != "SELL") errors.push_back("side must be BUY or SELL");
        if (in.order_type != "MARKET" && in.order_type != "LIMIT" && in.order_type != "OCO") {
            errors.push_back("order_type must be MARKET, LIMIT, or OCO");
        }
        if (in.quantity <= 0 || std::isnan(in.quantity)) errors.push_back("quantity must be greater than 0");

        if (in.order_type == "LIMIT") {
            if (!in.limit_price || *in.limit_price <= 0) errors.push_back("LIMIT orders require a positive limit_price");
            if (in.stop_price) errors.push_back("LIMIT orders must not include a stop_price");
        } else if (in.order_type == "MARKET") {
            if (in.limit_price) errors.push_back("MARKET orders must not include a limit_price");
            if (in.stop_price) errors.push_back("MARKET orders must not include a stop_price");
        } else if (in.order_type == "OCO") {
            if (in.side != "SELL") errors.push_back("OCO orders are only supported on the SELL side");
            if (!in.limit_price || *in.limit_price <= 0) errors.push_back("OCO orders require a positive limit_price (take-profit leg)");
            if (!in.stop_price || *in.stop_price <= 0) errors.push_back("OCO orders require a positive stop_price (stop-loss leg)");
            if (in.limit_price && in.stop_price && *in.limit_price <= *in.stop_price) {
                errors.push_back("OCO limit_price (take-profit leg) must be above stop_price (stop-loss leg)");
            }
        }

        return errors;
    }

    void handlePlaceOrder(const InboundPacket& in, std::vector<std::string>& out) {
        auto side = parseSide(in.side);
        auto type = parseOrderType(in.order_type);

        auto errors = validatePlaceOrder(in);
        if (!errors.empty()) {
            out.push_back(orderAckToJson(in.request_id, in.order_id, 0, false, "Engine rejected order", errors));
            return;
        }

        if (*type == OrderType::OCO) {
            std::vector<ExecutionMsg> execs;
            bookFor(in.symbol).placeOco(in.order_id, in.user_id, in.wallet_id, in.symbol,
                                         in.quantity, *in.limit_price, *in.stop_price, execs);

            out.push_back(orderAckToJson(in.request_id, in.order_id, 0, true, "OCO order accepted by engine", {}));
            for (auto& e : execs) {
                e.request_id = in.request_id;
                out.push_back(executionToJson(e));
            }
            appendBookUpdate(in.symbol, out);
            return;
        }

        SpotOrder order;
        order.engine_order_id = OrderBook::allocateEngineOrderId();
        order.db_order_id = in.order_id;
        order.user_id = in.user_id;
        order.wallet_id = in.wallet_id;
        order.symbol = in.symbol;
        order.side = *side;
        order.order_type = *type;
        order.quantity = in.quantity;
        order.remaining_quantity = in.quantity;
        if (in.limit_price) { order.has_limit_price = true; order.limit_price = *in.limit_price; }
        order.sequence = order.engine_order_id;

        std::vector<ExecutionMsg> execs;
        std::string rejectReason;
        bool accepted = bookFor(in.symbol).placeOrder(order, execs, rejectReason);

        if (!accepted) {
            out.push_back(orderAckToJson(in.request_id, in.order_id, order.engine_order_id,
                                          false, "Engine rejected order", { rejectReason }));
            return;
        }

        out.push_back(orderAckToJson(in.request_id, in.order_id, order.engine_order_id,
                                      true, "Order accepted by engine", {}));
        for (auto& e : execs) {
            e.request_id = in.request_id;
            out.push_back(executionToJson(e));
        }
        if (!execs.empty() || order.order_type == OrderType::LIMIT) {
            appendBookUpdate(in.symbol, out);
        }
    }

    void handleCancelOrder(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.order_id.empty() || in.symbol.empty()) {
            out.push_back(cancelAckToJson(in.request_id, in.order_id, false, "order_id and symbol are required"));
            return;
        }
        std::string message;
        bool cancelled = bookFor(in.symbol).cancelOrder(in.order_id, message);
        out.push_back(cancelAckToJson(in.request_id, in.order_id, cancelled, message));
        if (cancelled) appendBookUpdate(in.symbol, out);
    }

    void handlePriceUpdate(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.symbol.empty() || !in.price) {
            out.push_back(errorToJson(in.request_id, "PRICE_UPDATE requires symbol and price"));
            return;
        }
        std::vector<ExecutionMsg> execs;
        bookFor(in.symbol).onPriceUpdate(*in.price, execs);

        for (auto& e : execs) {
            e.request_id = in.request_id;
            out.push_back(executionToJson(e));
        }
        appendBookUpdate(in.symbol, out);
    }
};

