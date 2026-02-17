#pragma once

#include "message_types.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <unordered_map>

struct TopOfBook {
    int64_t bid_price = PRICE_NULL;
    int64_t bid_qty = 0;
    int64_t ask_price = PRICE_NULL;
    int64_t ask_qty = 0;

    bool hasBid() const { return bid_price != PRICE_NULL; }
    bool hasAsk() const { return ask_price != PRICE_NULL; }

    int64_t spread() const {
        if (!hasBid() || !hasAsk()) return PRICE_NULL;
        return ask_price - bid_price;
    }

    int64_t mid() const {
        if (!hasBid() || !hasAsk()) return PRICE_NULL;
        return (ask_price + bid_price) / 2;
    }

    double imbalance() const {
        if (bid_qty <= 0 && ask_qty <= 0) return 0.0;
        return static_cast<double>(bid_qty - ask_qty) /
               static_cast<double>(bid_qty + ask_qty);
    }
};

class OrderBook {
public:
    void clear() {
        books_.clear();
        orders_.clear();
    }

    void clearSymbol(uint32_t symbol_id) {
        books_.erase(symbol_id);

        for (auto it = orders_.begin(); it != orders_.end(); ) {
            if (it->second.symbol_id == symbol_id) {
                it = orders_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void onAdd(const AddOrderMsg& msg) {
        if (msg.order_id == 0 || msg.symbol_id == 0) return;
        if (msg.price == PRICE_NULL || msg.quantity <= 0) return;
        if (msg.side != Side::BID && msg.side != Side::ASK) return;

        auto old_it = orders_.find(msg.order_id);
        if (old_it != orders_.end()) {
            removeOrder(old_it->first, old_it->second);
            orders_.erase(old_it);
        }

        OrderState st;
        st.symbol_id = msg.symbol_id;
        st.side = msg.side;
        st.price = msg.price;
        st.qty = msg.quantity;
        orders_[msg.order_id] = st;

        auto& book = books_[msg.symbol_id];
        addLevel(book, st.side, st.price, st.qty);
    }

    void onModify(const ModifyOrderMsg& msg) {
        auto it = orders_.find(msg.order_id);
        if (it == orders_.end()) return;

        OrderState prev = it->second;
        removeOrder(msg.order_id, prev);

        OrderState next = prev;
        if (msg.new_price != PRICE_NULL) next.price = msg.new_price;
        if (msg.new_qty > 0 && msg.new_qty != QUANTITY_NULL) next.qty = msg.new_qty;
        if (msg.side == Side::BID || msg.side == Side::ASK) next.side = msg.side;
        if (msg.symbol_id != 0) next.symbol_id = msg.symbol_id;

        if (next.qty <= 0 || next.price == PRICE_NULL) {
            orders_.erase(it);
            return;
        }

        const uint64_t final_order_id =
            (msg.new_order_id != 0 && msg.new_order_id != msg.order_id)
                ? msg.new_order_id
                : msg.order_id;

        if (final_order_id != msg.order_id) {
            orders_.erase(it);
            orders_[final_order_id] = next;
        } else {
            it->second = next;
        }

        auto& book = books_[next.symbol_id];
        addLevel(book, next.side, next.price, next.qty);
    }

    void onCancel(const CancelOrderMsg& msg) {
        auto it = orders_.find(msg.order_id);
        if (it == orders_.end()) return;

        OrderState& st = it->second;
        auto& book = books_[st.symbol_id];

        if (msg.quantity == INT64_MAX || msg.quantity >= st.qty) {
            subLevel(book, st.side, st.price, st.qty);
            orders_.erase(it);
            return;
        }

        if (msg.quantity > 0) {
            subLevel(book, st.side, st.price, msg.quantity);
            st.qty -= msg.quantity;
            if (st.qty <= 0) {
                orders_.erase(it);
            }
        }
    }

    void onTrade(const TradeMsg& msg) {
        if (msg.trade_id == 0 || msg.quantity <= 0) return;

        // ITCH E/C executions use order reference in trade_id.
        auto it = orders_.find(msg.trade_id);
        if (it == orders_.end()) return;

        OrderState& st = it->second;
        auto& book = books_[st.symbol_id];
        const int64_t traded = (msg.quantity >= st.qty) ? st.qty : msg.quantity;
        if (traded <= 0) return;

        subLevel(book, st.side, st.price, traded);
        st.qty -= traded;
        if (st.qty <= 0) {
            orders_.erase(it);
        }
    }

    TopOfBook top(uint32_t symbol_id) const {
        TopOfBook out;
        auto it = books_.find(symbol_id);
        if (it == books_.end()) return out;

        const SymbolBook& b = it->second;
        if (!b.bids.empty()) {
            out.bid_price = b.bids.begin()->first;
            out.bid_qty = b.bids.begin()->second;
        }
        if (!b.asks.empty()) {
            out.ask_price = b.asks.begin()->first;
            out.ask_qty = b.asks.begin()->second;
        }
        return out;
    }

private:
    struct OrderState {
        uint32_t symbol_id = 0;
        Side side = Side::UNKNOWN;
        int64_t price = PRICE_NULL;
        int64_t qty = 0;
    };

    struct SymbolBook {
        std::map<int64_t, int64_t, std::greater<int64_t>> bids;
        std::map<int64_t, int64_t> asks;
    };

    static void addLevel(SymbolBook& book, Side side, int64_t price, int64_t qty) {
        if (qty <= 0) return;
        if (side == Side::BID) {
            book.bids[price] += qty;
        } else if (side == Side::ASK) {
            book.asks[price] += qty;
        }
    }

    static void subLevel(SymbolBook& book, Side side, int64_t price, int64_t qty) {
        if (qty <= 0) return;
        auto reduce = [qty](auto& levels, int64_t px) {
            auto it = levels.find(px);
            if (it == levels.end()) return;
            if (it->second <= qty) {
                levels.erase(it);
            } else {
                it->second -= qty;
            }
        };

        if (side == Side::BID) reduce(book.bids, price);
        if (side == Side::ASK) reduce(book.asks, price);
    }

    void removeOrder(uint64_t order_id, const OrderState& st) {
        (void)order_id;
        auto bit = books_.find(st.symbol_id);
        if (bit == books_.end()) return;
        subLevel(bit->second, st.side, st.price, st.qty);
    }

    std::unordered_map<uint32_t, SymbolBook> books_;
    std::unordered_map<uint64_t, OrderState> orders_;
};
