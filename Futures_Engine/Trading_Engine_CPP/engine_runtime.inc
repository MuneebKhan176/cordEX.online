/* ═══════════════════════════════════════════════════════════════════════
   ENGINE — dispatches inbound packets, owns one SymbolBook per symbol
   plus the single AccountManager shared by all of them.
   ═══════════════════════════════════════════════════════════════════════ */
class Engine {
public:
    std::vector<std::string> handlePacket(const InboundPacket& in) {
        std::vector<std::string> out;
        if (in.action == "PLACE_ORDER") handlePlaceOrder(in, out);
        else if (in.action == "CANCEL_ORDER") handleCancelOrder(in, out);
        else if (in.action == "PRICE_UPDATE") handlePriceUpdate(in, out);
        else if (in.action == "MARK_PRICE_UPDATE") handleMarkPriceUpdate(in, out);
        else if (in.action == "FUNDING_TICK") handleFundingTick(in, out);
        else if (in.action == "UPDATE_TP_SL") handleUpdateTpSl(in, out);
        else if (in.action == "SYNC_WALLET") handleSyncWallet(in, out);
        else if (in.action == "SYNC_POSITION") handleSyncPosition(in, out);
        else out.push_back(errorToJson(in.request_id, "Unknown action: '" + in.action + "'"));
        return out;
    }

private:
    AccountManager accounts_;
    std::unordered_map<std::string, SymbolBook> books_;

    SymbolBook& bookFor(const std::string& symbol) {
        auto it = books_.find(symbol);
        if (it == books_.end()) it = books_.emplace(symbol, SymbolBook(symbol, accounts_)).first;
        return it->second;
    }

    void appendBookUpdate(const std::string& symbol, std::vector<std::string>& out) {
        auto tb = bookFor(symbol).topOfBook();
        std::ostringstream o;
        o << "{\"type\":\"ORDER_BOOK_UPDATE\",\"symbol\":\"" << tinyjson::esc(symbol) << "\",";
        if (tb.has_price) o << "\"last_price\":" << tinyjson::num(tb.last_price, 8) << ","; else o << "\"last_price\":null,";
        if (tb.has_bid) o << "\"best_bid\":" << tinyjson::num(tb.best_bid, 8) << ",\"best_bid_qty\":" << tinyjson::num(tb.best_bid_qty, 10) << ",";
        else o << "\"best_bid\":null,\"best_bid_qty\":0,";
        if (tb.has_ask) o << "\"best_ask\":" << tinyjson::num(tb.best_ask, 8) << ",\"best_ask_qty\":" << tinyjson::num(tb.best_ask_qty, 10) << ",";
        else o << "\"best_ask\":null,\"best_ask_qty\":0,";
        o << "\"timestamp\":" << nowMillis() << "}";
        out.push_back(o.str());
    }

    std::vector<std::string> validatePlaceOrder(const InboundPacket& in) {
        std::vector<std::string> errors;
        if (in.order_id.empty()) errors.push_back("Missing or invalid order_id");
        if (in.user_id.empty()) errors.push_back("Missing or invalid user_id");
        if (in.wallet_id.empty()) errors.push_back("Missing or invalid wallet_id");
        if (in.symbol.empty() || !isSupportedSymbol(in.symbol)) errors.push_back("Symbol is missing or not a known trading pair");
        if (in.side != "BUY" && in.side != "SELL") errors.push_back("side must be BUY or SELL");
        if (in.order_type != "MARKET" && in.order_type != "LIMIT") errors.push_back("order_type must be MARKET or LIMIT");
        if (in.quantity <= 0 || std::isnan(in.quantity)) errors.push_back("quantity must be greater than 0");
        if (in.leverage < MIN_LEVERAGE || in.leverage > MAX_LEVERAGE) errors.push_back("leverage out of supported range");
        if (in.margin_mode != "ISOLATED" && in.margin_mode != "CROSS") errors.push_back("margin_mode must be ISOLATED or CROSS");
        if (in.position_side != "LONG" && in.position_side != "SHORT") errors.push_back("position_side must be LONG or SHORT");
        if (!in.position_mode.empty() && in.position_mode != "ONE_WAY" && in.position_mode != "HEDGE") {
            errors.push_back("position_mode must be ONE_WAY or HEDGE");
        }
        if (in.order_type == "LIMIT" && (!in.limit_price || *in.limit_price <= 0)) {
            errors.push_back("LIMIT orders require a positive limit_price");
        }
        if (in.order_type == "MARKET" && in.limit_price) {
            errors.push_back("MARKET orders must not include a limit_price");
        }
        if (in.take_profit && *in.take_profit <= 0) errors.push_back("take_profit must be positive if provided");
        if (in.stop_loss && *in.stop_loss <= 0) errors.push_back("stop_loss must be positive if provided");
        return errors;
    }

    void handlePlaceOrder(const InboundPacket& in, std::vector<std::string>& out) {
        auto errors = validatePlaceOrder(in);
        if (!errors.empty()) {
            out.push_back(orderAckToJson(in.request_id, in.order_id, 0, false, "Engine rejected order", errors));
            return;
        }

        // Seed the wallet mirror the first time we see this user (RAM
        // starts empty on every restart) — see SYNC_WALLET for the
        // explicit recovery path.
        if (!accounts_.hasWallet(in.user_id)) {
            PositionMode mode = in.position_mode == "HEDGE" ? PositionMode::HEDGE : PositionMode::ONE_WAY;
            accounts_.getOrCreateWallet(in.user_id, in.wallet_id, in.wallet_balance.value_or(0.0), mode);
        }

        RestingOrder order;
        order.engine_order_id = SymbolBook::allocateEngineOrderId();
        order.db_order_id = in.order_id;
        order.user_id = in.user_id;
        order.wallet_id = in.wallet_id;
        order.symbol = in.symbol;
        order.side = *parseSide(in.side);
        order.position_side = *parsePositionSide(in.position_side);
        order.margin_mode = *parseMarginMode(in.margin_mode);
        order.position_mode = in.position_mode == "HEDGE" ? PositionMode::HEDGE : PositionMode::ONE_WAY;
        order.leverage = in.leverage;
        order.reduce_only = in.reduce_only.value_or(false);
        order.quantity = in.quantity;
        order.remaining_quantity = in.quantity;
        order.limit_price = in.limit_price.value_or(0.0);
        if (!order.reduce_only) {
            order.take_profit = in.take_profit;
            order.stop_loss = in.stop_loss;
        }

        OrderType type = *parseOrderType(in.order_type);
        std::string rejectReason;
        bool accepted = bookFor(in.symbol).placeOrder(in.request_id, order, type, out, rejectReason);

        if (!accepted) {
            out.push_back(orderAckToJson(in.request_id, in.order_id, order.engine_order_id, false,
                                          "Engine rejected order", { rejectReason }));
            return;
        }
        // ORDER_ACK goes first, so insert it at the front of what
        // placeOrder already appended (fills/position/margin lines).
        out.insert(out.begin(), orderAckToJson(in.request_id, in.order_id, order.engine_order_id, true,
                                                "Order accepted by engine", {}));
        if (type == OrderType::LIMIT || out.size() > 1) appendBookUpdate(in.symbol, out);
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
        bookFor(in.symbol).onPriceUpdate(in.request_id, *in.price, out);
        appendBookUpdate(in.symbol, out);
    }

    void handleMarkPriceUpdate(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.symbol.empty() || !in.mark_price) {
            out.push_back(errorToJson(in.request_id, "MARK_PRICE_UPDATE requires symbol and mark_price"));
            return;
        }
        accounts_.checkRisk(in.request_id, in.symbol, *in.mark_price, out);
    }

    void handleFundingTick(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.symbol.empty() || !in.funding_rate) {
            out.push_back(errorToJson(in.request_id, "FUNDING_TICK requires symbol and funding_rate"));
            return;
        }
        accounts_.applyFunding(in.request_id, in.symbol, *in.funding_rate, out);
    }

    void handleUpdateTpSl(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.user_id.empty() || in.symbol.empty() || in.position_side.empty()) {
            out.push_back(errorToJson(in.request_id, "UPDATE_TP_SL requires user_id, symbol, and position_side"));
            return;
        }
        auto side = parsePositionSide(in.position_side);
        if (!side) {
            out.push_back(errorToJson(in.request_id, "position_side must be LONG or SHORT"));
            return;
        }
        accounts_.updateTpSl(in.user_id, in.symbol, *side, in.take_profit, in.clear_take_profit,
                              in.stop_loss, in.clear_stop_loss);
        Position* p = accounts_.findPosition(in.user_id, in.symbol, *side);
        if (p) {
            double mp = accounts_.markPriceOr(in.symbol, p->entry_price);
            double upnl = AccountManager::unrealizedPnl(*p, mp);
            double maint = AccountManager::maintenanceMargin(*p, mp);
            // Mode-aware liquidation price here too.
            auto liq = accounts_.computeLiquidationPriceForPosition(*p);
            out.push_back(positionUpdateToJson(in.request_id, *p, liq.value_or(0), liq.has_value(), upnl, mp, maint));
        } else {
            out.push_back(errorToJson(in.request_id, "No open position found for that user/symbol/position_side"));
        }
    }

    void handleSyncWallet(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.user_id.empty() || in.wallet_id.empty() || !in.wallet_balance) {
            out.push_back(errorToJson(in.request_id, "SYNC_WALLET requires user_id, wallet_id, and wallet_balance"));
            return;
        }
        PositionMode mode = in.position_mode == "HEDGE" ? PositionMode::HEDGE : PositionMode::ONE_WAY;
        accounts_.syncWallet(in.user_id, in.wallet_id, *in.wallet_balance, mode);
        out.push_back(marginUpdateToJson(in.request_id, in.user_id, in.wallet_id, accounts_.recomputeMargin(in.user_id)));
    }

    void handleSyncPosition(const InboundPacket& in, std::vector<std::string>& out) {
        if (in.user_id.empty() || in.symbol.empty() || in.position_side.empty() || in.quantity <= 0 || !in.limit_price) {
            // Reuses `limit_price` on the wire as `entry_price` for this
            // action only — see futuresEngineClient.js's syncPosition().
            out.push_back(errorToJson(in.request_id, "SYNC_POSITION requires user_id, symbol, position_side, quantity, and entry_price"));
            return;
        }
        auto side = parsePositionSide(in.position_side);
        auto mm = parseMarginMode(in.margin_mode.empty() ? "ISOLATED" : in.margin_mode);
        if (!side || !mm) {
            out.push_back(errorToJson(in.request_id, "Invalid position_side or margin_mode"));
            return;
        }
        accounts_.syncPosition(in.user_id, in.wallet_id, in.symbol, *side, *mm, in.quantity,
                                *in.limit_price, in.leverage, in.take_profit, in.stop_loss);
        out.push_back(marginUpdateToJson(in.request_id, in.user_id, in.wallet_id, accounts_.recomputeMargin(in.user_id)));
    }
};

/* ═══════════════════════════════════════════════════════════════════════
   TCP CONNECTION HANDLING — identical shape to trade_engine.cpp
   ═══════════════════════════════════════════════════════════════════════ */
void handleConnection(tcp::socket socket, Engine& engine) {
    std::cout << "Node.js connected (shared connection): " << socket.remote_endpoint() << "\n";
    asio::streambuf buffer;

    while (true) {
        asio::error_code ec;
        asio::read_until(socket, buffer, '\n', ec);
        if (ec) {
            std::cout << "Connection closed by Node (" << ec.message() << ")\n\n";
            break;
        }

        std::istream is(&buffer);
        std::string line;
        std::getline(is, line);
        if (line.empty()) continue;

        std::cout << "Received: " << line << "\n";

        try {
            InboundPacket packet = parseInbound(line);
            std::vector<std::string> replies = engine.handlePacket(packet);

            std::ostringstream batch;
            for (auto& r : replies) batch << r << "\n";
            std::string outBytes = batch.str();
            if (!outBytes.empty()) asio::write(socket, asio::buffer(outBytes));

            std::cout << "-> sent " << replies.size() << " reply line(s)\n\n";
        } catch (std::exception& msgEx) {
            std::cerr << "Failed to process message: " << msgEx.what() << "\n\n";
        }
    }
}

int main() {
    try {
        asio::io_context io;
        tcp::acceptor acceptor(io, tcp::endpoint(tcp::v4(), 9001)); // spot engine uses 9000
        Engine engine;

        std::cout << "=====================================\n";
        std::cout << " CryptoTrade Futures Trading Engine Started\n";
        std::cout << " Listening on port 9001...\n";
        std::cout << " Expecting one shared connection from Node.\n";
        std::cout << "=====================================\n\n";

        while (true) {
            tcp::socket socket(io);
            acceptor.accept(socket);
            handleConnection(std::move(socket), engine);
        }
    } catch (std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << std::endl;
    }
    return 0;
}