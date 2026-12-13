/* ═══════════════════════════════════════════════════════════════════════
   INBOUND PACKET PARSING

   NOTE: order_id / user_id / wallet_id are parsed as strings now
   (getString), not getInt — MySQL ids are app-generated prefixed
   strings ("UID-...", "FT-...", "FTO-...", etc.), not AUTO_INCREMENT
   ints. Previously these were parsed with getInt, which silently
   returned 0 for any non-numeric id (std::stod threw, was caught, and
   fell back to nullopt) — that 0 then failed every "<= 0" validation
   check downstream, which is what produced "SYNC_WALLET requires
   user_id, wallet_id, and wallet_balance" and "Engine rejected order"
   even though Node was sending everything correctly.
   ═══════════════════════════════════════════════════════════════════════ */
struct InboundPacket {
    std::string request_id;
    std::string action;
    std::string order_id;
    std::string user_id;
    std::string wallet_id;
    std::string symbol;
    std::string side;
    std::string order_type;
    double quantity = 0;
    std::optional<double> limit_price;
    int leverage = 1;
    std::string margin_mode;
    std::string position_side;
    std::string position_mode;
    std::optional<bool> reduce_only;
    std::optional<double> take_profit;
    std::optional<double> stop_loss;
    std::optional<double> wallet_balance;
    std::optional<double> price;       // PRICE_UPDATE
    std::optional<double> mark_price;  // MARK_PRICE_UPDATE
    std::optional<double> funding_rate; // FUNDING_TICK
    bool clear_take_profit = false;
    bool clear_stop_loss = false;
};

InboundPacket parseInbound(const std::string& json) {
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
    if (auto v = tinyjson::getInt(json, "leverage")) p.leverage = static_cast<int>(*v);
    if (auto v = tinyjson::getString(json, "margin_mode")) p.margin_mode = *v;
    if (auto v = tinyjson::getString(json, "position_side")) p.position_side = *v;
    if (auto v = tinyjson::getString(json, "position_mode")) p.position_mode = *v;
    p.reduce_only = tinyjson::getBool(json, "reduce_only");
    p.take_profit = tinyjson::getNumber(json, "take_profit");
    p.stop_loss = tinyjson::getNumber(json, "stop_loss");
    p.wallet_balance = tinyjson::getNumber(json, "wallet_balance");
    p.price = tinyjson::getNumber(json, "price");
    p.mark_price = tinyjson::getNumber(json, "mark_price");
    p.funding_rate = tinyjson::getNumber(json, "funding_rate");
    // "field present as explicit null" -> treat as clear. Our tinyjson
    // getNumber already returns nullopt for a literal null, so distinguish
    // "absent" vs "present-but-null" by checking raw presence separately.
    if (tinyjson::extractRaw(json, "take_profit").has_value() && !p.take_profit.has_value()) p.clear_take_profit = true;
    if (tinyjson::extractRaw(json, "stop_loss").has_value() && !p.stop_loss.has_value()) p.clear_stop_loss = true;
    return p;
}

