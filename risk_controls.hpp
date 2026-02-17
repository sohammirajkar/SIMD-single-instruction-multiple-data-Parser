#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>

struct OrderIntent {
    uint32_t symbol_id = 0;
    bool is_buy = true;
    int64_t price = 0;      // scaled by 1e8
    int64_t quantity = 0;
    int64_t current_position = 0;
};

struct RiskLimits {
    int64_t max_order_qty = 10000;
    int64_t max_order_notional = 5'000'000LL * 100000000LL;   // $5mm
    int64_t max_abs_position = 25000;
    int64_t max_abs_notional_position = 20'000'000LL * 100000000LL; // $20mm
    int64_t max_spread_bps = 250; // market-data quality gate
};

struct RiskDecision {
    bool allowed = true;
    const char* reason = "ok";
};

class PreTradeRiskEngine {
public:
    void setGlobalLimits(const RiskLimits& lim) { limits_ = lim; }

    void setSymbolMaxQty(uint32_t symbol_id, int64_t max_qty) {
        per_symbol_qty_[symbol_id] = max_qty;
    }

    RiskDecision evaluate(const OrderIntent& o) const {
        if (o.symbol_id == 0 || o.quantity <= 0 || o.price <= 0) {
            return {false, "invalid_order"};
        }

        const int64_t max_qty = getSymbolMaxQty(o.symbol_id);
        if (o.quantity > max_qty) {
            return {false, "max_order_qty"};
        }

        const int64_t order_notional = o.quantity * o.price;
        if (order_notional > limits_.max_order_notional) {
            return {false, "max_order_notional"};
        }

        const int64_t next_pos = o.current_position + (o.is_buy ? o.quantity : -o.quantity);
        if (next_pos > limits_.max_abs_position || next_pos < -limits_.max_abs_position) {
            return {false, "max_abs_position"};
        }

        const int64_t abs_notional_pos = (next_pos >= 0 ? next_pos : -next_pos) * o.price;
        if (abs_notional_pos > limits_.max_abs_notional_position) {
            return {false, "max_abs_notional_position"};
        }

        return {true, "ok"};
    }

    RiskDecision evaluateMarketDataQuality(int64_t spread_bps) const {
        if (spread_bps < 0) return {false, "invalid_spread"};
        if (spread_bps > limits_.max_spread_bps) {
            return {false, "spread_guardrail"};
        }
        return {true, "ok"};
    }

private:
    int64_t getSymbolMaxQty(uint32_t symbol_id) const {
        auto it = per_symbol_qty_.find(symbol_id);
        if (it == per_symbol_qty_.end()) return limits_.max_order_qty;
        return it->second;
    }

    RiskLimits limits_{};
    std::unordered_map<uint32_t, int64_t> per_symbol_qty_{};
};
