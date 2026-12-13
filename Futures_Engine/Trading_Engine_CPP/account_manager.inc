/* ═══════════════════════════════════════════════════════════════════════
   ACCOUNT MANAGER — Position Engine + Margin Engine + PnL Engine +
   Risk/Liquidation Engine + Funding Engine.
   Kept as one class because every one of those computations reads and
   writes the same two maps (wallets_, positions_); splitting them into
   separate classes would just mean passing both maps around everywhere.
   The public methods below are grouped by which "engine" they represent.
   ═══════════════════════════════════════════════════════════════════════ */
class AccountManager {
public:
    static std::string keyFor(const std::string& user_id, const std::string& symbol, PositionSide side) {
        return user_id + ":" + symbol + ":" + positionSideToStr(side);
    }

    WalletMirror& getOrCreateWallet(const std::string& user_id, const std::string& wallet_id,
                                     double wallet_balance_hint, PositionMode mode_hint) {
        auto it = wallets_.find(user_id);
        if (it != wallets_.end()) return it->second;
        WalletMirror w;
        w.user_id = user_id;
        w.wallet_id = wallet_id;
        w.wallet_balance = wallet_balance_hint;
        w.position_mode = mode_hint;
        w.known = true;
        return wallets_.emplace(user_id, w).first->second;
    }

    bool hasWallet(const std::string& user_id) const { return wallets_.find(user_id) != wallets_.end(); }

    void syncWallet(const std::string& user_id, const std::string& wallet_id, double wallet_balance, PositionMode mode) {
        WalletMirror w;
        w.user_id = user_id;
        w.wallet_id = wallet_id;
        w.wallet_balance = wallet_balance;
        w.position_mode = mode;
        w.known = true;
        wallets_[user_id] = w;
    }

    void syncPosition(const std::string& user_id, const std::string& wallet_id, const std::string& symbol,
                       PositionSide side, MarginMode marginMode, double quantity, double entry_price,
                       int leverage, std::optional<double> tp, std::optional<double> sl) {
        Position p;
        p.position_key = keyFor(user_id, symbol, side);
        p.user_id = user_id;
        p.wallet_id = wallet_id;
        p.symbol = symbol;
        p.side = side;
        p.margin_mode = marginMode;
        p.quantity = quantity;
        p.entry_price = entry_price;
        p.leverage = leverage;
        p.initial_margin = (quantity * entry_price) / std::max(1, leverage);
        if (tp) { p.has_take_profit = true; p.take_profit = *tp; }
        if (sl) { p.has_stop_loss = true; p.stop_loss = *sl; }
        p.status = PositionStatus::OPEN;
        positions_[p.position_key] = p;
    }

    void setMarkPrice(const std::string& symbol, double price) { markPrices_[symbol] = price; }

    double markPriceOr(const std::string& symbol, double fallback) const {
        auto it = markPrices_.find(symbol);
        return it == markPrices_.end() ? fallback : it->second;
    }

    Position* findPosition(const std::string& user_id, const std::string& symbol, PositionSide side) {
        auto it = positions_.find(keyFor(user_id, symbol, side));
        if (it == positions_.end() || it->second.status != PositionStatus::OPEN) return nullptr;
        return &it->second;
    }

    /* ── PnL Engine ────────────────────────────────────────────────── */
    static double unrealizedPnl(const Position& p, double markPrice) {
        return p.side == PositionSide::LONG
            ? (markPrice - p.entry_price) * p.quantity
            : (p.entry_price - markPrice) * p.quantity;
    }

    static double maintenanceMargin(const Position& p, double markPrice) {
        double notional = p.quantity * markPrice;
        return notional * maintenanceMarginRate(notional);
    }

    // Simplified liquidation-price formula (ignores funding accrued since
    // entry and folds fees into the maintenance-margin rate). For
    // ISOLATED only — a CROSS position's liquidation price depends on
    // the rest of the user's book/wallet, which this static function has
    // no access to. Use computeLiquidationPriceForPosition() below for
    // the mode-aware version; this one remains as its ISOLATED building
    // block (and for any caller that's already confirmed ISOLATED).
    static std::optional<double> computeLiquidationPrice(const Position& p) {
        if (p.margin_mode != MarginMode::ISOLATED || p.quantity <= 0) return std::nullopt;
        double mmr = maintenanceMarginRate(p.quantity * p.entry_price);
        double marginRatioPerUnit = p.initial_margin / p.quantity; // ~ entry_price / leverage
        if (p.side == PositionSide::LONG) {
            return p.entry_price - marginRatioPerUnit + p.entry_price * mmr;
        } else {
            return p.entry_price + marginRatioPerUnit - p.entry_price * mmr;
        }
    }

    // Mode-aware liquidation price. For ISOLATED, delegates to the
    // formula above unchanged. For CROSS, solves for the mark price of
    // THIS symbol at which the user's total CROSS equity (wallet_balance
    // + unrealized PnL across all their CROSS positions) would equal
    // their total CROSS maintenance margin, holding every other CROSS
    // position's mark price fixed at its current value. That's the same
    // simplification real "isolated view" cross-liquidation estimates
    // make — it's an estimate for display, not the literal trigger
    // condition; checkCrossLiquidations() below is what actually decides
    // liquidation, evaluated fresh each tick against the true
    // multi-symbol state.
    std::optional<double> computeLiquidationPriceForPosition(const Position& p) {
        if (p.quantity <= 0) return std::nullopt;
        if (p.margin_mode == MarginMode::ISOLATED) return computeLiquidationPrice(p);

        auto wIt = wallets_.find(p.user_id);
        if (wIt == wallets_.end()) return std::nullopt;

        double otherEquity = wIt->second.wallet_balance;
        double otherMaint = 0.0;
        for (auto& kv : positions_) {
            const Position& other = kv.second;
            if (other.user_id != p.user_id || other.status != PositionStatus::OPEN ||
                other.margin_mode != MarginMode::CROSS || other.position_key == p.position_key) {
                continue;
            }
            double mp = markPriceOr(other.symbol, other.entry_price);
            otherEquity += unrealizedPnl(other, mp);
            otherMaint += maintenanceMargin(other, mp);
        }

        double mmr = maintenanceMarginRate(p.quantity * p.entry_price);
        double mp;
        if (p.side == PositionSide::LONG) {
            // Solve: otherEquity + (mp - entry)*qty == otherMaint + qty*mp*mmr
            double denom = p.quantity * (1.0 - mmr);
            if (denom <= 0) return std::nullopt;
            mp = (otherMaint - otherEquity + p.quantity * p.entry_price) / denom;
        } else {
            // Solve: otherEquity + (entry - mp)*qty == otherMaint + qty*mp*mmr
            double denom = p.quantity * (1.0 + mmr);
            if (denom <= 0) return std::nullopt;
            mp = (otherEquity + p.quantity * p.entry_price - otherMaint) / denom;
        }
        if (mp < 0) return std::nullopt; // account already unhealthy independent of this position
        return mp;
    }

    /* ── Margin Engine ─────────────────────────────────────────────── */
    MarginSnapshot recomputeMargin(const std::string& user_id) {
        MarginSnapshot snap;
        auto wIt = wallets_.find(user_id);
        if (wIt == wallets_.end()) return snap;
        WalletMirror& w = wIt->second;

        double sumInitialMargin = 0;
        double sumUnrealizedCross = 0;
        for (auto& kv : positions_) {
            Position& p = kv.second;
            if (p.user_id != user_id || p.status != PositionStatus::OPEN) continue;
            double mp = markPriceOr(p.symbol, p.entry_price);
            sumInitialMargin += p.initial_margin;
            if (p.margin_mode == MarginMode::CROSS) {
                sumUnrealizedCross += unrealizedPnl(p, mp);
            }
        }

        double equity = w.wallet_balance + sumUnrealizedCross;
        double used = sumInitialMargin;
        double available = equity - used;
        if (available < 0) available = 0;

        w.wallet_balance = w.wallet_balance; // unchanged here — only mutated by realize/funding/liquidation
        snap.wallet_balance = w.wallet_balance;
        snap.used_margin = used;
        snap.available_margin = available;
        return snap;
    }

    /* ── Position Engine ───────────────────────────────────────────── */
    // Result of applying one fill. `filled` may be less than requested
    // (reduce-only clamped to available position size, or nothing to
    // reduce at all) — caller decides how to report the shortfall.
    struct FillLeg {
        PositionAction action;
        double filled_qty;
        double fill_price;
        double realized_pnl;
        Position position_after; // snapshot for POSITION_UPDATE
        bool position_still_open;
    };

    struct FillResult {
        std::vector<FillLeg> legs; // usually 1, up to 2 for a one-way reversal (close opposite + open new)
        double total_filled = 0;
    };

    FillResult applyFill(const std::string& user_id, const std::string& wallet_id, const std::string& symbol,
                          PositionSide targetSide, MarginMode marginMode, int leverage,
                          bool reduceOnly, PositionMode mode, double qty, double price,
                          std::optional<double> take_profit, std::optional<double> stop_loss) {
        FillResult result;
        getOrCreateWallet(user_id, wallet_id, 0.0, mode); // no-op if already known

        if (reduceOnly) {
            auto leg = closeAgainst(user_id, wallet_id, symbol, targetSide, qty, price, TriggerType::NONE);
            if (leg) { result.legs.push_back(*leg); result.total_filled += leg->filled_qty; }
            return result;
        }

        PositionSide opposite = (targetSide == PositionSide::LONG) ? PositionSide::SHORT : PositionSide::LONG;

        if (mode == PositionMode::ONE_WAY) {
            Position* oppPos = findPosition(user_id, symbol, opposite);
            double oppQty = oppPos ? oppPos->quantity : 0;
            if (oppQty > 1e-12) {
                double closeQty = std::min(qty, oppQty);
                auto closeLeg = closeAgainst(user_id, wallet_id, symbol, opposite, closeQty, price, TriggerType::NONE);
                if (closeLeg) {
                    closeLeg->action = (closeQty >= oppQty - 1e-12) ? PositionAction::REVERSE : PositionAction::DECREASE;
                    result.legs.push_back(*closeLeg);
                    result.total_filled += closeLeg->filled_qty;
                }
                double remainder = qty - closeQty;
                if (remainder > 1e-12) {
                    auto openLeg = openOrIncrease(user_id, wallet_id, symbol, targetSide, marginMode,
                                                   leverage, remainder, price, take_profit, stop_loss);
                    result.legs.push_back(openLeg);
                    result.total_filled += openLeg.filled_qty;
                }
                return result;
            }
        }

        auto openLeg = openOrIncrease(user_id, wallet_id, symbol, targetSide, marginMode,
                                       leverage, qty, price, take_profit, stop_loss);
        result.legs.push_back(openLeg);
        result.total_filled += openLeg.filled_qty;
        return result;
    }

    void updateTpSl(const std::string& user_id, const std::string& symbol, PositionSide side,
                     std::optional<double> tp, bool clearTp,
                     std::optional<double> sl, bool clearSl) {
        Position* p = findPosition(user_id, symbol, side);
        if (!p) return;
        if (clearTp) { p->has_take_profit = false; }
        else if (tp) { p->has_take_profit = true; p->take_profit = *tp; }
        if (clearSl) { p->has_stop_loss = false; }
        else if (sl) { p->has_stop_loss = true; p->stop_loss = *sl; }
    }

    /* ── Risk Engine / Liquidation Engine ────────────────────────────
       Called on every MARK_PRICE_UPDATE for `symbol`. Appends
       LIQUIDATION / EXECUTION / POSITION_UPDATE / MARGIN_UPDATE lines
       for anything it liquidates, plus TP/SL triggers it fires, plus a
       routine POSITION_UPDATE/MARGIN_UPDATE for every other open
       position on this symbol, so mark price / uPnL / margin /
       liquidation price stay live on ticks where nothing triggers. */
    void checkRisk(const std::string& request_id, const std::string& symbol, double markPrice,
                    std::vector<std::string>& out) {
        setMarkPrice(symbol, markPrice);

        // Tracks which position_keys already got a POSITION_UPDATE /
        // MARGIN_UPDATE this tick (via TP/SL or liquidation), so the
        // routine pass at the end doesn't double-send for them.
        std::set<std::string> alreadyEmitted;

        // 1) TP/SL triggers (evaluated before liquidation — closing on a
        //    TP/SL is the user's own instruction and should win if both
        //    would fire on the same tick).
        for (auto& kv : positions_) {
            Position& p = kv.second;
            if (p.symbol != symbol || p.status != PositionStatus::OPEN) continue;
            TriggerType fired = TriggerType::NONE;
            if (p.has_take_profit) {
                bool hit = (p.side == PositionSide::LONG) ? (markPrice >= p.take_profit)
                                                            : (markPrice <= p.take_profit);
                if (hit) fired = TriggerType::TAKE_PROFIT;
            }
            if (fired == TriggerType::NONE && p.has_stop_loss) {
                bool hit = (p.side == PositionSide::LONG) ? (markPrice <= p.stop_loss)
                                                            : (markPrice >= p.stop_loss);
                if (hit) fired = TriggerType::STOP_LOSS;
            }
            if (fired == TriggerType::NONE) continue;

            std::string user_id = p.user_id;
            std::string sym = p.symbol;
            PositionSide side = p.side;
            double qty = p.quantity;
            auto leg = closeAgainst(user_id, p.wallet_id, sym, side, qty, markPrice, fired);
            if (!leg) continue;

            ExecutionMsg ex;
            ex.request_id = request_id;
            ex.db_order_id = ""; // not tied to a specific Node order row — TP/SL fires from the position
            ex.user_id = user_id;
            ex.wallet_id = leg->position_after.wallet_id;
            ex.symbol = sym;
            ex.side = (side == PositionSide::LONG) ? Side::SELL : Side::BUY;
            ex.order_type = OrderType::MARKET;
            ex.position_side = side;
            ex.position_action = PositionAction::CLOSE;
            ex.fill_quantity = leg->filled_qty;
            ex.fill_price = markPrice;
            ex.remaining_quantity = 0;
            ex.status = OrderStatus::FILLED;
            ex.realized_pnl = leg->realized_pnl;
            ex.trigger = fired;
            ex.margin_mode = leg->position_after.margin_mode;
            ex.leverage = leg->position_after.leverage;                 // FIX (bug #1)
            ex.initial_margin = leg->position_after.initial_margin;     // FIX (bug #2)
            out.push_back(executionToJson(ex));
            emitPositionAndMargin(request_id, leg->position_after, leg->position_still_open, out);
            alreadyEmitted.insert(leg->position_after.position_key);
        }

        // 2) Liquidation checks — ISOLATED positions individually, CROSS
        //    accounts in aggregate. See file header for the simplifications.
        checkIsolatedLiquidations(request_id, symbol, markPrice, out, alreadyEmitted);
        checkCrossLiquidations(request_id, symbol, markPrice, out, alreadyEmitted);

        // 3) Routine push for every open position on this symbol that
        //    wasn't already reported above. This is the fix for "not
        //    showing any changes in current positions": previously a
        //    normal tick where nothing triggered emitted nothing at all,
        //    so mark price / uPnL / margin / liquidation price all
        //    looked frozen between triggers.
        for (auto& kv : positions_) {
            Position& p = kv.second;
            if (p.symbol != symbol || p.status != PositionStatus::OPEN) continue;
            if (alreadyEmitted.count(p.position_key)) continue;
            emitPositionAndMargin(request_id, p, true, out);
        }
    }

    /* ── Funding Engine ──────────────────────────────────────────────
       payment = notional * rate. LONG pays when rate > 0 (debit),
       SHORT receives when rate > 0 (credit); signs flip when rate < 0. */
    void applyFunding(const std::string& request_id, const std::string& symbol,
                       double fundingRate, std::vector<std::string>& out) {
        double mp = markPriceOr(symbol, 0);
        for (auto& kv : positions_) {
            Position& p = kv.second;
            if (p.symbol != symbol || p.status != PositionStatus::OPEN) continue;
            double markPrice = mp > 0 ? mp : p.entry_price;
            double notional = p.quantity * markPrice;
            double signedFee = (p.side == PositionSide::LONG ? 1.0 : -1.0) * notional * fundingRate;

            auto wIt = wallets_.find(p.user_id);
            if (wIt == wallets_.end()) continue;
            wIt->second.wallet_balance -= signedFee;

            out.push_back(fundingAppliedToJson(request_id, p, fundingRate, signedFee, markPrice));
            out.push_back(marginUpdateToJson(request_id, p.user_id, p.wallet_id, recomputeMargin(p.user_id)));
        }
    }

private:
    std::unordered_map<std::string, WalletMirror> wallets_;
    std::unordered_map<std::string, Position> positions_; // key = keyFor(...)
    std::unordered_map<std::string, double> markPrices_;

    FillLeg openOrIncrease(const std::string& user_id, const std::string& wallet_id, const std::string& symbol,
                            PositionSide side, MarginMode marginMode, int leverage, double qty,
                            double price, std::optional<double> tp, std::optional<double> sl) {
        std::string key = keyFor(user_id, symbol, side);
        Position& p = positions_[key]; // creates a zeroed Position if new
        bool isNew = (p.quantity <= 0);
        if (isNew) {
            p.position_key = key;
            p.user_id = user_id;
            p.wallet_id = wallet_id;
            p.symbol = symbol;
            p.side = side;
            p.leverage = std::max(1, leverage);
            p.quantity = 0;
            p.entry_price = 0;
            p.initial_margin = 0;
            p.status = PositionStatus::OPEN;
        }

        // Resync margin_mode on EVERY fill, not just the first one.
        // Previously this line lived inside `if (isNew)` above, so a DCA
        // fill made with a different mode selected on the order ticket
        // silently left the position on its original mode — the ticket
        // said CROSS, the position was secretly still ISOLATED, and
        // ISOLATED's tighter per-position cushion is what produced
        // "liquidating before it should" from a CROSS mindset.
        p.margin_mode = marginMode;

        double newQty = p.quantity + qty;
        p.entry_price = (p.quantity * p.entry_price + qty * price) / newQty;
        p.quantity = newQty;
        p.initial_margin += (qty * price) / std::max(1, p.leverage);
        if (tp) { p.has_take_profit = true; p.take_profit = *tp; }
        if (sl) { p.has_stop_loss = true; p.stop_loss = *sl; }

        FillLeg leg;
        leg.action = isNew ? PositionAction::OPEN : PositionAction::INCREASE;
        leg.filled_qty = qty;
        leg.fill_price = price;
        leg.realized_pnl = 0;
        leg.position_after = p;
        leg.position_still_open = true;
        return leg;
    }

    // Closes up to `qty` of the named slot. Returns nullopt if there is
    // nothing open on that slot (nothing to reduce). Clamps qty to the
    // slot's current size — a reduce-only fill can never exceed it.
    std::optional<FillLeg> closeAgainst(const std::string& user_id, const std::string& wallet_id, const std::string& symbol,
                                         PositionSide side, double qty, double price, TriggerType trigger) {
        std::string key = keyFor(user_id, symbol, side);
        auto it = positions_.find(key);
        if (it == positions_.end() || it->second.status != PositionStatus::OPEN || it->second.quantity <= 1e-12) {
            return std::nullopt;
        }
        Position& p = it->second;
        double filled = std::min(qty, p.quantity);
        double rawPnl = (p.side == PositionSide::LONG)
            ? (price - p.entry_price) * filled
            : (p.entry_price - price) * filled;
        double fee = filled * price * TAKER_FEE_RATE;

        double marginPortion = (p.quantity > 0) ? p.initial_margin * (filled / p.quantity) : 0;
        // Isolated positions can't drag the wallet below zero from their
        // own loss — cap the realized loss at what was allocated to them.
        double realized = rawPnl - fee;
        if (p.margin_mode == MarginMode::ISOLATED && realized < -marginPortion) {
            realized = -marginPortion;
        }

        p.quantity -= filled;
        p.initial_margin -= marginPortion;
        bool stillOpen = p.quantity > 1e-9;
        if (!stillOpen) {
            p.quantity = 0;
            p.initial_margin = 0;
            p.status = PositionStatus::CLOSED;
        }

        auto wIt = wallets_.find(user_id);
        if (wIt != wallets_.end()) wIt->second.wallet_balance += realized;

        FillLeg leg;
        leg.action = stillOpen ? PositionAction::DECREASE : PositionAction::CLOSE;
        leg.filled_qty = filled;
        leg.fill_price = price;
        leg.realized_pnl = realized;
        leg.position_after = p;
        leg.position_still_open = stillOpen;
        return leg;
    }

    void emitPositionAndMargin(const std::string& request_id, const Position& p, bool stillOpen,
                                std::vector<std::string>& out) {
        double mp = markPriceOr(p.symbol, p.entry_price);
        double upnl = stillOpen ? unrealizedPnl(p, mp) : 0;
        double maint = stillOpen ? maintenanceMargin(p, mp) : 0;
        // Mode-aware liquidation price instead of the ISOLATED-only
        // static helper, so CROSS positions get a real (estimated)
        // liquidation price instead of always null.
        auto liq = stillOpen ? computeLiquidationPriceForPosition(p) : std::nullopt;
        out.push_back(positionUpdateToJson(request_id, p, liq.value_or(0), liq.has_value(), upnl, mp, maint));
        out.push_back(marginUpdateToJson(request_id, p.user_id, p.wallet_id, recomputeMargin(p.user_id)));
    }

    void checkIsolatedLiquidations(const std::string& request_id, const std::string& symbol,
                                    double markPrice, std::vector<std::string>& out,
                                    std::set<std::string>& alreadyEmitted) {
        // Collect keys first — liquidating can erase/shrink map entries
        // and we don't want to invalidate the iterator we're walking.
        std::vector<std::string> keys;
        for (auto& kv : positions_) {
            if (kv.second.symbol == symbol && kv.second.status == PositionStatus::OPEN &&
                kv.second.margin_mode == MarginMode::ISOLATED) {
                keys.push_back(kv.first);
            }
        }
        for (auto& key : keys) {
            auto it = positions_.find(key);
            if (it == positions_.end() || it->second.status != PositionStatus::OPEN) continue;
            liquidateIsolatedIfUnhealthy(request_id, it->second, markPrice, out, alreadyEmitted);
        }
    }

    // Isolated margin balance = initial_margin + unrealized PnL. If that
    // drops to/below maintenance margin, liquidate. Tries a 50% partial
    // liquidation first (real exchanges do this in slices); if the
    // position is still unhealthy afterward, finishes it off.
    void liquidateIsolatedIfUnhealthy(const std::string& request_id, Position& p, double markPrice,
                                       std::vector<std::string>& out,
                                       std::set<std::string>& alreadyEmitted) {
        double upnl = unrealizedPnl(p, markPrice);
        double maint = maintenanceMargin(p, markPrice);
        double marginBalance = p.initial_margin + upnl;
        if (marginBalance > maint) return; // healthy

        double originalQty = p.quantity;
        double partialQty = originalQty * 0.5;
        bool didPartial = false;

        if (partialQty > 1e-9) {
            auto leg = closeAgainst(p.user_id, p.wallet_id, p.symbol, p.side, partialQty, markPrice, TriggerType::LIQUIDATION);
            if (leg) {
                out.push_back(liquidationToJson(request_id, leg->position_after, leg->filled_qty,
                                                 leg->position_after.quantity, markPrice, markPrice,
                                                 leg->realized_pnl, true));
                emitPositionAndMargin(request_id, leg->position_after, leg->position_still_open, out);
                alreadyEmitted.insert(leg->position_after.position_key);
                didPartial = leg->position_still_open;
            }
        }

        if (!didPartial) return; // fully closed by the "partial" (it was <= remaining), nothing more to do

        // Re-check health after the partial; if still unhealthy, finish it.
        auto it2 = positions_.find(p.position_key);
        if (it2 == positions_.end() || it2->second.status != PositionStatus::OPEN) return;
        Position& p2 = it2->second;
        double upnl2 = unrealizedPnl(p2, markPrice);
        double maint2 = maintenanceMargin(p2, markPrice);
        if (p2.initial_margin + upnl2 > maint2) return; // partial brought it back to health

        auto leg2 = closeAgainst(p2.user_id, p2.wallet_id, p2.symbol, p2.side, p2.quantity, markPrice, TriggerType::LIQUIDATION);
        if (leg2) {
            out.push_back(liquidationToJson(request_id, leg2->position_after, leg2->filled_qty, 0,
                                             markPrice, markPrice, leg2->realized_pnl, false));
            emitPositionAndMargin(request_id, leg2->position_after, leg2->position_still_open, out);
            alreadyEmitted.insert(leg2->position_after.position_key);
        }
    }

    // Account-level: equity (wallet_balance + unrealized PnL of CROSS
    // positions) vs total maintenance margin of CROSS positions. If
    // unhealthy, liquidate whole CROSS positions one at a time (largest
    // maintenance requirement first) until healthy or out of positions.
    void checkCrossLiquidations(const std::string& request_id, const std::string& symbol,
                                 double markPrice, std::vector<std::string>& out,
                                 std::set<std::string>& alreadyEmitted) {
        // Only users with an open CROSS position on this symbol are
        // candidates; a symbol-level mark price tick can only threaten
        // accounts holding that symbol (their other CROSS positions'
        // health hasn't changed on this tick).
        std::vector<std::string> affectedUsers;
        for (auto& kv : positions_) {
            if (kv.second.symbol == symbol && kv.second.status == PositionStatus::OPEN &&
                kv.second.margin_mode == MarginMode::CROSS) {
                affectedUsers.push_back(kv.second.user_id);
            }
        }
        std::sort(affectedUsers.begin(), affectedUsers.end());
        affectedUsers.erase(std::unique(affectedUsers.begin(), affectedUsers.end()), affectedUsers.end());

        for (const std::string& user_id : affectedUsers) {
            for (int guard = 0; guard < 50; guard++) { // bounded loop, never truly infinite
                double equity = 0, totalMaint = 0;
                std::vector<std::pair<double, std::string>> crossPositions; // (maintenance, key), largest first
                auto wIt = wallets_.find(user_id);
                if (wIt == wallets_.end()) break;
                equity = wIt->second.wallet_balance;

                for (auto& kv : positions_) {
                    Position& p = kv.second;
                    if (p.user_id != user_id || p.status != PositionStatus::OPEN || p.margin_mode != MarginMode::CROSS) continue;
                    double mp = markPriceOr(p.symbol, p.entry_price);
                    equity += unrealizedPnl(p, mp);
                    double maint = maintenanceMargin(p, mp);
                    totalMaint += maint;
                    crossPositions.push_back({ maint, kv.first });
                }
                if (crossPositions.empty() || equity > totalMaint) break; // healthy or nothing left

                std::sort(crossPositions.begin(), crossPositions.end(),
                          [](auto& a, auto& b) { return a.first > b.first; });
                auto worstIt = positions_.find(crossPositions.front().second);
                if (worstIt == positions_.end()) break;
                Position& worst = worstIt->second;
                double mp = markPriceOr(worst.symbol, worst.entry_price);

                auto leg = closeAgainst(worst.user_id, worst.wallet_id, worst.symbol, worst.side,
                                         worst.quantity, mp, TriggerType::LIQUIDATION);
                if (!leg) break;
                out.push_back(liquidationToJson(request_id, leg->position_after, leg->filled_qty, 0,
                                                 mp, mp, leg->realized_pnl, false));
                emitPositionAndMargin(request_id, leg->position_after, leg->position_still_open, out);
                alreadyEmitted.insert(leg->position_after.position_key);
            }
        }
    }
};

