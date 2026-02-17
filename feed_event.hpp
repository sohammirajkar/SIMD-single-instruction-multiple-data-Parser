#pragma once

#include "message_types.hpp"

struct FeedEvent {
    MsgType type = MsgType::UNKNOWN;
    AddOrderMsg add{};
    ModifyOrderMsg modify{};
    CancelOrderMsg cancel{};
    TradeMsg trade{};
    TradingStatusMsg status{};
};
